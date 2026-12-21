/*
 * Adapted from mojoexec (https://github.com/MojoLauncher/mojoexec),
 * MIT License, Copyright (c) 2026 Maksim Belov.
 *   Source: mojoexec/driver_helper/arm64_func_locator.c
 * Changes: bound the instruction scan to the function's page so an
 * unexpected dlopen() layout returns NULL instead of walking past the page;
 * sign-extend the 26-bit BL immediate so backward branches also work.
 */
#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>
#include <dlfcn.h>
#include <errno.h>
#include "android_namespace_func.h"

#define TAG __FILE_NAME__
#include "log.h"

/* upper 6 bits of an ARM64 instruction are the instruction name */
#define OP_MS 0b11111100000000000000000000000000
/* Branch Label instruction opcode and immediate mask */
#define BL_OP 0b10010100000000000000000000000000
#define BL_IM 0b00000011111111111111111111111111

#define PAGE_ROUND_DOWN(X) (void *)(((uintptr_t)(X)) & ~(pagesize - 1))

/* Find the first "branch to label" instruction in the function provided in
 * func_start. Returns NULL if no BL instruction is found on the first page. */
static void *find_branch_label(int pagesize, void *func_start)
{
    /* round down the pointer to get the start of the function's page */
    void *func_page_start = PAGE_ROUND_DOWN(func_start);
    /* remap to r-x to bypass "execute only" protections on MIUI */
    if (mprotect(func_page_start, pagesize, PROT_READ | PROT_EXEC) != 0)
        return NULL;
    uint32_t *bl_addr = func_start;
    uint32_t *page_end = (uint32_t *)((char *)func_page_start + pagesize);
    while (bl_addr < page_end) {
        if ((*bl_addr & OP_MS) == BL_OP)
            /* target = address of BL + sign-extended immediate * 4 */
            return ((char *)bl_addr) + ((int32_t)(*bl_addr << 6) >> 6) * 4;
        bl_addr++;
    }
    return NULL;
}

void *arm64l_locate_libdl_android(void)
{
    int pagesize = getpagesize();
    loader_dlopen_t loader_dlopen = find_branch_label(pagesize, &dlopen);
    if (loader_dlopen == NULL) {
        LOGI("arm64 locator: no branch found in dlopen");
        return NULL;
    }
    LOGI("loader_dlopen: %p", (void *)loader_dlopen);
    void *loader_dlopen_page_start = PAGE_ROUND_DOWN(loader_dlopen);
    /* reprotecting the function removes execute-only protection from indirect
     * jumps on some OEM builds */
    if (mprotect(loader_dlopen_page_start, pagesize, PROT_READ | PROT_EXEC) != 0) {
        LOGE("failed to strip execute-only protection: %i", errno);
        return NULL;
    }
    void *dl_android_handle =
        loader_dlopen("libdl_android.so", RTLD_NOW, (void *)&dlopen);
    if (!dl_android_handle)
        LOGE("failed: %s", dlerror());
    return dl_android_handle;
}
