/*
 * panvk_shim.c — Vulkan loader shim for CopperLauncher's
 * MaliPanVK-RendererPlugin.
 *
 * Why this shim exists:
 *   libvulkan_panfrost.so (JimVulkan/mali-panvk) is built with
 *   -Dplatforms=android and exports the Android HAL Vulkan ICD interface
 *   (HMI + vk_icd* + VK_ANDROID_native_buffer). It intentionally does NOT
 *   compile PANVK_USE_WSI_PLATFORM, so it does not expose VK_KHR_surface,
 *   VK_KHR_android_surface, or VK_KHR_swapchain on its own.
 *
 * How this shim makes Vulkan work cleanly with zero Zink/OpenGL:
 *   1. Loads libvulkan_panfrost.so inside an isolated linker namespace
 *      ("panvk-driver") so its platform dependencies (libc++.so,
 *      libhardware.so, libsync.so, libnativewindow.so, runtime libui.so)
 *      resolve on Android 12+ without touching the app namespace.
 *   2. Creates a second isolated namespace ("panvk-primary"), loads
 *      libpanvk_linkerhook.so (DF_1_GLOBAL) inside it to intercept Android's
 *      HAL loader lookups ("vulkan.*.so"), and loads a SONAME-patched copy of
 *      /system/lib64/libvulkan.so ("libpanvlk.so") via memfd (or a
 *      temporary file fallback) into that namespace.
 *   3. Forwards vkGetInstanceProcAddr / vkGetDeviceProcAddr to libpanvlk.so,
 *      so Minecraft / SDL3 gets real Android VK_KHR_surface,
 *      VK_KHR_android_surface, and VK_KHR_swapchain backed directly by PanVK.
 *   4. Also exports the three vk_icd* entry points forwarded to PanVK directly.
 *   5. The linkerhook protects the bundled ICD from android_unload_sphal_library
 *      while the system loader is active, and forwards unloads for other handles.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* Dl_info / dladdr */
#endif
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>
#include <android/dlext.h>
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "nsbypass.h"

#define TAG "PanVKShim"

/* PANVK_SHIM_DIAG=1: TRACE, PROF timers, stderr logging (diagnostic build).
 * PANVK_SHIM_DIAG=0: clean build — errors + one load summary line only. */
#ifndef PANVK_SHIM_DIAG
#define PANVK_SHIM_DIAG 0
#endif

static void shim_log(int prio, const char *lvl, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    __android_log_print(prio, TAG, "%s", buf);
#if PANVK_SHIM_DIAG
    if (!getenv("PANVK_SHIM_QUIET")) {
        char line[1100];
        snprintf(line, sizeof(line), "[" TAG " %s] %s\n", lvl, buf);
        fputs(line, stderr);
    }
#else
    /* Mirror errors and the startup summary to stdout so launcher log views
     * (which do not capture logcat) always show what happened. */
    (void)lvl;
    if (prio >= ANDROID_LOG_WARN) {
        fprintf(stdout, "[PanVKShim] %s\n", buf);
        fflush(stdout);
    }
#endif
}

#define LOGI(...) shim_log(ANDROID_LOG_INFO,  "I", __VA_ARGS__)
#define LOGW(...) shim_log(ANDROID_LOG_WARN,  "W", __VA_ARGS__)
#define LOGE(...) shim_log(ANDROID_LOG_ERROR, "E", __VA_ARGS__)

#define EXPORT __attribute__((visibility("default")))

#define ICD_FILE_NAME        "libvulkan_panfrost.so"
#define LINKERHOOK_FILE_NAME "libpanvk_linkerhook.so"
#define PATCHED_LOADER_NAME  "libpanvlk.so" /* exact 12-byte length of "libvulkan.so" */
#define ICD_ENV_PATH         "PANVK_ICD_PATH"
#define SHADER_ATOMICS_ENV   "pan_force_enable_shader_atomics"
#define BC7_COMPACT_ENV      "PANVK_BC7_COMPACT"
#define WANTED_ICD_INTERFACE_VERSION 5u

/* Devices with this much RAM or less get the compact BC7 carrier by default. */
#define LOW_RAM_KB (4ULL * 1024ULL * 1024ULL)

/* Low-RAM devices also get a safe Java heap cap; Copper's memory slider can
 * otherwise force -Xms/-Xmx to almost the whole device RAM. */
#define LOW_RAM_JAVA_HEAP_MB 600
#define LOW_RAM_JAVA_INIT_MB 256

static unsigned long long read_total_ram_kb(void)
{
    unsigned long long kb = 0;
    FILE *f = fopen("/proc/meminfo", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (sscanf(line, "MemTotal: %llu kB", &kb) == 1)
                break;
        }
        fclose(f);
    }
    return kb;
}

static int env_has_xmx(const char *value)
{
    if (!value)
        return 0;
    const char *p = value;
    while ((p = strstr(p, "-Xmx")) != NULL) {
        if (p == value || p[-1] == ' ' || p[-1] == '\t')
            return 1;
        p += 4;
    }
    return 0;
}

/* CopperLauncher loads DLOPEN=libvulkan.so with System.load() before it starts
 * the in-process JVM. HotSpot parses _JAVA_OPTIONS after the command line, so
 * setting it here caps/replaces Copper's -Xms/-Xmx on 4 GB devices. */
__attribute__((constructor))
static void cap_low_ram_java_heap(void)
{
    const char *existing = getenv("_JAVA_OPTIONS");
    if (env_has_xmx(existing))
        return;
    unsigned long long kb = read_total_ram_kb();
    if (kb == 0 || kb > LOW_RAM_KB)
        return;

    char value[512];
    int ret;
    if (existing && *existing) {
        ret = snprintf(value, sizeof(value), "%s -Xms%dM -Xmx%dM",
                       existing, LOW_RAM_JAVA_INIT_MB, LOW_RAM_JAVA_HEAP_MB);
    } else {
        ret = snprintf(value, sizeof(value), "-Xms%dM -Xmx%dM",
                       LOW_RAM_JAVA_INIT_MB, LOW_RAM_JAVA_HEAP_MB);
    }
    if (ret <= 0 || (size_t)ret >= sizeof(value))
        return;
    if (setenv("_JAVA_OPTIONS", value, 1) == 0) {
        __android_log_print(ANDROID_LOG_INFO, TAG,
                            "low RAM: capping Java heap via _JAVA_OPTIONS=%s", value);
    }
}

/* ---- State --------------------------------------------------------------- */
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static void *g_icd = NULL;
static void *g_loader = NULL;
static PFN_vkGetInstanceProcAddr g_loader_gipa = NULL;
static PFN_vkGetDeviceProcAddr g_loader_gdpa = NULL;
static PFN_vkGetInstanceProcAddr g_icd_gipa = NULL;
static PFN_vkVoidFunction (*g_icd_pdpa)(VkInstance, const char *) = NULL;
static int g_trace = PANVK_SHIM_DIAG;
static int g_prof = PANVK_SHIM_DIAG;
static int g_shader_atomics_override = 0;
static int g_bc7_compact_auto = 0;

static _Atomic(PFN_vkGetDeviceProcAddr) g_real_gdpa = NULL;
static _Atomic(VkInstance) g_last_instance = VK_NULL_HANDLE;

typedef void (*PFN_pass_handles)(void *driver_handle,
                                 void *real_android_dlopen_ext,
                                 void *real_android_get_exported_namespace,
                                 void *real_android_unload_sphal_library);
typedef int (*PFN_linkerhook_hits)(void);
typedef int (*PFN_linkerhook_unloads)(void);

static void split_dir(const char *path, char *dir_out, size_t dir_sz, const char **base_out)
{
    snprintf(dir_out, dir_sz, "%s", path);
    char *slash = strrchr(dir_out, '/');
    if (slash) {
        *base_out = strrchr(path, '/') + 1;
        if (slash == dir_out)
            slash[1] = '\0';
        else
            *slash = '\0';
    } else {
        snprintf(dir_out, dir_sz, ".");
        *base_out = path;
    }
}

static void resolve_plugin_dir(char *out, size_t n)
{
    Dl_info info;
    if (dladdr((void *)&resolve_plugin_dir, &info) && info.dli_fname) {
        const char *slash = strrchr(info.dli_fname, '/');
        if (slash) {
            snprintf(out, n, "%.*s", (int)(slash - info.dli_fname), info.dli_fname);
            return;
        }
    }
    snprintf(out, n, ".");
}

static void resolve_icd_path(const char *plugin_dir, char *out, size_t n)
{
    const char *env = getenv(ICD_ENV_PATH);
    if (env && *env) {
        snprintf(out, n, "%s", env);
        return;
    }
    snprintf(out, n, "%s/%s", plugin_dir, ICD_FILE_NAME);
}

static void verify_loader_extensions(int (*hits_fn)(void), int (*unloads_fn)(void))
{
    PFN_vkEnumerateInstanceExtensionProperties fn =
        (PFN_vkEnumerateInstanceExtensionProperties)g_loader_gipa(
            NULL, "vkEnumerateInstanceExtensionProperties");
    if (!fn) {
        LOGE("system loader does not resolve vkEnumerateInstanceExtensionProperties");
        return;
    }
    uint32_t total = 0;
    VkResult r = fn(NULL, &total, NULL);
    int has_surface = 0;
    int has_android_surface = 0;
    if ((r == VK_SUCCESS || r == VK_INCOMPLETE) && total > 0) {
        VkExtensionProperties *exts = calloc(total, sizeof(*exts));
        if (exts) {
            uint32_t written = total;
            VkResult r2 = fn(NULL, &written, exts);
            if (r2 == VK_SUCCESS || r2 == VK_INCOMPLETE) {
                if (written > total)
                    written = total;
                for (uint32_t i = 0; i < written; i++) {
                    if (!strcmp(exts[i].extensionName, VK_KHR_SURFACE_EXTENSION_NAME))
                        has_surface = 1;
                    else if (!strcmp(exts[i].extensionName, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME))
                        has_android_surface = 1;
                }
            } else {
                LOGW("vkEnumerateInstanceExtensionProperties -> VkResult=%d (count=%u)",
                     (int)r2, written);
            }
            free(exts);
        } else {
            LOGE("out of memory enumerating %u loader extensions", total);
        }
    } else if (r != VK_SUCCESS && r != VK_INCOMPLETE) {
        LOGW("vkEnumerateInstanceExtensionProperties -> VkResult=%d", (int)r);
    }
    int hits = hits_fn ? hits_fn() : -1;
    int unloads = unloads_fn ? unloads_fn() : -1;
    LOGI("PanVK loader ready: ext_count=%u VK_KHR_surface=%d VK_KHR_android_surface=%d linkerhook_hits=%d atomics_override=%d bc7_compact_auto=%d unloads=%d build=%s",
         total, has_surface, has_android_surface, hits, g_shader_atomics_override,
         g_bc7_compact_auto, unloads, PANVK_SHIM_DIAG ? "diag" : "clean");
#if !PANVK_SHIM_DIAG
    fprintf(stdout,
            "[PanVKShim] PanVK loader ready: ext_count=%u VK_KHR_surface=%d VK_KHR_android_surface=%d linkerhook_hits=%d atomics_override=%d bc7_compact_auto=%d unloads=%d\n",
            total, has_surface, has_android_surface, hits, g_shader_atomics_override,
            g_bc7_compact_auto, unloads);
    fflush(stdout);
#endif
    if (hits == 0) {
        LOGW("linkerhook was NOT hit yet; verify PanVK (not system driver) is selected on vkCreateInstance");
    }
}

__attribute__((unused)) static int flag_default_on(const char *name)
{
    const char *v = getenv(name);
    return !(v && v[0] == '0');
}

static int parse_bool_env(const char *value, int *out)
{
    if (!value || !*value)
        return 0;
    const char *start = value;
    const char *end = value + strlen(value);
    while (start < end && (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n'))
        start++;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n'))
        end--;
    size_t len = (size_t)(end - start);
    char buf[16];
    if (len == 0 || len >= sizeof(buf))
        return 0;
    for (size_t i = 0; i < len; i++) {
        char c = start[i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        buf[i] = c;
    }
    buf[len] = '\0';
    if (!strcmp(buf, "1") || !strcmp(buf, "true") ||
        !strcmp(buf, "yes") || !strcmp(buf, "on")) {
        *out = 1;
        return 1;
    }
    if (!strcmp(buf, "0") || !strcmp(buf, "false") ||
        !strcmp(buf, "no") || !strcmp(buf, "off")) {
        *out = 0;
        return 1;
    }
    return 0;
}

/* PanVK reports vertexPipelineStoresAndAtomics=false on PAN_ARCH 9..12
 * (Mali-G57/G68/G77/G78/G310/G610/G615/G620/G710/G715/G720) because those
 * GPUs may run vertex shaders for vertices a draw does not reference. Minecraft
 * with Iris requires this feature, so enable Mesa's drirc override before
 * PanVK creates its instance. Set pan_force_enable_shader_atomics=false to opt
 * out. */
static int enable_shader_atomics_override(void)
{
    const char *v = getenv(SHADER_ATOMICS_ENV);
    int enabled = 1;
    if (v && *v) {
        int parsed = 1;
        if (parse_bool_env(v, &parsed)) {
            enabled = parsed;
        } else {
            LOGW("%s=%s is not a recognized boolean; forcing true for Minecraft/Iris compatibility",
                 SHADER_ATOMICS_ENV, v);
            enabled = 1;
        }
    }
    const char *normalized = enabled ? "true" : "false";
    if (setenv(SHADER_ATOMICS_ENV, normalized, 1) != 0) {
        LOGW("setenv(%s=%s) failed: %s", SHADER_ATOMICS_ENV, normalized, strerror(errno));
        return 0;
    }
    return enabled;
}

/* PanVK decodes emulated BC7 textures exactly at four times their storage
 * size. On devices with 4 GB of RAM or less, default to PanVK's compact BC7
 * carrier (a quarter of the memory, visibly lossy) unless the user already
 * set PANVK_BC7_COMPACT. Set PANVK_BC7_COMPACT=0 to keep exact BC7. */
static int enable_bc7_compact_on_low_ram(void)
{
    const char *v = getenv(BC7_COMPACT_ENV);
    if (v && *v)
        return 0;

    unsigned long long kb = read_total_ram_kb();
    if (kb == 0 || kb > LOW_RAM_KB)
        return 0;
    if (setenv(BC7_COMPACT_ENV, "1", 1) != 0) {
        LOGW("setenv(%s=1) failed: %s", BC7_COMPACT_ENV, strerror(errno));
        return 0;
    }
    return 1;
}

static void load_once(void)
{
    /* Must run before panvk_CreateInstance parses its options. */
    g_shader_atomics_override = enable_shader_atomics_override();
    g_bc7_compact_auto = enable_bc7_compact_on_low_ram();

#if PANVK_SHIM_DIAG
    g_trace = flag_default_on("PANVK_SHIM_TRACE");
    g_prof = flag_default_on("PANVK_SHIM_PROF");
#else
    g_trace = 0;
    g_prof = 0;
#endif

    char plugin_dir[PATH_MAX];
    char icd_path[PATH_MAX];
    char icd_dir[PATH_MAX];
    const char *icd_base = NULL;

    resolve_plugin_dir(plugin_dir, sizeof(plugin_dir));
    resolve_icd_path(plugin_dir, icd_path, sizeof(icd_path));
    split_dir(icd_path, icd_dir, sizeof(icd_dir), &icd_base);

    struct android_namespace_t *primary_ns = linker_ns_load(plugin_dir, "panvk-primary");
    if (!primary_ns) {
        LOGE("failed to create primary linker namespace for %s", plugin_dir);
        return;
    }

    struct android_namespace_t *driver_ns = linker_ns_load(icd_dir, "panvk-driver");
    if (!driver_ns) {
        LOGE("failed to create driver linker namespace for %s", icd_dir);
        return;
    }

    /* Grab real libdl / libdl_android symbols BEFORE loading the global linkerhook. */
    void *dl_android = linker_ns_dlopen(primary_ns, "libdl_android.so", RTLD_LOCAL | RTLD_LAZY);
    void *real_android_dlopen_ext = (void *)&android_dlopen_ext;
    void *real_android_get_exported_ns = NULL;
    if (dl_android) {
        real_android_get_exported_ns = dlsym(dl_android, "android_get_exported_namespace");
    } else {
        LOGW("failed to open libdl_android.so: %s", dlerror());
    }
    /* Load the PanVK Android HAL ICD inside its isolated namespace. */
    g_icd = linker_ns_dlopen(driver_ns, icd_base, RTLD_LOCAL | RTLD_NOW);
    if (!g_icd) {
        LOGE("failed to load PanVK ICD (%s): %s", icd_path, dlerror());
        return;
    }
    g_icd_gipa = (PFN_vkGetInstanceProcAddr)dlsym(g_icd, "vk_icdGetInstanceProcAddr");
    g_icd_pdpa = (PFN_vkVoidFunction (*)(VkInstance, const char *))dlsym(
        g_icd, "vk_icdGetPhysicalDeviceProcAddr");
    if (!dlsym(g_icd, "HMI")) {
        LOGW("PanVK ICD %s does not export HMI; Android HAL loader may reject it", icd_path);
    }

    /* Load our global linker hook into panvk-primary so libpanvlk.so picks up
     * PanVK when it calls android_load_sphal_library("vulkan.*.so"). */
    void *linkerhook = linker_ns_dlopen(primary_ns, LINKERHOOK_FILE_NAME, RTLD_GLOBAL | RTLD_NOW);
    if (!linkerhook) {
        LOGE("failed to load %s from %s: %s", LINKERHOOK_FILE_NAME, plugin_dir, dlerror());
        return;
    }
    void *real_android_unload = NULL;
    void *vndksupport = linker_ns_dlopen(primary_ns, "libvndksupport.so", RTLD_LOCAL | RTLD_LAZY);
    if (vndksupport) {
        real_android_unload = dlsym(vndksupport, "android_unload_sphal_library");
    } else {
        LOGW("failed to open libvndksupport.so: %s", dlerror());
    }
    PFN_pass_handles pass_handles =
        (PFN_pass_handles)dlsym(linkerhook, "panvk_linkerhook_pass_handles");
    PFN_linkerhook_hits hits_fn =
        (PFN_linkerhook_hits)dlsym(linkerhook, "panvk_linkerhook_hits");
    PFN_linkerhook_unloads unloads_fn =
        (PFN_linkerhook_unloads)dlsym(linkerhook, "panvk_linkerhook_unloads");
    if (!pass_handles) {
        LOGE("panvk_linkerhook_pass_handles not found in %s", LINKERHOOK_FILE_NAME);
        return;
    }
    pass_handles(g_icd, real_android_dlopen_ext, real_android_get_exported_ns,
                 real_android_unload);

    /* Load a SONAME-patched copy of /system/lib64/libvulkan.so ("libpanvlk.so")
     * inside panvk-primary so it does not collide with this shim's SONAME. */
    const char *tmpdir = getenv("TMPDIR");
    g_loader = linker_ns_dlopen_unique(primary_ns, tmpdir, "libvulkan.so",
                                       PATCHED_LOADER_NAME, RTLD_LOCAL | RTLD_NOW);
    if (!g_loader) {
        LOGE("failed to load patched system Vulkan loader (%s)", PATCHED_LOADER_NAME);
        return;
    }

    g_loader_gipa = (PFN_vkGetInstanceProcAddr)dlsym(g_loader, "vkGetInstanceProcAddr");
    g_loader_gdpa = (PFN_vkGetDeviceProcAddr)dlsym(g_loader, "vkGetDeviceProcAddr");
    if (!g_loader_gipa) {
        LOGE("vkGetInstanceProcAddr missing in %s", PATCHED_LOADER_NAME);
        g_loader = NULL;
        return;
    }

    verify_loader_extensions(hits_fn, unloads_fn);
}

/* ---- Diagnostics (compiled out when PANVK_SHIM_DIAG=0) ------------------- */
#if PANVK_SHIM_DIAG

static unsigned long long now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000000ULL +
           (unsigned long long)ts.tv_nsec;
}

#define TRACE_MAX 1024
static char *g_seen[TRACE_MAX];
static unsigned g_seen_n = 0;
static pthread_mutex_t g_seen_mu = PTHREAD_MUTEX_INITIALIZER;

static int first_time(const char *kind, const char *name)
{
    char key[160];
    snprintf(key, sizeof(key), "%s:%s", kind, name);
    int res = 0;
    pthread_mutex_lock(&g_seen_mu);
    unsigned i;
    for (i = 0; i < g_seen_n; i++)
        if (!strcmp(g_seen[i], key))
            break;
    if (i == g_seen_n && g_seen_n < TRACE_MAX) {
        g_seen[g_seen_n++] = strdup(key);
        res = 1;
    }
    pthread_mutex_unlock(&g_seen_mu);
    return res;
}

static PFN_vkVoidFunction traced(const char *kind, const void *handle,
                                 const char *name, PFN_vkVoidFunction r)
{
    if (g_trace && first_time(kind, name))
        LOGI("TRACE %s(%s%s) -> %s", kind, handle ? "" : "NULL,", name,
             r ? "ok" : "NULL");
    return r;
}

enum {
    ST_SUBMIT, ST_PRESENT, ST_ACQUIRE, ST_WAITFENCE, ST_WAITSEM,
    ST_QWAIT, ST_DWAIT, ST_COUNT
};
static const char *const st_name[ST_COUNT] = {
    "submit", "present", "acquire", "waitFences", "waitSem",
    "queueWaitIdle", "deviceWaitIdle"
};

typedef struct { atomic_ullong n, tot, max; } Stat;
static Stat g_st[ST_COUNT];
static atomic_ullong g_frames, g_frame_tot, g_frame_max;
static atomic_ullong g_last_report, g_last_present;

#define FT_BUCKETS 64
static atomic_ullong g_ft_hist[FT_BUCKETS];
static atomic_ullong g_stutters;
static atomic_ullong g_acq_timeout, g_acq_notready, g_acq_subopt, g_acq_err;
static atomic_ullong g_present_subopt;

static void atomic_max_ull(atomic_ullong *a, unsigned long long v)
{
    unsigned long long cur = atomic_load_explicit(a, memory_order_relaxed);
    while (v > cur &&
           !atomic_compare_exchange_weak_explicit(
               a, &cur, v, memory_order_relaxed, memory_order_relaxed)) {
    }
}

static void record(int idx, unsigned long long dt)
{
    atomic_fetch_add_explicit(&g_st[idx].n, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_st[idx].tot, dt, memory_order_relaxed);
    atomic_max_ull(&g_st[idx].max, dt);
}

static void note_acquire_result(VkResult r)
{
    switch (r) {
    case VK_TIMEOUT:        atomic_fetch_add(&g_acq_timeout, 1);  break;
    case VK_NOT_READY:      atomic_fetch_add(&g_acq_notready, 1); break;
    case VK_SUBOPTIMAL_KHR: atomic_fetch_add(&g_acq_subopt, 1);   break;
    default: if (r < 0)     atomic_fetch_add(&g_acq_err, 1);      break;
    }
}

static void maybe_report(unsigned long long now)
{
    unsigned long long last = atomic_load(&g_last_report);
    if (last == 0) {
        atomic_compare_exchange_strong(&g_last_report, &last, now);
        return;
    }
    if (now - last < 1000000000ULL)
        return;
    if (!atomic_compare_exchange_strong(&g_last_report, &last, now))
        return;

    double elapsed_ms = (double)(now - last) / 1e6;
    unsigned long long frames = atomic_exchange(&g_frames, 0);
    unsigned long long ftot = atomic_exchange(&g_frame_tot, 0);
    unsigned long long fmax = atomic_exchange(&g_frame_max, 0);
    unsigned long long stut = atomic_exchange(&g_stutters, 0);

    unsigned long long hist[FT_BUCKETS];
    for (int b = 0; b < FT_BUCKETS; b++)
        hist[b] = atomic_exchange(&g_ft_hist[b], 0);

    int p50 = 0, p99 = 0;
    double low_fps = 0.0;
    if (frames) {
        unsigned long long cum = 0;
        for (int b = 0; b < FT_BUCKETS; b++) {
            cum += hist[b];
            if (!p50 && cum * 2 >= frames) p50 = b + 1;
            if (!p99 && cum * 100 >= frames * 99) { p99 = b + 1; break; }
        }
        unsigned long long k = frames / 100; if (!k) k = 1;
        unsigned long long acc = 0; double sum_ms = 0.0;
        for (int b = FT_BUCKETS - 1; b >= 0 && acc < k; b--) {
            unsigned long long take = hist[b];
            if (take > k - acc) take = k - acc;
            if (take) { sum_ms += (b + 0.5) * (double)take; acc += take; }
        }
        if (acc && sum_ms > 0.0) low_fps = 1000.0 * (double)acc / sum_ms;
    }

    char buf[1200];
    int o = snprintf(buf, sizeof(buf),
                     "PROF %.0fms frames=%llu fps=%.1f frame avg=%.1fms max=%.1fms "
                     "p50~%dms p99~%dms 1%%low=%.1ffps stut=%llu",
                     elapsed_ms, frames,
                     elapsed_ms > 0 ? frames * 1000.0 / elapsed_ms : 0.0,
                     frames ? ftot / 1e6 / (double)frames : 0.0, fmax / 1e6,
                     p50, p99, low_fps, stut);

    unsigned long long ato = atomic_exchange(&g_acq_timeout, 0);
    unsigned long long anr = atomic_exchange(&g_acq_notready, 0);
    unsigned long long asu = atomic_exchange(&g_acq_subopt, 0);
    unsigned long long aer = atomic_exchange(&g_acq_err, 0);
    unsigned long long psu = atomic_exchange(&g_present_subopt, 0);
    if ((ato || anr || asu || aer || psu) && o > 0 && (size_t)o < sizeof(buf))
        o += snprintf(buf + o, sizeof(buf) - (size_t)o,
                      " | acq(to=%llu,nr=%llu,sub=%llu,err=%llu) psub=%llu",
                      ato, anr, asu, aer, psu);

    for (int i = 0; i < ST_COUNT && o > 0 && (size_t)o < sizeof(buf); i++) {
        unsigned long long n = atomic_exchange(&g_st[i].n, 0);
        unsigned long long tot = atomic_exchange(&g_st[i].tot, 0);
        unsigned long long mx = atomic_exchange(&g_st[i].max, 0);
        if (!n)
            continue;
        o += snprintf(buf + o, sizeof(buf) - (size_t)o,
                      " | %s n=%llu avg=%.2fms max=%.1fms sum=%.0fms",
                      st_name[i], n, tot / 1e6 / (double)n, mx / 1e6, tot / 1e6);
    }
    LOGI("%s", buf);
}

#define TIMED(NAME, ST, RET, PARAMS, ARGS)                                     \
    static PFN_vk##NAME real_##NAME;                                           \
    static VKAPI_ATTR RET VKAPI_CALL timed_##NAME PARAMS                       \
    {                                                                          \
        unsigned long long t0 = now_ns();                                      \
        RET r = real_##NAME ARGS;                                              \
        record(ST, now_ns() - t0);                                             \
        return r;                                                              \
    }

TIMED(QueueSubmit, ST_SUBMIT, VkResult,
      (VkQueue q, uint32_t n, const VkSubmitInfo *i, VkFence f), (q, n, i, f))
TIMED(QueueSubmit2, ST_SUBMIT, VkResult,
      (VkQueue q, uint32_t n, const VkSubmitInfo2 *i, VkFence f), (q, n, i, f))
TIMED(QueueSubmit2KHR, ST_SUBMIT, VkResult,
      (VkQueue q, uint32_t n, const VkSubmitInfo2 *i, VkFence f), (q, n, i, f))
TIMED(WaitForFences, ST_WAITFENCE, VkResult,
      (VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t t),
      (d, n, f, all, t))
TIMED(WaitSemaphores, ST_WAITSEM, VkResult,
      (VkDevice d, const VkSemaphoreWaitInfo *info, uint64_t t), (d, info, t))
TIMED(WaitSemaphoresKHR, ST_WAITSEM, VkResult,
      (VkDevice d, const VkSemaphoreWaitInfo *info, uint64_t t), (d, info, t))
TIMED(QueueWaitIdle, ST_QWAIT, VkResult, (VkQueue q), (q))
TIMED(DeviceWaitIdle, ST_DWAIT, VkResult, (VkDevice d), (d))

static PFN_vkAcquireNextImageKHR real_AcquireNextImageKHR;
static VKAPI_ATTR VkResult VKAPI_CALL
timed_AcquireNextImageKHR(VkDevice d, VkSwapchainKHR s, uint64_t t,
                         VkSemaphore sem, VkFence f, uint32_t *idx)
{
    unsigned long long t0 = now_ns();
    VkResult r = real_AcquireNextImageKHR(d, s, t, sem, f, idx);
    record(ST_ACQUIRE, now_ns() - t0);
    note_acquire_result(r);
    return r;
}

static PFN_vkAcquireNextImage2KHR real_AcquireNextImage2KHR;
static VKAPI_ATTR VkResult VKAPI_CALL
timed_AcquireNextImage2KHR(VkDevice d, const VkAcquireNextImageInfoKHR *info,
                          uint32_t *idx)
{
    unsigned long long t0 = now_ns();
    VkResult r = real_AcquireNextImage2KHR(d, info, idx);
    record(ST_ACQUIRE, now_ns() - t0);
    note_acquire_result(r);
    return r;
}

static PFN_vkQueuePresentKHR real_QueuePresentKHR;
static atomic_uint g_present_errs;
static VKAPI_ATTR VkResult VKAPI_CALL
timed_QueuePresentKHR(VkQueue q, const VkPresentInfoKHR *info)
{
    unsigned long long t0 = now_ns();
    VkResult r = real_QueuePresentKHR(q, info);
    unsigned long long t1 = now_ns();
    record(ST_PRESENT, t1 - t0);

    unsigned long long prev = atomic_exchange(&g_last_present, t1);
    if (prev) {
        unsigned long long dt = t1 - prev;
        atomic_fetch_add(&g_frame_tot, dt);
        atomic_max_ull(&g_frame_max, dt);
        unsigned long long ms = dt / 1000000ULL;
        int b = ms >= FT_BUCKETS ? FT_BUCKETS - 1 : (int)ms;
        atomic_fetch_add(&g_ft_hist[b], 1);
        if (dt > 33000000ULL)
            atomic_fetch_add(&g_stutters, 1);
    }
    atomic_fetch_add(&g_frames, 1);
    if (r == VK_SUBOPTIMAL_KHR)
        atomic_fetch_add(&g_present_subopt, 1);
    else if (r != VK_SUCCESS && atomic_fetch_add(&g_present_errs, 1) < 5)
        LOGW("vkQueuePresentKHR -> VkResult=%d", (int)r);
    maybe_report(t1);
    return r;
}

static void join_names(char *out, size_t n, uint32_t count, const char *const *names)
{
    size_t o = 0;
    out[0] = 0;
    for (uint32_t i = 0; i < count && o + 2 < n; i++) {
        int w = snprintf(out + o, n - o, "%s%s", i ? "," : "", names[i]);
        if (w < 0 || (size_t)w >= n - o) {
            snprintf(out + n - 4, 4, "...");
            break;
        }
        o += (size_t)w;
    }
}

static PFN_vkCreateInstance real_CreateInstance;
static VKAPI_ATTR VkResult VKAPI_CALL
logged_CreateInstance(const VkInstanceCreateInfo *pCreateInfo,
                      const VkAllocationCallbacks *pAlloc,
                      VkInstance *pInstance)
{
    VkResult r = real_CreateInstance(pCreateInfo, pAlloc, pInstance);
    if (r == VK_SUCCESS && pInstance)
        atomic_store(&g_last_instance, *pInstance);
    if (pCreateInfo) {
        char exts[700];
        join_names(exts, sizeof(exts), pCreateInfo->enabledExtensionCount,
                   pCreateInfo->ppEnabledExtensionNames);
        const VkApplicationInfo *ai = pCreateInfo->pApplicationInfo;
        LOGI("vkCreateInstance -> VkResult=%d app=%s apiVersion=%u.%u.%u extensions(%u)=[%s]",
             (int)r, ai && ai->pApplicationName ? ai->pApplicationName : "(null)",
             ai ? VK_API_VERSION_MAJOR(ai->apiVersion) : 0,
             ai ? VK_API_VERSION_MINOR(ai->apiVersion) : 0,
             ai ? VK_API_VERSION_PATCH(ai->apiVersion) : 0,
             pCreateInfo->enabledExtensionCount, exts);
    }
    return r;
}

static PFN_vkCreateDevice real_CreateDevice;
static VKAPI_ATTR VkResult VKAPI_CALL
logged_CreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo *pInfo,
                    const VkAllocationCallbacks *pAlloc, VkDevice *pDev)
{
    VkResult r = real_CreateDevice(pd, pInfo, pAlloc, pDev);
    char exts[700];
    join_names(exts, sizeof(exts), pInfo ? pInfo->enabledExtensionCount : 0,
               pInfo ? pInfo->ppEnabledExtensionNames : NULL);
    LOGI("vkCreateDevice -> VkResult=%d extensions(%u)=[%s]", (int)r,
         pInfo ? pInfo->enabledExtensionCount : 0, exts);
    return r;
}

static PFN_vkCreateSwapchainKHR real_CreateSwapchainKHR;
static VKAPI_ATTR VkResult VKAPI_CALL
logged_CreateSwapchainKHR(VkDevice d, const VkSwapchainCreateInfoKHR *pInfo,
                          const VkAllocationCallbacks *pAlloc, VkSwapchainKHR *pSc)
{
    VkResult r = real_CreateSwapchainKHR(d, pInfo, pAlloc, pSc);
    if (pInfo)
        LOGI("vkCreateSwapchainKHR -> VkResult=%d images=%u format=%d extent=%ux%u presentMode=%d usage=0x%x",
             (int)r, pInfo->minImageCount, (int)pInfo->imageFormat,
             pInfo->imageExtent.width, pInfo->imageExtent.height,
             (int)pInfo->presentMode, (unsigned)pInfo->imageUsage);
    else
        LOGI("vkCreateSwapchainKHR -> VkResult=%d (no info)", (int)r);
    return r;
}

static PFN_vkGetPhysicalDeviceProperties real_GetPhysicalDeviceProperties;
static atomic_int g_props_logged;
static VKAPI_ATTR void VKAPI_CALL
logged_GetPhysicalDeviceProperties(VkPhysicalDevice pd, VkPhysicalDeviceProperties *pProps)
{
    real_GetPhysicalDeviceProperties(pd, pProps);
    if (pProps && atomic_exchange(&g_props_logged, 1) == 0) {
        uint32_t dv = pProps->driverVersion;
        LOGI("ICD device: name=%s api=%u.%u.%u driverVersion=0x%08x (%u.%u.%u) vendorID=0x%x",
             pProps->deviceName,
             VK_API_VERSION_MAJOR(pProps->apiVersion),
             VK_API_VERSION_MINOR(pProps->apiVersion),
             VK_API_VERSION_PATCH(pProps->apiVersion),
             dv, VK_API_VERSION_MAJOR(dv), VK_API_VERSION_MINOR(dv),
             VK_API_VERSION_PATCH(dv), pProps->vendorID);
    }
}

typedef struct {
    const char *name;
    void *real;
    PFN_vkVoidFunction wrapper;
    int always;
} WrapEnt;

#define W(n, always_) {"vk" #n, (void **)&real_##n, (PFN_vkVoidFunction)timed_##n, always_}
#define WL(n)         {"vk" #n, (void **)&real_##n, (PFN_vkVoidFunction)logged_##n, 1}

static const WrapEnt g_wraps[] = {
    W(QueueSubmit, 0),         W(QueueSubmit2, 0),
    W(QueueSubmit2KHR, 0),     W(QueuePresentKHR, 0),
    W(AcquireNextImageKHR, 0), W(AcquireNextImage2KHR, 0),
    W(WaitForFences, 0),       W(WaitSemaphores, 0),
    W(WaitSemaphoresKHR, 0),   W(QueueWaitIdle, 0),
    W(DeviceWaitIdle, 0),
    WL(CreateInstance),        WL(CreateDevice),
    WL(CreateSwapchainKHR),    WL(GetPhysicalDeviceProperties),
};

static PFN_vkVoidFunction maybe_wrap(const char *name, PFN_vkVoidFunction real)
{
    if (!real)
        return real;
    for (size_t i = 0; i < sizeof(g_wraps) / sizeof(g_wraps[0]); i++) {
        if (strcmp(g_wraps[i].name, name))
            continue;
        if (!g_wraps[i].always && !g_prof)
            return real;
        *(void **)g_wraps[i].real = (void *)real;
        return g_wraps[i].wrapper;
    }
    return real;
}

#else /* !PANVK_SHIM_DIAG */

static inline PFN_vkVoidFunction traced(const char *kind, const void *handle,
                                        const char *name, PFN_vkVoidFunction r)
{
    (void)kind; (void)handle; (void)name;
    return r;
}

static inline PFN_vkVoidFunction maybe_wrap(const char *name, PFN_vkVoidFunction real)
{
    (void)name;
    return real;
}

#endif /* PANVK_SHIM_DIAG */

/* ---- Correctness wrapper: reset cached gdpa on vkDestroyInstance --------- */
static _Atomic(PFN_vkDestroyInstance) real_DestroyInstance = NULL;
static VKAPI_ATTR void VKAPI_CALL
wrapped_DestroyInstance(VkInstance instance, const VkAllocationCallbacks *pAlloc)
{
    if (instance != VK_NULL_HANDLE) {
        VkInstance expected = instance;
        if (atomic_compare_exchange_strong(&g_last_instance, &expected, VK_NULL_HANDLE))
            atomic_store(&g_real_gdpa, NULL);
    }
    PFN_vkDestroyInstance destroy = atomic_load(&real_DestroyInstance);
    if (destroy)
        destroy(instance, pAlloc);
}

/* ---- Exported loader entry points ---------------------------------------- */
EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetDeviceProcAddr(VkDevice device, const char *pName);

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance instance, const char *pName)
{
    pthread_once(&g_once, load_once);
    if (!g_loader_gipa || !pName)
        return NULL;
    if (instance != VK_NULL_HANDLE &&
        atomic_load(&g_last_instance) == VK_NULL_HANDLE)
        atomic_store(&g_last_instance, instance);

    if (!strcmp(pName, "vkGetInstanceProcAddr"))
        return traced("gipa", instance, pName, (PFN_vkVoidFunction)vkGetInstanceProcAddr);
    if (!strcmp(pName, "vkGetDeviceProcAddr"))
        return traced("gipa", instance, pName, (PFN_vkVoidFunction)vkGetDeviceProcAddr);

    PFN_vkVoidFunction r = g_loader_gipa(instance, pName);
    if (!strcmp(pName, "vkDestroyInstance") && r) {
        atomic_store(&real_DestroyInstance, (PFN_vkDestroyInstance)r);
        return traced("gipa", instance, pName, (PFN_vkVoidFunction)wrapped_DestroyInstance);
    }
    r = maybe_wrap(pName, r);
    return traced("gipa", instance, pName, r);
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetDeviceProcAddr(VkDevice device, const char *pName)
{
    pthread_once(&g_once, load_once);
    if (!g_loader_gipa || !pName)
        return NULL;
    if (!strcmp(pName, "vkGetDeviceProcAddr"))
        return traced("gdpa", device, pName, (PFN_vkVoidFunction)vkGetDeviceProcAddr);

    PFN_vkGetDeviceProcAddr real = g_loader_gdpa;
    if (!real) {
        real = atomic_load(&g_real_gdpa);
        if (!real) {
            VkInstance inst = atomic_load(&g_last_instance);
            if (inst != VK_NULL_HANDLE) {
                real = (PFN_vkGetDeviceProcAddr)g_loader_gipa(inst, "vkGetDeviceProcAddr");
                if (real)
                    atomic_store(&g_real_gdpa, real);
            }
        }
    }
    if (!real)
        return NULL;
    PFN_vkVoidFunction r = real(device, pName);
    r = maybe_wrap(pName, r);
    return traced("gdpa", device, pName, r);
}

/* ---- Exported ICD entry points (forward to PanVK directly) --------------- */
typedef VkResult (VKAPI_PTR *PFN_shim_negotiate)(uint32_t *);

EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *pSupportedVersion)
{
    pthread_once(&g_once, load_once);
    if (!pSupportedVersion || !g_icd)
        return VK_ERROR_INITIALIZATION_FAILED;
    PFN_shim_negotiate neg = (PFN_shim_negotiate)dlsym(
        g_icd, "vk_icdNegotiateLoaderICDInterfaceVersion");
    if (neg)
        return neg(pSupportedVersion);
    if (*pSupportedVersion > WANTED_ICD_INTERFACE_VERSION)
        *pSupportedVersion = WANTED_ICD_INTERFACE_VERSION;
    return VK_SUCCESS;
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance instance, const char *pName)
{
    pthread_once(&g_once, load_once);
    if (!g_icd_gipa || !pName)
        return NULL;
    return g_icd_gipa(instance, pName);
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetPhysicalDeviceProcAddr(VkInstance instance, const char *pName)
{
    pthread_once(&g_once, load_once);
    if (!g_icd_pdpa || !pName)
        return NULL;
    return g_icd_pdpa(instance, pName);
}
