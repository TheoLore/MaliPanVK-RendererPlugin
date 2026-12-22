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
 *   - Hooks android_unload_sphal_library so the bundled ICD stays loaded while
 *     the shim still owns it, and forwards unloads for every other handle.
 */

#include <android/dlext.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

typedef void *(*PFN_android_dlopen_ext)(const char *filename,
                                        int flags,
                                        const android_dlextinfo *extinfo);
typedef struct android_namespace_t *(*PFN_android_get_exported_namespace)(const char *name);
typedef int (*PFN_android_unload_sphal_library)(void *handle);

static PFN_android_dlopen_ext android_dlopen_ext_p;
static PFN_android_get_exported_namespace android_get_exported_namespace_p;
static _Atomic(PFN_android_unload_sphal_library) android_unload_sphal_library_p;
static _Atomic(void *) ready_handle;
static atomic_int g_hit_count;
static atomic_int g_unload_count;

static const char *const sphal_namespaces[3] = {
    "sphal", "vendor", "default"
};

static int is_vulkan_hal(const char *filename)
{
    if (!filename)
        return 0;
    const char *slash = strrchr(filename, '/');
    const char *base = slash ? slash + 1 : filename;
    static const char prefix[] = "vulkan.";
    const size_t prefix_len = sizeof(prefix) - 1;
    const size_t len = strlen(base);
    if (len <= prefix_len + 3)
        return 0;
    return strncmp(base, prefix, prefix_len) == 0 &&
           strcmp(base + len - 3, ".so") == 0;
}

__attribute__((visibility("default"), used))
void panvk_linkerhook_pass_handles(void *driver_handle,
                                   void *real_android_dlopen_ext,
                                   void *real_android_get_exported_namespace,
                                   void *real_android_unload_sphal_library)
{
    android_dlopen_ext_p = (PFN_android_dlopen_ext)real_android_dlopen_ext;
    android_get_exported_namespace_p =
        (PFN_android_get_exported_namespace)real_android_get_exported_namespace;
    atomic_store_explicit(&android_unload_sphal_library_p,
                          (PFN_android_unload_sphal_library)real_android_unload_sphal_library,
                          memory_order_release);
    atomic_store(&g_hit_count, 0);
    atomic_store(&g_unload_count, 0);
    atomic_store_explicit(&ready_handle, driver_handle, memory_order_release);
}

__attribute__((visibility("default"), used))
int panvk_linkerhook_hits(void)
{
    return atomic_load(&g_hit_count);
}

__attribute__((visibility("default"), used))
int panvk_linkerhook_unloads(void)
{
    return atomic_load(&g_unload_count);
}

__attribute__((visibility("default"), used))
void *android_dlopen_ext(const char *filename,
                         int flags,
                         const android_dlextinfo *extinfo)
{
    void *ready = atomic_load_explicit(&ready_handle, memory_order_acquire);
    if (ready && is_vulkan_hal(filename)) {
        atomic_fetch_add(&g_hit_count, 1);
        return ready;
    }
    if (!android_dlopen_ext_p)
        return NULL;
    return android_dlopen_ext_p(filename, flags, extinfo);
}

__attribute__((visibility("default"), used))
void *android_load_sphal_library(const char *filename, int flags)
{
    void *ready = atomic_load_explicit(&ready_handle, memory_order_acquire);
    if (ready && is_vulkan_hal(filename)) {
        atomic_fetch_add(&g_hit_count, 1);
        return ready;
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
        return android_dlopen_ext_p(filename, flags, NULL);
    android_dlextinfo info;
    memset(&info, 0, sizeof(info));
    info.flags = ANDROID_DLEXT_USE_NAMESPACE;
    info.library_namespace = ns;
    return android_dlopen_ext_p(filename, flags, &info);
}

__attribute__((visibility("default"), used))
int android_unload_sphal_library(void *handle)
{
    void *ready = atomic_load_explicit(&ready_handle, memory_order_acquire);
    if (ready && handle == ready) {
        atomic_fetch_add(&g_unload_count, 1);
        return 0;
    }
    if (!handle)
        return 0;
    PFN_android_unload_sphal_library fn =
        atomic_load_explicit(&android_unload_sphal_library_p, memory_order_acquire);
    if (!fn)
        return 0;
    return fn(handle);
}

__attribute__((visibility("default"), used))
uint64_t atrace_get_enabled_tags(void)
{
    return 0;
}
