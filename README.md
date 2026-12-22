# MaliPanVK-RendererPlugin

[![Build APK](https://github.com/TheoLore/MaliPanVK-RendererPlugin/actions/workflows/build.yml/badge.svg)](https://github.com/TheoLore/MaliPanVK-RendererPlugin/actions/workflows/build.yml)

An installable **Mali-only renderer plugin APK for Copper Launcher**: a native **Vulkan renderer path with no Zink and no OpenGL/GLES renderer**. It bundles PanVK (`libvulkan_panfrost.so`, Mesa 27.0.0-devel) from [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk) and a Vulkan loader shim (`libvulkan.so`) based on the CopperLauncher V1 renderer plugin format.

The plugin talks to the stock Android Arm kbase driver (`/dev/mali0`). No root, no kernel driver replacement, no custom Turnip package.

## Download

Grab the signed APK from the [latest release](../../releases/latest):

- `MaliPanVK-RendererPlugin-1.0.2.apk` — clean release build (`PANVK_SHIM_DIAG=0`)
- Diagnostic builds are produced on demand from the GitHub Actions workflow (`shim_diag=true`) and are not attached to releases.

## Requirements

| Item | Requirement |
| --- | --- |
| Launcher | Copper Launcher with V1 renderer plugin support (`fclPlugin=true` metadata) |
| Minecraft | Java Edition 26.2+ using the native Vulkan renderer (`preferredGraphicsBackend=vulkan`) |
| Android | Android 12 (API 31) or newer |
| ABI | `arm64-v8a` only |
| GPU | Arm Mali GPU supported by PanVK (see table below) |
| Kernel driver | Stock Arm kbase exposing `/dev/mali0` (root-free) |
| Launcher driver setting | Vulkan driver = **System driver** |

## Installation and setup

1. Download and install `MaliPanVK-RendererPlugin-1.0.2.apk` on the device. Open **Mali PanVK Renderer** once; the device check screen reports the Android version, ABI, SoC and whether `/dev/mali0` is present.
2. Open **Copper Launcher → Settings → Video and renderer → Renderer** and select **Mali PanVK (Vulkan)** (it appears as `Mali PanVK (Vulkan) (from plugin <app label>)`).
3. On the same settings screen, set **Vulkan Driver → System driver**. Do not choose Turnip, the built-in driver, or another custom driver: this plugin replaces the `libvulkan.so` handle of the game with its own shim, which only happens on the system-driver path.
4. Edit the Minecraft instance → **Graphics backend → Vulkan**. For Minecraft 26.2+, Copper writes `preferredGraphicsBackend:vulkan` into `options.txt`.
5. On 4 GB RAM devices, set the instance **Java heap to about 600 MB** to leave room for PanVK and the GPU buffers.
6. Launch the instance.

### What you should see in the logs

The shim logs errors and one startup summary line to logcat under the tag `PanVKShim`, and mirrors them to stdout so launcher log views show them too:

```text
[PanVKShim] PanVK loader ready: ext_count=15 VK_KHR_surface=1 VK_KHR_android_surface=1 linkerhook_hits=1 atomics_override=1 unloads=0
```

`atomics_override=1` confirms the shim enabled `pan_force_enable_shader_atomics` before PanVK created its instance (see below). `unloads` counts intercepted unload requests for the bundled ICD; it is normally `0` at startup.

If the plugin was found but `setupRenderer()` failed, Copper silently falls back to GL4ES. Check `PluginRenderSpec`, `MojoExec`, `GameRenderer` and `PanVKShim` in logcat.

## What is inside the APK

| File in `lib/arm64-v8a/` | Purpose |
| --- | --- |
| `libvulkan.so` | Loader shim (SONAME `libvulkan.so`). Exports `vkGetInstanceProcAddr`, `vkGetDeviceProcAddr` and the three `vk_icd*` entry points. Preloaded by Copper via `DLOPEN=libvulkan.so`. Loads the bundled PanVK ICD in a private `panvk-driver` namespace, then loads a SONAME-patched copy of the system `libvulkan.so` loader (`libpanvlk.so`) in a `panvk-primary` namespace and forwards the loader entry points to it. |
| `libpanvk_linkerhook.so` | `DF_1_GLOBAL` hook loaded into `panvk-primary` so the patched system `libvulkan.so` resolves Vulkan HAL lookups (`vulkan.*.so`) to the already-loaded PanVK ICD instead of the vendor HAL. Also protects the bundled ICD handle from `android_unload_sphal_library` and forwards unloads for other handles. |
| `libvulkan_panfrost.so` | Upstream PanVK ICD from [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk) release **v1.7.0** (Mesa `27.0.0-devel`, `git-f43437501d`, Vulkan 1.3.370, packageVersion 14, minApi 31). SHA-256: `7ec4ffa9cfd141f3e38f9b1999a9ed8e17d4acce4fa0cce88edb1567fe926482`. |
| `libGLMojo.so` | Placeholder library with no OpenGL symbols. Copper's V1 metadata format requires a `libGl:libEgl` pair and checks that the GL file exists; the Vulkan renderer never calls it. |

Manifest metadata (the V1 plugin contract):

```text
fclPlugin   = true
des         = Mali PanVK (Vulkan)
renderer    = panvk-panfrost:libGLMojo.so:libEGL.so
boatEnv     = DLOPEN=libvulkan.so
pojavEnv    = DLOPEN=libvulkan.so
minMCVer    = 26.2
maxMCVer    =
```

`pojavEnv` deliberately does not contain `POJAV_RENDERER` (Sodium refuses to start with it). The renderer id contains `panfrost`, so Copper's `PluginRenderSpec` prepares the system `libEGL.so` in desktop-GL mode rather than GLES mode.

## How it works

1. Copper's `PluginManager` discovers the APK through its launcher activity and `fclPlugin=true` metadata, and lists **Mali PanVK (Vulkan)** as a renderer.
2. `PluginRenderSpec.setupRenderer()` reads `pojavEnv` → `DLOPEN=libvulkan.so`, resolves the bundled library path in the plugin's extracted `nativeLibraryDir`, and calls `System.load(<plugin>/libvulkan.so)` before the JVM starts.
3. `MojoExec.prepareEgl("libEGL.so", useBypass=false, useGles=false, 0)` loads the system EGL library so Copper's LWJGL hook knows the renderer is a desktop-GL-style backend.
4. When LWJGL asks for `libvulkan.so`, Copper's hook calls `mojoexec_acq_vulkan_handle()`. Because the Vulkan driver setting is **System driver**, it runs `dlopen("libvulkan.so")`, which resolves to the already-loaded shim by SONAME.
5. On the first `vkGetInstanceProcAddr`/`vkGetDeviceProcAddr` call, the shim resolves `libvulkan_panfrost.so` next to itself (`PANVK_ICD_PATH` can override the path), creates two isolated linker namespaces with `android_create_namespace`/`android_link_namespaces` (the same helpers Copper uses for custom drivers, adapted from `mojoexec`), and loads the PanVK ICD into `panvk-driver`. The namespaces give PanVK access to its platform libraries (`libc++.so`, `libhardware.so`, `libsync.so`, `libui.so`) without adding them to the APK. If namespace creation fails, the shim logs the error and aborts loading.
6. The shim loads `libpanvk_linkerhook.so` into `panvk-primary`, then loads a SONAME-patched copy of `/system/lib64/libvulkan.so` (`libpanvlk.so`) into that namespace. The system loader provides the real Android `VK_KHR_surface`, `VK_KHR_android_surface` and `VK_KHR_swapchain` implementation. When it asks for the vendor Vulkan HAL (`vulkan.<variant>.so`), the linkerhook returns the already-loaded PanVK ICD handle, so the system loader drives PanVK directly. The shim forwards `vkGetInstanceProcAddr`/`vkGetDeviceProcAddr` to that loader and also exports the three `vk_icd*` entry points forwarded directly to PanVK for direct-ICD use.
7. The system loader later calls `android_unload_sphal_library` when it closes the HAL; the linkerhook intercepts that call, keeps the bundled PanVK handle loaded while the shim owns it, and forwards unloads for all other handles. The only shim-side correctness wrapper is `vkDestroyInstance`, which resets the cached device-proc state; there is no surface registry or `ANativeWindow` acquire/release layer in the working path.

`TMPDIR` is already set to Copper's cache directory by `JavaRunner` before the first shim call, so PanVK's disk shader cache lives in app-private storage automatically.

### Minecraft/Iris feature requirement on Valhall GPUs

Minecraft with Iris requires `VkPhysicalDeviceFeatures2.vertexPipelineStoresAndAtomics` (Iris adds it to its required feature set). PanVK reports that feature as unsupported on `PAN_ARCH` 9–12 — Mali-G57, G68, G77, G78, G310, G610, G615, G620, G710, G715 and G720 — because those GPUs may run vertex shaders for vertices a draw does not reference.

Before creating the PanVK instance, the shim normalizes Mesa's drirc option `pan_force_enable_shader_atomics`: an explicit `false` (or `0`, `no`, `off`) disables the override, while an unset or unrecognized value is forced to `true` so Minecraft and Iris can initialize. The effective value is shown as `atomics_override=1` in the startup summary line. Set `pan_force_enable_shader_atomics=false` in the instance environment to disable it; Minecraft with Iris will then reject PanVK on these GPUs.

Caveat: this is a Mesa debug option. Shader packs that actually perform storage image or buffer writes in the vertex shader can produce incorrect results on these GPUs because unused vertices may still run the vertex shader. Vanilla Minecraft and shader packs that do not use vertex-stage stores are unaffected.

## Supported Mali GPUs

From the `mali-panvk` device support documentation:

- **Bifrost:** Mali-G31, G51, G52, G71, G72, G76
- **Valhall (1st gen):** Mali-G57, G68, G77, G78
- **Valhall / 5th-gen CSG:** Mali-G610, G615, G710, G715, G720, Immortalis-G925, Immortalis-G1-Ultra

Adreno, PowerVR and other GPU families are not supported. Vendor system Vulkan drivers are bypassed entirely: PanVK drives Mali hardware directly over the kbase `/dev/mali0` interface.

## Performance notes

- PanVK's kbase backend is a portability-focused Vulkan implementation, not a vendor-optimized blitter. Expect modest frame rates on mid-range devices: field reports for similar native Vulkan Minecraft 26.x setups on Mali-G68 show roughly **18–25 FPS at 100% resolution** and **30–55 FPS** at reduced render resolution, with present times around 30–45 ms.
- Render distance, resolution scale and simulation distance have the largest effect. Use the **BC7 compact** mode and disable the shader cache on memory-constrained devices if needed.
- First launch compiles pipelines and is slower than later launches (unless the shader cache is disabled).

## Tuning environment variables

These can be added to Copper's per-instance custom environment variables (or equivalent launcher settings).

| Variable | Effect |
| --- | --- |
| `PANVK_BC7_COMPACT=1` | Quarter-memory BC7 emulation (visibly lossy on block textures; keeps BC7 emulated in ASTC 4x4/BC3). Useful on low-RAM devices. |
| `PANVK_FORCE_IDVS=1` | Force index-driven vertex shading. |
| `PANVK_NO_MEDIUMP=1` | Disable mediump precision optimizations. |
| `MESA_SHADER_CACHE_DISABLE=true` | Disable PanVK's disk shader cache. |
| `PANVK_DEBUG=startup` | PanVK startup diagnostics in logcat. |
| `PANVK_ICD_PATH=/absolute/path/libvulkan_panfrost.so` | Shim-only: load the ICD from another path (debugging). |
| `pan_force_enable_shader_atomics=true\|false` | Mesa drirc option that enables `vertexPipelineStoresAndAtomics` on Valhall/5th-gen GPUs. The shim sets it to `true` when unset so Minecraft with Iris can initialize; set it to `false` to opt out. The shim normalizes common boolean spellings (`1/0`, `true/false`, `yes/no`, `on/off`) and forces `true` for unrecognized values because Mesa only accepts the exact strings `true` and `false`. |

## Diagnostics

Release builds set `PANVK_SHIM_DIAG=0`: the shim logs only errors and a single ICD-load line to logcat under the tag `PanVKShim`, writes nothing to stderr, and compiles out the TRACE/PROF instrumentation. Logcat tags to inspect: `PanVKShim`, the helper tags (`nsbypass.c`, `func_locator.c`, `fake_dlfcn.c`), `PluginRenderSpec`, `MojoExec`, `GameRenderer`.

Diagnostic builds set `PANVK_SHIM_DIAG=1` (trigger the workflow manually with `shim_diag` checked, or run `./gradlew assembleRelease -PpanvkShimDiag=1`) and add:

- `PANVK_SHIM_TRACE` (default on, `0` disables) — log each newly requested Vulkan function.
- `PANVK_SHIM_PROF` (default on, `0` disables) — per-frame and per-call timing: 1-second `PROF` reports with FPS, frame-time histogram p50/p99, approximate 1% low, stutter count, acquire result counters, and per-function submit/present/acquire/wait timings.
- `vkCreateInstance`, `vkCreateDevice`, `vkCreateSwapchainKHR`, `vkEnumeratePhysicalDevices` and first-device-properties logs.
- stderr mirroring of shim logs (useful for launcher logs); set `PANVK_SHIM_QUIET=1` to suppress it.

## Troubleshooting

| Symptom | Check |
| --- | --- |
| Plugin not listed in Copper | Install the APK normally, open it once, and re-open Copper's Video and renderer settings. Requires an arm64 device on Android 12+. |
| Game falls back to GL4ES / OpenGL | Confirm **Renderer = Mali PanVK (Vulkan)** and **Vulkan Driver = System driver**. Check logcat for `PanVKShim` errors such as `dlopen(...libvulkan_panfrost.so) failed` or `Failed to preload plugin library libvulkan.so`. |
| Crash or Vulkan initialisation error | Make sure Minecraft 26.2+ is set to the **Vulkan** graphics backend. Update to the latest release APK. When reporting an issue, attach logcat with the diagnostic build (`PANVK_SHIM_TRACE`/`PANVK_SHIM_PROF`). |
| `does not support required features ... missing: [VkPhysicalDeviceFeatures2.vertexPipelineStoresAndAtomics]` | Confirm the startup line shows `atomics_override=1` and that `pan_force_enable_shader_atomics` is not set to `false` in the instance environment. This feature is required by Minecraft with Iris on Valhall GPUs; the shim enables it automatically. |
| `Failed to create window for OpenGL context: Couldn't find matching EGL config` / `WindowInitFailed` | This is the OpenGL fallback failing after the Vulkan backend was rejected. Fix the Vulkan rejection (see the row above); the plugin has no OpenGL/EGL renderer. |
| `vk_icdGetInstanceProcAddr not found` | The extracted `libvulkan_panfrost.so` is missing or corrupted: reinstall the APK and verify `/data/app/.../io.github.theolore.malipanvk-.../lib/arm64/libvulkan_panfrost.so` exists. |
| Device check says `/dev/mali0` not found | The device does not expose the stock Arm kbase device node; this plugin cannot run on it. |
| Low FPS | Reduce resolution scale/render distance, try `PANVK_BC7_COMPACT=1`, close background apps, and keep ~600 MB heap on 4 GB devices. |

## Building from source

The repository builds in GitHub Actions (`.github/workflows/build.yml`) on `ubuntu-latest`:

- JDK 17, Android SDK platform 34, build-tools 34.0.0, NDK `27.0.12077973`, CMake `3.22.1`
- Gradle wrapper 8.7, Android Gradle Plugin 8.5.1, Kotlin 1.9.0
- `./gradlew assembleRelease -PpanvkShimDiag=<0|1>`

Release signing uses an untracked `keystore.properties` at the repository root (template: `keystore.properties.example`). In CI, the workflow writes it from four repository secrets:

| Secret | Content |
| --- | --- |
| `KEYSTORE_BASE64` | base64 of the PKCS12/JKS release keystore |
| `KEYSTORE_PASSWORD` | keystore password |
| `KEY_ALIAS` | key alias |
| `KEY_PASSWORD` | key password |

Workflow triggers: pushes to `main`, pull requests, tags `v*` (creates a GitHub release with the APK), and manual `workflow_dispatch` with optional `shim_diag`.

Every CI build runs `scripts/verify_apk.sh`, which checks:

- APK signature (`apksigner verify`)
- Manifest metadata (`fclPlugin`, `des`, `renderer`, `pojavEnv`, `boatEnv`, `minMCVer`, `maxMCVer`), package/version, minSdk 31, targetSdk 34, `arm64-v8a` only, `extractNativeLibs=true`
- All four libraries compressed in the APK (legacy packaging) and bundled license assets present
- Shim exports (`vkGetInstanceProcAddr`, `vkGetDeviceProcAddr`, `vk_icdGetInstanceProcAddr`, `vk_icdGetPhysicalDeviceProcAddr`, `vk_icdNegotiateLoaderICDInterfaceVersion`), shader-atomics override and unload-protection strings, SONAME `libvulkan.so`, only public `DT_NEEDED` libraries, clean vs diagnostic build contents
- Linkerhook exports (`panvk_linkerhook_pass_handles`, `panvk_linkerhook_hits`, `panvk_linkerhook_unloads`, `android_dlopen_ext`, `android_load_sphal_library`, `android_unload_sphal_library`, `atrace_get_enabled_tags`) and `DF_1_GLOBAL`
- `libGLMojo.so` SONAME, all libraries ELF64 AArch64 with 16 KB (`0x4000`) LOAD alignment
- `libvulkan_panfrost.so` SHA-256 matches the upstream v1.7.0 binary

Local build prerequisites: JDK 17, Android SDK 34 + build-tools 34.0.0, NDK 27.0.12077973, CMake 3.22.1, and `ANDROID_HOME` set. Then `./gradlew assembleRelease` (create `keystore.properties` for a signed APK).

## Repository layout

```text
.github/workflows/build.yml     CI: build, verify, upload APK, release on tags
app/build.gradle.kts            Android config, plugin metadata placeholders, CMake wiring
app/src/main/AndroidManifest.xml
app/src/main/java/io/github/theolore/malipanvk/MainActivity.kt
app/src/main/java/io/github/theolore/malipanvk/MaliPanVKApp.kt
app/src/main/res/               Material 3 layouts, strings, drawables, theme
app/src/main/cpp/               CMakeLists.txt, panvk_shim.c, panvk_linkerhook.c, namespace/ELF helpers, GL stub
app/src/main/jniLibs/arm64-v8a/libvulkan_panfrost.so   Prebuilt PanVK v1.7.0 ICD
app/src/main/assets/licenses/   License texts bundled into the APK
licenses/                       License texts, notices and PanVK meta.json
scripts/verify_apk.sh           Post-build APK verification
```

## Credits and licenses

- **PanVK / mali-panvk** — [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk), MIT License; Mesa contributors. Bundled notices: `licenses/PanVK-NOTICE.txt`, `licenses/PanVK-THIRD_PARTY_NOTICES.md`.
- **panvk_shim.c** — original design by d4urw ([Basalt Driver](https://github.com/PlazasCristofher/Basalt-Driver), Apache-2.0); v5 modifications by xzvince2; v6 changes for this plugin under Apache-2.0. See `licenses/shim-NOTICE.txt` and `licenses/panvk-shim-Apache-2.0.txt`.
- **Isolated linker namespace helpers and linkerhook** — adapted from [MojoLauncher/mojoexec](https://github.com/MojoLauncher/mojoexec) by Maksim Belov, MIT License (`licenses/Copper-mojoexec-MIT.txt`).
- **Plugin scaffold** — [CopperLauncher/RendererPlugin](https://github.com/CopperLauncher/RendererPlugin) V1 template.

This is an independent community plugin, not an official CopperLauncher release. Use at your own risk; Minecraft and CopperLauncher are trademarks of their respective owners.
