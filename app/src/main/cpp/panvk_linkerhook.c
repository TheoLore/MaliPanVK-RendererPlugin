/*
 * panvk_linkerhook.c — intercepts Android's system Vulkan loader HAL lookups
 * inside the plugin's private namespace so /system/lib64/libvulkan.so loads
 * the bundled PanVK ICD (libvulkan_panfrost.so) instead of the vendor HAL.
 *
 * Based on mojoexec's driver_helper/hook.c (https://github.com/MojoLauncher/mojoexec)
 * by Maksim Belov ("maks"), MIT License.
 * Changes for MaliPanVK-RendererPlugin:
 *   - Strict basename match for Android Vulkan HAL names ("vulkan.*.so") so
 *     libvulkan.so, libvulkan_panfrost.so and libpanvlk.so are never hijacked.
 *   - NULL guards and fallback if no sphal/vendor/default namespace is found.
 *   - Hit counter exported so panvk_shim.c can verify interception happened.
 */

#include <android/dlext.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

static void *(*android_dlopen_ext_p)(const char *filename,
                                     int flags,
                                     const android_dlextinfo *extinfo,
                                     const void *caller_addr);
static struct android_namespace_t *(*android_get_exported_namespace_p)(const char *name);
static void *ready_handle;
static atomic_int g_hit_count;

static const char *const sphal_namespaces[3] = {
    "sphal", "vendor", "default"
};

static int is_vulkan_hal(const char *filename)
{
    if (!filename)
        return 0;
    const char *slash = strrchr(filename, '/');
    const char *base = slash ? slash + 1 : filename;
    return strncmp(base, "vulkan.", 7) == 0;
}

__attribute__((visibility("default"), used))
void panvk_linkerhook_pass_handles(void *driver_handle,
                                   void *real_android_dlopen_ext,
                                   void *real_android_get_exported_namespace)
{
    ready_handle = driver_handle;
    android_dlopen_ext_p = real_android_dlopen_ext;
    android_get_exported_namespace_p = real_android_get_exported_namespace;
    atomic_store(&g_hit_count, 0);
}

__attribute__((visibility("default"), used))
int panvk_linkerhook_hits(void)
{
    return atomic_load(&g_hit_count);
}

__attribute__((visibility("default"), used))
void *android_dlopen_ext(const char *filename,
                         int flags,
                         const android_dlextinfo *extinfo)
{
    if (ready_handle && is_vulkan_hal(filename)) {
        atomic_fetch_add(&g_hit_count, 1);
        return ready_handle;
    }
    if (!android_dlopen_ext_p)
        return NULL;
    return android_dlopen_ext_p(filename, flags, extinfo, &android_dlopen_ext);
}

__attribute__((visibility("default"), used))
void *android_load_sphal_library(const char *filename, int flags)
{
    if (ready_handle && is_vulkan_hal(filename)) {
        atomic_fetch_add(&g_hit_count, 1);
        return ready_handle;
    }
    if (!android_dlopen_ext_p)
        return NULL;
    struct android_namespace_t *ns = NULL;
    if (android_get_exported_namespace_p) {
        for (int i = 0; i < 3; i++) {
            ns = android_get_exported_namespace_p(sphal_namespaces[i]);
            if (ns != NULL)
                break;
        }
    }
    if (!ns)
        return android_dlopen_ext_p(filename, flags, NULL, &android_dlopen_ext);
    android_dlextinfo info;
    memset(&info, 0, sizeof(info));
    info.flags = ANDROID_DLEXT_USE_NAMESPACE;
    info.library_namespace = ns;
    return android_dlopen_ext_p(filename, flags, &info, &android_dlopen_ext);
}

__attribute__((visibility("default"), used))
uint64_t atrace_get_enabled_tags(void)
{
    return 0;
}
