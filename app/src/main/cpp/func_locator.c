/*
 * Adapted from mojoexec (https://github.com/MojoLauncher/mojoexec),
 * MIT License, Copyright (c) 2026 Maksim Belov.
 *   Source: mojoexec/driver_helper/func_locator.c
 * Changes: comments and log wording only; attribute helpers are cast explicitly.
 */
#include "android_namespace_func.h"
#include "fake_dlfcn.h"
#include "elf_defs.h"

#include <dlfcn.h>
#include <stddef.h>

#define TAG __FILE_NAME__
#include "log.h"

typedef void *(*dlsym_impl)(void *handle, const char *proc);

static bool load_symbols(dlsym_impl idlsym, void *handle, android_ldfuncs_t *funcs)
{
    funcs->create_namespace =
        (android_create_namespace_t)idlsym(handle, "android_create_namespace");
    funcs->link_namespaces =
        (android_link_namespaces_t)idlsym(handle, "android_link_namespaces");
    bool res = funcs->create_namespace && funcs->link_namespaces;
    LOGI("namespace symbol lookup: %s", res ? "ok" : "failed");
    return res;
}

/* Load libdl_android.so through the linker64 __loader_dlopen entry point found
 * in the process's mapped linker. */
static void *fakel_locate_libdl_android(void)
{
#ifdef PLATFORM_64
    void *linker_handle = fake_dlopen("linker64", 0);
#else
    void *linker_handle = fake_dlopen("linker", 0);
#endif
    if (!linker_handle) {
        LOGE("failed to map the dynamic linker ELF");
        return NULL;
    }

    loader_dlopen_t loader_dlopen =
        (loader_dlopen_t)fake_dlsym(linker_handle, "__loader_dlopen");
    fake_dlclose(linker_handle);
    if (!loader_dlopen) {
        LOGE("failed to find __loader_dlopen in the dynamic linker");
        return NULL;
    }

    void *dl_android = loader_dlopen("libdl_android.so", RTLD_NOW, (void *)&dlopen);
    if (!dl_android)
        LOGE("failed to load libdl_android.so: %s", dlerror());
    return dl_android;
}

#ifdef USE_ARM64_LOCATOR
extern void *arm64l_locate_libdl_android(void);
#endif

bool locate_namespace_funcs(android_ldfuncs_t *funcs)
{
    void *handle = NULL;
#ifdef USE_ARM64_LOCATOR
    /* Path 1: locate __loader_dlopen by decoding dlopen()'s branch target. */
    handle = arm64l_locate_libdl_android();
    if (handle) {
        funcs->dl_handle = handle;
        funcs->close = dlclose;
        return load_symbols(dlsym, handle, funcs);
    }
#endif
    /* Path 2: load libdl_android.so through the linker's internal entry point
     * located by parsing the mapped linker64 ELF. */
    handle = fakel_locate_libdl_android();
    if (handle) {
        funcs->dl_handle = handle;
        funcs->close = dlclose;
        return load_symbols(dlsym, handle, funcs);
    }

    /* Path 3: parse libdl_android.so directly without loading it. */
    handle = fake_dlopen("libdl_android.so", 0);
    if (handle) {
        funcs->dl_handle = NULL;
        funcs->close = NULL;
        bool ok = load_symbols(fake_dlsym, handle, funcs);
        /* fake_dlopen doesn't reference the library; free the copied sections. */
        fake_dlclose(handle);
        return ok;
    }
    return false;
}
