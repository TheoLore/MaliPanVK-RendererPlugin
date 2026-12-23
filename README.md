# MaliPanVK-RendererPlugin

[![Build APK](https://github.com/TheoLore/MaliPanVK-RendererPlugin/actions/workflows/build.yml/badge.svg)](https://github.com/TheoLore/MaliPanVK-RendererPlugin/actions/workflows/build.yml)

An installable **Mali-only renderer plugin APK for Copper Launcher** that provides a native Vulkan renderer with no Zink and no OpenGL/GLES translation layer.

It contains a loader shim (`libvulkan.so`) and builds PanVK (`libvulkan_panfrost.so`, based on Mesa `27.0.0-devel`) directly from the vendored [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk) source in `third_party/mali-panvk` (v1.7.0 / r11, commit `f434375`). No prebuilt driver binary is stored in the repository.

The driver talks to the stock Android Arm kbase kernel driver (`/dev/mali0`). No root, no kernel driver replacement, no custom Turnip package.

## Download

Grab the signed APK from the [latest release](../../releases/latest):

- `MaliPanVK-RendererPlugin-1.1.0.apk` — clean release build (`PANVK_SHIM_DIAG=0`)
- Diagnostic builds (`PANVK_SHIM_DIAG=1`) are produced on demand from the GitHub Actions workflow and are not attached to releases.

## Requirements

| Item | Requirement |
| --- | --- |
| Launcher | Copper Launcher with V1 renderer plugin support (`fclPlugin=true` metadata) |
| Minecraft | Java Edition 26.2+ with the native Vulkan renderer (`preferredGraphicsBackend=vulkan`) |
| Android | Android 12 (API 31) or newer |
| ABI | `arm64-v8a` only |
| GPU | Arm Mali GPU supported by PanVK (see list below) |
| Kernel driver | Stock Arm kbase exposing `/dev/mali0` |
| Launcher driver setting | Vulkan driver = **System driver** |

## Setup

1. Install the APK and open **Mali PanVK Renderer** once. The status card checks Android, ABI and `/dev/mali0`.
2. In Copper Launcher: **Settings → Video and renderer → Renderer → Mali PanVK (Vulkan)**.
3. On the same screen, set **Vulkan Driver → System driver**. Do not choose Turnip or another custom driver.
4. Edit the Minecraft instance → **Graphics backend → Vulkan**. For Minecraft 26.2+, Copper writes `preferredGraphicsBackend:vulkan` to `options.txt`.
5. On 4 GB RAM devices the plugin automatically caps the Java heap at **600 MB** before the JVM starts, overriding Copper's memory slider. Leave the slider as-is.

### Memory guidance

Minecraft's heap and PanVK's GPU allocations come from the same physical RAM. Copper always passes `-Xms<N>` and `-Xmx<N>` from its global **Memory allocation** slider and can set both to almost the whole device RAM. On a 4 GB phone that leaves no room for PanVK, so world loading stalls or thrashes.

To prevent this, `libvulkan.so` sets `_JAVA_OPTIONS=-Xms256M -Xmx600M` in its library constructor on devices with **4 GB RAM or less**, which HotSpot parses after Copper's command-line options. This is logged in logcat as `low RAM: capping Java heap via _JAVA_OPTIONS=...` and shows up as `Picked up _JAVA_OPTIONS` in the game log. If `_JAVA_OPTIONS` already contains `-Xmx`, the plugin leaves it alone. On larger devices, set Copper's memory slider as usual (~1–2 GB) and close background apps.

## Startup log

The clean shim logs errors and one startup summary under the `PanVKShim` tag and mirrors it to stdout so launcher log views show it:

```text
[PanVKShim] PanVK loader ready: ext_count=15 VK_KHR_surface=1 VK_KHR_android_surface=1 linkerhook_hits=1 atomics_override=1 bc7_compact_auto=1 unloads=0
```

- `atomics_override=1` — the shim enabled `pan_force_enable_shader_atomics` before PanVK created its instance (`0` if you set it to `false`).
- `bc7_compact_auto=1` — the shim defaulted `PANVK_BC7_COMPACT=1` because the device has 4 GB RAM or less (`0` if you set it yourself or have more RAM).
- `unloads` counts intercepted unload requests for the bundled ICD; normally `0` at startup.

If the plugin was found but setup failed, Copper silently falls back to GL4ES. Check `PluginRenderSpec`, `MojoExec`, `GameRenderer` and `PanVKShim` in logcat.

## What is inside the APK

| File in `lib/arm64-v8a/` | Purpose |
| --- | --- |
| `libvulkan.so` | Loader shim (SONAME `libvulkan.so`). Exports `vkGetInstanceProcAddr`, `vkGetDeviceProcAddr` and the three `vk_icd*` entry points. Preloaded by Copper via `DLOPEN=libvulkan.so`. Loads the bundled PanVK ICD in a private `panvk-driver` namespace, then loads a SONAME-patched copy of the system `libvulkan.so` loader (`libpanvlk.so`) in a `panvk-primary` namespace and forwards the loader entry points to it. |
| `libpanvk_linkerhook.so` | `DF_1_GLOBAL` hook loaded into `panvk-primary` so the patched system `libvulkan.so` resolves Vulkan HAL lookups (`vulkan.*.so`) to the already-loaded PanVK ICD instead of the vendor HAL. Also protects the bundled ICD handle from `android_unload_sphal_library` and forwards unloads for other handles. |
| `libvulkan_panfrost.so` | PanVK ICD built from `third_party/mali-panvk` (Mesa `27.0.0-devel`, v1.7.0 / r11, Vulkan 1.3.370 headers, minSdk 31). |
| `libGLMojo.so` | Placeholder library with no OpenGL symbols. Copper's V1 metadata requires a `libGl:libEgl` pair and checks that the GL file exists; the Vulkan renderer never calls it. |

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

1. Copper discovers the APK through its launcher activity and `fclPlugin=true` metadata, and lists **Mali PanVK (Vulkan)** as a renderer.
2. `PluginRenderSpec.setupRenderer()` reads `pojavEnv` → `DLOPEN=libvulkan.so`, resolves the bundled library in the plugin's extracted `nativeLibraryDir`, and loads the shim before the game JVM starts.
3. `MojoExec.prepareEgl("libEGL.so", useBypass=false, useGles=false, 0)` loads the system EGL library so Copper's LWJGL hook knows the renderer is a desktop-GL-style backend.
4. When LWJGL asks for `libvulkan.so`, Copper's hook calls `mojoexec_acq_vulkan_handle()`. With **System driver** selected, it runs `dlopen("libvulkan.so")`, which resolves to the already-loaded shim by SONAME.
5. On the first `vkGetInstanceProcAddr`/`vkGetDeviceProcAddr` call, the shim resolves `libvulkan_panfrost.so` next to itself (`PANVK_ICD_PATH` can override the path), creates two isolated linker namespaces with `android_create_namespace`/`android_link_namespaces`, and loads PanVK into `panvk-driver`. The namespaces give PanVK access to platform libraries (`libc++.so`, `libhardware.so`, `libsync.so`, `libnativewindow.so`, runtime `libui.so`) without bundling them.
6. The shim loads `libpanvk_linkerhook.so` into `panvk-primary`, then loads a SONAME-patched copy of `/system/lib64/libvulkan.so` (`libpanvlk.so`) into that namespace. The system loader provides the real Android `VK_KHR_surface`, `VK_KHR_android_surface` and `VK_KHR_swapchain` implementation. When it requests the vendor Vulkan HAL (`vulkan.<variant>.so`), the linkerhook returns the already-loaded PanVK ICD handle.
7. When the system loader calls `android_unload_sphal_library`, the linkerhook keeps the bundled PanVK handle loaded while the shim owns it and forwards unloads for all other handles. The only shim-side Vulkan wrapper is `vkDestroyInstance`, which resets cached device-proc state.

`TMPDIR` is set to Copper's cache directory by `JavaRunner` before the first shim call, so PanVK's disk shader cache lives in app-private storage automatically.

## Built-in defaults

The shim sets sensible Mesa/PanVK options before the ICD initializes. No environment variables are needed for normal use.

| Option | Behavior |
| --- | --- |
| `pan_force_enable_shader_atomics` | Forced to `true` when unset (Minecraft/Iris require `vertexPipelineStoresAndAtomics` on Valhall `PAN_ARCH` 9–12). Common boolean spellings are normalized; an explicit `false`/`0` is respected. |
| `PANVK_BC7_COMPACT` | Defaulted to `1` on devices with **4 GB RAM or less** when unset. Emulated BC7 then uses a quarter of the memory (visibly lossy). Set `PANVK_BC7_COMPACT=0` to keep exact BC7, or `=1` to force compact mode on any device. |
| Disk shader cache | Left enabled; lives in `$TMPDIR` (Copper's cache directory). |

Optional overrides for troubleshooting:

| Variable | Effect |
| --- | --- |
| `PANVK_ICD_PATH` | Shim-only: load `libvulkan_panfrost.so` from another path. |
| `PANVK_BC7_COMPACT=0\|1` | Override the low-RAM BC7 compact default. |
| `_JAVA_OPTIONS=...` | On 4 GB devices, if this already contains `-Xmx`, the automatic heap cap is skipped; otherwise the shim appends `-Xms256M -Xmx600M` before the JVM starts. |
| `pan_force_enable_shader_atomics=false` | Opt out of the shader atomics override (Iris will reject PanVK on Valhall). |
| `MESA_SHADER_CACHE_DISABLE=true` | Disable PanVK's disk shader cache. |
| `PANVK_DEBUG=startup` | PanVK startup diagnostics in logcat. |

Do **not** set `PANVK_FORCE_IDVS=1`: index-driven vertex shading is intentionally disabled on Bifrost because it produces broken draws there. `PANVK_NO_MEDIUMP=1` forces 32-bit `mediump` and is only a diagnostic switch.

## Supported Mali GPUs

- **Bifrost:** Mali-G31, G51, G52, G71, G72, G76
- **Valhall (1st gen):** Mali-G57, G68, G77, G78
- **Valhall / 5th-gen CSG:** Mali-G610, G615, G710, G715, G720, Immortalis-G925, Immortalis-G1-Ultra

Adreno, PowerVR and other GPU families are not supported. System vendor Vulkan drivers are bypassed entirely.

## Performance notes

- PanVK's kbase backend prioritizes portability over peak performance. Field reports for native Vulkan Minecraft 26.x setups on Mali-G68 show roughly **18–25 FPS at 100% resolution** and **30–55 FPS** at reduced render resolution, with present times around 30–45 ms.
- Render distance, resolution scale and simulation distance have the largest effect.
- First launch compiles pipelines and is slower than later launches.
- On 4 GB devices, the default compact BC7 mode plus the automatic 600 MB Java heap cap gives the best chance of stable world loading.

## Diagnostics

Release builds use `PANVK_SHIM_DIAG=0`: the shim logs only errors and the startup summary under `PanVKShim` (mirrored to stdout), writes nothing to stderr, and compiles out TRACE/PROF instrumentation.

Diagnostic builds use `PANVK_SHIM_DIAG=1` (run the workflow manually with `shim_diag` enabled, or `./gradlew assembleRelease -PpanvkShimDiag=1`) and add:

- `PANVK_SHIM_TRACE` (default on, `0` disables) — log each newly requested Vulkan function.
- `PANVK_SHIM_PROF` (default on, `0` disables) — per-frame and per-call timing: 1-second `PROF` reports with FPS, frame-time histogram p50/p99, approximate 1% low, stutter count, acquire result counters, and per-function submit/present/acquire/wait timings.
- `vkCreateInstance`, `vkCreateDevice`, `vkCreateSwapchainKHR`, `vkEnumeratePhysicalDevices` and first-device-properties logs.
- stderr mirroring of shim logs; set `PANVK_SHIM_QUIET=1` to suppress it.

Logcat tags to inspect: `PanVKShim`, `PluginRenderSpec`, `MojoExec`, `GameRenderer`, plus the helper tags (`nsbypass.c`, `func_locator.c`, `fake_dlfcn.c`).

## Troubleshooting

| Symptom | Check |
| --- | --- |
| Plugin not listed in Copper | Install the APK normally, open it once, then re-open Copper's Video and renderer settings. Requires arm64 Android 12+. |
| Game falls back to GL4ES / OpenGL | Confirm **Renderer = Mali PanVK (Vulkan)** and **Vulkan Driver = System driver**. Check logcat for `PanVKShim` errors such as `dlopen(...libvulkan_panfrost.so) failed`. |
| World loading stalls / freezes on 4 GB devices | Confirm the game log contains `Picked up _JAVA_OPTIONS: -Xms256M -Xmx600M` (not Copper's `-Xmx` value), the startup line shows `bc7_compact_auto=1`, reduce render distance/resolution, close background apps, and keep Copper's memory slider low. |
| `does not support required features ... vertexPipelineStoresAndAtomics` | Confirm the startup line shows `atomics_override=1` and `pan_force_enable_shader_atomics` is not set to `false`. |
| Crash or Vulkan initialisation error | Make sure Minecraft is set to the **Vulkan** graphics backend and update to the latest release APK. Report issues with a diagnostic build logcat (`PANVK_SHIM_TRACE`/`PANVK_SHIM_PROF`). |
| `vk_icdGetInstanceProcAddr not found` | The extracted `libvulkan_panfrost.so` is missing or corrupted; reinstall the APK. |
| Device check says `Mali driver not found` | `/dev/mali0` is not exposed on the device; this plugin cannot run on it. |
| Low FPS | Reduce resolution scale/render distance, keep the heap modest, and close background apps. |

## Building from source

The repository builds in GitHub Actions (`.github/workflows/build.yml`) on `ubuntu-26.04`:

- PanVK host dependencies: `meson`, `ninja-build`, `pkg-config`, `glslang-tools`, `spirv-tools-dev`, `spirv-headers`, `python3-mako`, `python3-packaging`, `python3-yaml`, `llvm-21-dev`, `libclang-21-dev`, `clang-21`, `libclc-21-dev`, `libllvmspirvlib-21-dev`
- Android SDK: platform 34, build-tools 34.0.0, CMake 3.22.1, NDK `29.0.14206865` (r29)
- JDK 17, Gradle 8.7, Android Gradle Plugin 8.5.1, Kotlin 1.9.0

`./gradlew assembleRelease` runs the `buildPanVK` task automatically. It calls `scripts/build_panvk.sh`, which builds `third_party/mali-panvk` (host tools plus the NDK cross build), copies the stripped `libvulkan_panfrost.so` to `app/build/panvk/generated/arm64-v8a/`, and merges it with the CMake-built shim libraries. CI caches the PanVK host tools, Meson wraps and intermediate build directory keyed by the vendored source hash.

Local requirements: JDK 17, Android SDK 34 + build-tools 34.0.0 + CMake 3.22.1 + NDK `29.0.14206865`, and the host packages above. On Ubuntu 26.04:

```sh
sudo apt install meson ninja-build pkg-config glslang-tools spirv-tools-dev \
  spirv-headers python3-mako python3-packaging python3-yaml llvm-21-dev \
  libclang-21-dev clang-21 libclc-21-dev libllvmspirvlib-21-dev

export LLVM_CONFIG=llvm-config-21
./gradlew assembleRelease
```

Release signing uses an untracked `keystore.properties` at the repository root (template: `keystore.properties.example`). In CI the workflow writes it from four repository secrets:

| Secret | Content |
| --- | --- |
| `KEYSTORE_BASE64` | base64 of the PKCS12/JKS release keystore |
| `KEYSTORE_PASSWORD` | keystore password |
| `KEY_ALIAS` | key alias |
| `KEY_PASSWORD` | key password |

Workflow triggers: pushes to `main`, pull requests, tags `v*` (creates a GitHub release with the APK), and manual `workflow_dispatch` with optional `shim_diag`.

Every CI build runs `scripts/verify_apk.sh`, which checks:

- APK signature (`apksigner verify`)
- Manifest metadata, package/version (`1.1.0`), minSdk 31, targetSdk 34, `arm64-v8a` only, `extractNativeLibs=true`
- All four libraries compressed in the APK (legacy packaging) and bundled license assets present
- Shim exports, SONAME, only public `DT_NEEDED` libraries, shader atomics override, low-RAM BC7 default, unload protection, clean vs diagnostic build contents
- Linkerhook exports and `DF_1_GLOBAL`
- `libGLMojo.so` SONAME; all libraries ELF64 AArch64 with 16 KB (`0x4000`) LOAD alignment
- PanVK exports (`HMI`, `vk_icd*`), runtime options (`PANVK_BC7_COMPACT`, `pan_force_enable_shader_atomics`) and SONAME

## Repository layout

```text
.github/workflows/build.yml     CI: build APK (host deps + NDK 29), verify, upload, release on tags
app/build.gradle.kts            Android config, plugin metadata, buildPanVK task
app/src/main/AndroidManifest.xml
app/src/main/java/io/github/theolore/malipanvk/MainActivity.kt
app/src/main/java/io/github/theolore/malipanvk/MaliPanVKApp.kt
app/src/main/res/               Minimal Material 3 screen, strings, theme, app icon
app/src/main/cpp/               CMakeLists.txt, panvk_shim.c, panvk_linkerhook.c, namespace/ELF helpers, GL stub
app/src/main/assets/licenses/   License texts bundled into the APK
third_party/mali-panvk/         Vendored JimVulkan/mali-panvk source (v1.7.0 / r11, commit f434375)
licenses/                       License texts, notices and PanVK meta.json
scripts/build_panvk.sh          Builds libvulkan_panfrost.so from the vendored source
scripts/verify_apk.sh           Post-build APK verification
```

## Credits and licenses

- **PanVK / mali-panvk** — [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk), MIT License; Mesa contributors. Vendored under `third_party/mali-panvk` with its `LICENSE`, `LICENSES/`, `THIRD_PARTY_NOTICES.md` and `android/NOTICE.txt`. Bundled notices: `licenses/PanVK-NOTICE.txt`, `licenses/PanVK-THIRD_PARTY_NOTICES.md`.
- **panvk_shim.c** — original design by d4urw ([Basalt Driver](https://github.com/PlazasCristofher/Basalt-Driver), Apache-2.0); v5 modifications by xzvince2; v6 changes for this plugin under Apache-2.0. See `licenses/shim-NOTICE.txt` and `licenses/panvk-shim-Apache-2.0.txt`.
- **Isolated linker namespace helpers and linkerhook** — adapted from [MojoLauncher/mojoexec](https://github.com/MojoLauncher/mojoexec) by Maksim Belov, MIT License (`licenses/Copper-mojoexec-MIT.txt`).
- **Plugin scaffold** — [CopperLauncher/RendererPlugin](https://github.com/CopperLauncher/RendererPlugin) V1 template.

This is an independent community plugin, not an official CopperLauncher release. Use at your own risk; Minecraft and CopperLauncher are trademarks of their respective owners.
