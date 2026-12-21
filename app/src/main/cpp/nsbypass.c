/*
 * Isolated Android linker namespace helpers, used to load the bundled PanVK
 * ICD and a SONAME-patched copy of Android's system libvulkan.so loader.
 *
 * Adapted from mojoexec (https://github.com/MojoLauncher/mojoexec) by
 * Maksim Belov ("maks"), MIT License.
 *   Source: mojoexec/driver_helper/nsbypass.c
 * Changes for MaliPanVK-RendererPlugin:
 *   - MAP_FAILED check, short-read loop and ELF section bounds checks
 *   - closes patch_fd after android_dlopen_ext to avoid leaking an fd
 *   - configurable path arguments and logging through the plugin's tag
 */
#include "nsbypass.h"
#include "android_namespace_func.h"
#include "elf_defs.h"

#include <android/dlext.h>
#include <asm/unistd.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define TAG "PanVKShim"
#include "log.h"

#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif

#if defined(__aarch64__) || defined(__x86_64__)
#define PANVK_SEARCH_PATH "/system/lib64"
#define PANVK_LINKER_SEARCH_PATH "/system/lib64:/vendor/lib64:/system_ext/lib64"
#else
#define PANVK_SEARCH_PATH "/system/lib"
#define PANVK_LINKER_SEARCH_PATH "/system/lib:/vendor/lib:/system_ext/lib"
#endif

#define PANVK_PERMITTED_PATHS "/system/:/system_ext/:/data/:/vendor/:/apex/"

#define PAGE_ALIGN_UP(addr, ps) (((addr) + (size_t)(ps) - 1) & ~((size_t)(ps) - 1))

struct android_namespace_t *linker_ns_load(const char *lib_search_path,
                                          const char *name)
{
    android_ldfuncs_t ldfuncs;
    if (!locate_namespace_funcs(&ldfuncs)) {
        LOGE("failed to locate android_create_namespace/android_link_namespaces");
        return NULL;
    }

    LOGI("creating linker namespace '%s' (ld_library_path=%s)",
         name, lib_search_path ? lib_search_path : "(null)");

    struct android_namespace_t *ns = ldfuncs.create_namespace(
        name, lib_search_path, PANVK_LINKER_SEARCH_PATH,
        3 /* ANDROID_NAMESPACE_TYPE_SHARED | ANDROID_NAMESPACE_TYPE_ISOLATED */,
        PANVK_PERMITTED_PATHS, NULL);
    if (!ns) {
        LOGE("android_create_namespace('%s') failed", name);
        if (ldfuncs.dl_handle && ldfuncs.close)
            ldfuncs.close(ldfuncs.dl_handle);
        return NULL;
    }

    /* Link the namespace with the default namespace for the linker's own
     * libraries. Without ld-android.so in the link list, internal __loader_*
     * symbol lookups inside the new namespace fail on many Android versions.
     * libnativeloader(_lazy).so are linked for the same reason (EMUI workaround). */
    ldfuncs.link_namespaces(ns, NULL, "ld-android.so");
    ldfuncs.link_namespaces(ns, NULL, "libnativeloader.so");
    ldfuncs.link_namespaces(ns, NULL, "libnativeloader_lazy.so");

    if (ldfuncs.dl_handle && ldfuncs.close)
        ldfuncs.close(ldfuncs.dl_handle);
    return ns;
}

void *linker_ns_dlopen(struct android_namespace_t *ns, const char *name, int flag)
{
    android_dlextinfo dlextinfo;
    memset(&dlextinfo, 0, sizeof(dlextinfo));
    dlextinfo.flags = ANDROID_DLEXT_USE_NAMESPACE;
    dlextinfo.library_namespace = ns;
    return android_dlopen_ext(name, flag, &dlextinfo);
}

static bool read_all(int fd, char *dst, size_t size)
{
    size_t off = 0;
    while (off < size) {
        ssize_t n = read(fd, dst + off, size - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        off += (size_t)n;
    }
    return true;
}

static bool patch_elf_soname(int patchfd, int realfd, size_t size, const char *patchname)
{
    char *target = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, patchfd, 0);
    if (target == MAP_FAILED) {
        LOGE("mmap patchfd failed: %s", strerror(errno));
        return false;
    }
    if (!read_all(realfd, target, size)) {
        LOGE("read system library failed: %s", strerror(errno));
        goto fail;
    }
    if (size < sizeof(ELF_EHDR))
        goto fail;

    ELF_EHDR *ehdr = (ELF_EHDR *)target;
    if (memcmp(ehdr->e_ident, ELFMAG, SELFMAG) != 0)
        goto fail;
    if (ehdr->e_shentsize < sizeof(ELF_SHDR))
        goto fail;
    size_t sh_table_size = (size_t)ehdr->e_shnum * (size_t)ehdr->e_shentsize;
    if (ehdr->e_shoff > size || sh_table_size > size - ehdr->e_shoff)
        goto fail;

    size_t patchname_len = strlen(patchname);
    for (ELF_HALF i = 0; i < ehdr->e_shnum; i++) {
        ELF_SHDR *hdr = (ELF_SHDR *)(target + ehdr->e_shoff + (size_t)i * ehdr->e_shentsize);
        if (hdr->sh_type != SHT_DYNAMIC)
            continue;
        if (hdr->sh_link >= ehdr->e_shnum || hdr->sh_entsize < sizeof(ELF_DYN))
            goto fail;
        ELF_SHDR *strsh = (ELF_SHDR *)(target + ehdr->e_shoff + (size_t)hdr->sh_link * ehdr->e_shentsize);
        if (strsh->sh_offset > size || strsh->sh_size > size - strsh->sh_offset)
            goto fail;
        if (hdr->sh_offset > size || hdr->sh_size > size - hdr->sh_offset)
            goto fail;

        char *strtab = target + strsh->sh_offset;
        for (size_t off = 0; off + hdr->sh_entsize <= hdr->sh_size; off += hdr->sh_entsize) {
            ELF_DYN *dynEntry = (ELF_DYN *)(target + hdr->sh_offset + off);
            if (dynEntry->d_tag != DT_SONAME)
                continue;
            if (dynEntry->d_un.d_val >= strsh->sh_size)
                goto fail;
            char *soname = strtab + dynEntry->d_un.d_val;
            size_t max_len = strsh->sh_size - (size_t)dynEntry->d_un.d_val;
            size_t soname_len = strnlen(soname, max_len);
            if (soname_len == max_len || patchname_len != soname_len) {
                LOGE("SONAME length mismatch: existing=%zu patch=%zu",
                     soname_len, patchname_len);
                goto fail;
            }
            memcpy(soname, patchname, patchname_len);
            munmap(target, size);
            return true;
        }
    }

fail:
    munmap(target, size);
    return false;
}

void *linker_ns_dlopen_unique(struct android_namespace_t *ns,
                              const char *tmpdir,
                              const char *name,
                              const char *patch_name,
                              int flags)
{
    int pagesize = getpagesize();
    char pathbuf[PATH_MAX];
    static uint16_t patchid = 0;

    snprintf(pathbuf, sizeof(pathbuf), "%s/%s", PANVK_SEARCH_PATH, name);
    int real_fd = open(pathbuf, O_RDONLY | O_CLOEXEC);
    if (real_fd == -1) {
        LOGE("failed to open system library %s: %s", pathbuf, strerror(errno));
        return NULL;
    }

    struct stat real_stat;
    if (fstat(real_fd, &real_stat) != 0 || real_stat.st_size <= 0) {
        LOGE("fstat failed for %s: %s", pathbuf, strerror(errno));
        close(real_fd);
        return NULL;
    }
    size_t fsize = (size_t)real_stat.st_size;
    size_t totalsize = PAGE_ALIGN_UP(fsize, pagesize);

    int patch_fd = (int)syscall(__NR_memfd_create, patch_name, MFD_CLOEXEC);
    if (patch_fd == -1 && tmpdir && *tmpdir) {
        snprintf(pathbuf, sizeof(pathbuf), "%s/panvlk_%" PRIu16 ".so", tmpdir, patchid++);
        patch_fd = open(pathbuf, O_CREAT | O_RDWR | O_TRUNC | O_CLOEXEC, S_IRUSR | S_IWUSR);
        if (patch_fd != -1)
            unlink(pathbuf);
    }
    if (patch_fd == -1) {
        LOGE("failed to create memfd/tempfile for %s: %s", patch_name, strerror(errno));
        close(real_fd);
        return NULL;
    }

    if (ftruncate(patch_fd, (off_t)totalsize) != 0) {
        LOGE("ftruncate failed for %s: %s", patch_name, strerror(errno));
        close(patch_fd);
        close(real_fd);
        return NULL;
    }

    bool ok = patch_elf_soname(patch_fd, real_fd, fsize, patch_name);
    close(real_fd);
    if (!ok) {
        LOGE("failed to patch DT_SONAME of %s to %s", name, patch_name);
        close(patch_fd);
        return NULL;
    }

    android_dlextinfo extinfo;
    memset(&extinfo, 0, sizeof(extinfo));
    extinfo.flags = ANDROID_DLEXT_USE_NAMESPACE | ANDROID_DLEXT_USE_LIBRARY_FD;
    extinfo.library_fd = patch_fd;
    extinfo.library_namespace = ns;
    void *handle = android_dlopen_ext(patch_name, flags, &extinfo);
    close(patch_fd);
    if (!handle)
        LOGE("android_dlopen_ext(%s) failed: %s", patch_name, dlerror());
    return handle;
}
