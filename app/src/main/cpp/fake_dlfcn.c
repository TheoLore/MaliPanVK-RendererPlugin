/*
 * Adapted from mojoexec (https://github.com/MojoLauncher/mojoexec),
 * MIT License, Copyright (c) 2026 Maksim Belov.
 *   Source: mojoexec/driver_helper/fake_dlfcn.c
 * Changes: ELF/map bounds checks, basename map matching and dynstr link handling.
 */
//
// Created by maks on 11.05.2026.
//

#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <elf.h>
#include "elf_defs.h"
#include "fake_dlfcn.h"
#include <android/log.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <inttypes.h>
#include <stdint.h>

#define TAG __FILE_NAME__
#include "log.h"

#ifndef PANVK_SHIM_DIAG
#define PANVK_SHIM_DIAG 0
#endif

/* Section/symbol level spam is only useful in a diagnostic build. */
#if PANVK_SHIM_DIAG
#define LOG_DBG
#endif

#ifdef LOG_DBG
#define log_dbg LOGI
#else
#define log_dbg(...)
#endif

struct ctx {
    void *load_addr;
    void *dynstr;
    void *dynsym;
    size_t nsyms;
    size_t dynstr_size;
};

int fake_dlclose(void *handle)
{
    if(handle) {
        struct ctx *ctx = (struct ctx *) handle;
        if(ctx->dynsym) free(ctx->dynsym);	/* we're saving dynsym and dynstr */
        if(ctx->dynstr) free(ctx->dynstr);	/* from library file just in case */
        free(ctx);
    }
    return 0;
}

static bool path_matches(const char *path, const char *name)
{
    if (!path || !*path || !name || !*name)
        return false;
    if (strchr(name, '/')) {
        size_t plen = strlen(path);
        size_t nlen = strlen(name);
        if (nlen > plen)
            return false;
        const char *tail = path + (plen - nlen);
        if (strcmp(tail, name) != 0)
            return false;
        return tail == path || tail[-1] == '/';
    }
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    return strcmp(base, name) == 0;
}

static bool try_find_map_entry(const char* name, char outpath[1024], uintptr_t *load_addr) {
    if (!name || !*name || !outpath || !load_addr)
        return false;

    FILE *maps = fopen("/proc/self/maps", "r");
    if(!maps) return false;

    char buff[2048] = {0};
    uintptr_t start, end, offset;
    int major, minor, path_offset;
    unsigned long inode;
    char perms[5] = {0};
    bool found = false;
    bool have_fallback = false;
    uintptr_t fallback_addr = 0;
    char fallback_path[1024] = {0};

    while(fgets(buff, sizeof(buff), maps)) {
        path_offset = 0;
        int parsed = sscanf(buff, "%"SCNxPTR"-%"SCNxPTR" %4c %"SCNxPTR" %x:%x %lu %n",
                            &start, &end, perms, &offset, &major, &minor, &inode, &path_offset);

        if(parsed < 7) continue;

        if(perms[0] != 'r') continue;

        size_t len = strlen(buff);
        while (len > 0 && (buff[len - 1] == '\n' || buff[len - 1] == '\r'))
            buff[--len] = '\0';
        if (path_offset <= 0 || (size_t)path_offset >= len) continue;

        const char *path = &buff[path_offset];
        if (path[0] == '[') continue;
        if (!path_matches(path, name)) continue;

        size_t copy_len = strlen(path);
        if (copy_len >= 1024) copy_len = 1023;
        if (offset == 0) {
            *load_addr = start;
            memcpy(outpath, path, copy_len);
            outpath[copy_len] = '\0';
            found = true;
            break;
        }
        if (!have_fallback) {
            fallback_addr = start >= offset ? start - offset : start;
            memcpy(fallback_path, path, copy_len);
            fallback_path[copy_len] = '\0';
            have_fallback = true;
        }
    }

    fclose(maps);

    if (!found && have_fallback) {
        *load_addr = fallback_addr;
        memcpy(outpath, fallback_path, strlen(fallback_path) + 1);
        found = true;
    }
    return found;
}

/* flags are ignored */

void *fake_dlopen(const char *search, int flags)
{
    (void)flags;
    struct ctx *ctx = 0;
    uintptr_t load_addr = 0;
    off_t size = 0;
    int fd = -1;
    void *map = MAP_FAILED;
    ELF_EHDR *elf = NULL;

#define fatal(fmt,args...) do { LOGE(fmt,##args); goto err_exit; } while(0)
    char libpath[1024] = {0};

    if(!search || !*search) {
        LOGE("empty library name");
        return NULL;
    }
    if(!try_find_map_entry(search, libpath, &load_addr))
        fatal("Failed to find the library in maps");

    LOGI("%s loaded in Android at 0x%" PRIxPTR, libpath, load_addr);
    /* Now, mmap the same library once again */

    fd = open(libpath, O_RDONLY | O_CLOEXEC);
    if(fd < 0) fatal("failed to open %s %s", libpath, strerror(errno));

    size = lseek(fd, 0, SEEK_END);
    if(size <= 0) fatal("lseek() failed for %s", libpath);
    if((uintmax_t)size > (uintmax_t)SIZE_MAX)
        fatal("%s: file too large to map", libpath);

    map = mmap(0, (size_t)size, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    fd = -1;

    if(map == MAP_FAILED) fatal("mmap() failed for %s", libpath);
    elf = (ELF_EHDR *)map;

    if((size_t)size < sizeof(ELF_EHDR))
        fatal("%s: file too small for an ELF header", libpath);
    if(memcmp(elf->e_ident, ELFMAG, SELFMAG) != 0)
        fatal("%s: not an ELF file", libpath);
#if defined(PLATFORM_64)
    if(elf->e_ident[EI_CLASS] != ELFCLASS64)
        fatal("%s: not a 64-bit ELF", libpath);
#else
    if(elf->e_ident[EI_CLASS] != ELFCLASS32)
        fatal("%s: not a 32-bit ELF", libpath);
#endif
    if(elf->e_shoff == 0 || elf->e_shnum == 0 || elf->e_shentsize < sizeof(ELF_SHDR))
        fatal("%s: missing section headers", libpath);
    if(elf->e_shoff > (ELF_XWORD)size)
        fatal("%s: section table offset out of bounds", libpath);
    size_t sh_table_size = (size_t)elf->e_shnum * (size_t)elf->e_shentsize;
    if(sh_table_size > (size_t)size - (size_t)elf->e_shoff)
        fatal("%s: section table out of bounds", libpath);

    ELF_SHDR *shdrs = (ELF_SHDR *)((char *)map + elf->e_shoff);
    ELF_SHDR *dynsym_sh = NULL;
    for(size_t k = 0; k < elf->e_shnum; k++) {
        ELF_SHDR *sh = (ELF_SHDR *)((char *)shdrs + k * elf->e_shentsize);
        log_dbg("%s: k=%zu shdr=%p type=%x", __func__, k, (void *)sh, sh->sh_type);
        if(sh->sh_type == SHT_DYNSYM) {
            if(dynsym_sh)
                fatal("%s: duplicate DYNSYM sections", libpath);
            dynsym_sh = sh;
        }
    }
    if(!dynsym_sh)
        fatal("%s: .dynsym section not found", libpath);
    if(dynsym_sh->sh_link >= elf->e_shnum)
        fatal("%s: .dynsym sh_link out of range", libpath);
    ELF_SHDR *dynstr_sh = (ELF_SHDR *)((char *)shdrs + (size_t)dynsym_sh->sh_link * elf->e_shentsize);
    if(dynstr_sh->sh_type != SHT_STRTAB)
        fatal("%s: .dynsym sh_link is not a string table", libpath);
    if(dynsym_sh->sh_entsize != 0 && dynsym_sh->sh_entsize != sizeof(ELF_SYM))
        fatal("%s: unexpected .dynsym entry size", libpath);
    if(dynsym_sh->sh_size == 0 || dynsym_sh->sh_size % sizeof(ELF_SYM) != 0)
        fatal("%s: invalid .dynsym size", libpath);
    if(dynstr_sh->sh_size == 0)
        fatal("%s: empty .dynstr", libpath);
    if(dynsym_sh->sh_offset > (ELF_XWORD)size ||
       dynsym_sh->sh_size > (ELF_XWORD)size - dynsym_sh->sh_offset)
        fatal("%s: .dynsym out of bounds", libpath);
    if(dynstr_sh->sh_offset > (ELF_XWORD)size ||
       dynstr_sh->sh_size > (ELF_XWORD)size - dynstr_sh->sh_offset)
        fatal("%s: .dynstr out of bounds", libpath);

    size_t dynsym_size = (size_t)dynsym_sh->sh_size;
    size_t dynstr_size = (size_t)dynstr_sh->sh_size;
    if(dynstr_size == SIZE_MAX)
        fatal("%s: .dynstr too large", libpath);

    ctx = (struct ctx *) calloc(1, sizeof(struct ctx));
    if(!ctx) fatal("no memory for %s", libpath);

    ctx->load_addr = (void *) load_addr;
    ctx->dynsym = malloc(dynsym_size);
    if(!ctx->dynsym) fatal("%s: no memory for .dynsym", libpath);
    memcpy(ctx->dynsym, (const char *)map + dynsym_sh->sh_offset, dynsym_size);
    ctx->dynstr = malloc(dynstr_size + 1);
    if(!ctx->dynstr) fatal("%s: no memory for .dynstr", libpath);
    memcpy(ctx->dynstr, (const char *)map + dynstr_sh->sh_offset, dynstr_size);
    ((char *)ctx->dynstr)[dynstr_size] = '\0';
    ctx->nsyms = dynsym_size / sizeof(ELF_SYM);
    ctx->dynstr_size = dynstr_size;

    munmap(map, (size_t)size);
    map = MAP_FAILED;

#undef fatal

    log_dbg("%s: ok, dynsym = %p, dynstr = %p", libpath, ctx->dynsym, ctx->dynstr);

    return ctx;

    err_exit:
    if(fd >= 0) close(fd);
    if(map != MAP_FAILED) munmap(map, (size_t)size);
    fake_dlclose(ctx);
    return NULL;
}

void *fake_dlsym(void *handle, const char *name)
{
    struct ctx *ctx = (struct ctx *) handle;
    if(!ctx || !name || !ctx->dynsym || !ctx->dynstr || !ctx->load_addr || !ctx->dynstr_size)
        return NULL;
    const ELF_SYM *sym = (const ELF_SYM *) ctx->dynsym;
    const char *strings = (const char *) ctx->dynstr;
    const size_t name_len = strlen(name);

    for(size_t k = 0; k < ctx->nsyms; k++, sym++) {
        if(sym->st_shndx == SHN_UNDEF)
            continue;
        if(sym->st_name >= ctx->dynstr_size)
            continue;
        size_t max = ctx->dynstr_size - (size_t)sym->st_name;
        if(name_len >= max)
            continue;
        const char *s = strings + sym->st_name;
        if(memcmp(s, name, name_len) != 0 || s[name_len] != '\0')
            continue;
        void *ret = (void *)((uintptr_t)ctx->load_addr + (uintptr_t)sym->st_value);
        LOGI("%s found at %p 0x%" PRIx64, name, ret, (uint64_t)sym->st_value);
        return ret;
    }
    return NULL;
}
