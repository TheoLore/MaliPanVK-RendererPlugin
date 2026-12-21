/*
 * Isolated Android linker namespace helpers, used to load the bundled PanVK
 * ICD with access to the platform libraries it needs (libc++.so,
 * libhardware.so, libsync.so, libui.so, ...).
 *
 * Adapted from mojoexec (https://github.com/MojoLauncher/mojoexec) by
 * Maksim Belov ("maks"), MIT License.
 *   Source: mojoexec/driver_helper/nsbypass.c
 * Changes for MaliPanVK-RendererPlugin:
 *   - trimmed to namespace creation + dlopen; ELF soname patching removed
 *   - configurable path arguments and logging through the plugin's tag
 */
#include "nsbypass.h"
#include "android_namespace_func.h"

#include <android/dlext.h>
#include <dlfcn.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#define TAG "PanVKShim"
#include <log.h>

#if defined(__aarch64__) || defined(__x86_64__)
/* Default library search path inside the isolated namespace. */
#define PANVK_LINKER_SEARCH_PATH "/system/lib64:/vendor/lib64:/system_ext/lib64"
#else
#define PANVK_LINKER_SEARCH_PATH "/system/lib:/vendor/lib:/system_ext/lib"
#endif

/* Paths the isolated namespace may open outside its search path. */
#define PANVK_PERMITTED_PATHS "/system/:/system_ext/:/data/:/vendor/:/apex/"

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
    struct android_dlextinfo dlextinfo;
    memset(&dlextinfo, 0, sizeof(dlextinfo));
    dlextinfo.flags = ANDROID_DLEXT_USE_NAMESPACE;
    dlextinfo.library_namespace = ns;
    return android_dlopen_ext(name, flag, &dlextinfo);
}
