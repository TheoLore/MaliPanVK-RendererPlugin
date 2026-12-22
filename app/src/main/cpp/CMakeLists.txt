cmake_minimum_required(VERSION 3.22.1)
project(malipanvk_renderer C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

if(NOT ANDROID)
    message(FATAL_ERROR "MaliPanVK-RendererPlugin native code must be built with the Android NDK toolchain")
endif()

# 1 = diagnostic shim (TRACE / PROF timers / stderr logging, PANVK_SHIM_DIAG=1)
# 0 = clean release shim (logcat errors + one load line only; the
#     vkDestroyInstance reset wrapper and linkerhook unload protection stay
#     active).
set(PANVK_SHIM_DIAG "0" CACHE STRING "Shim diagnostics: 1 (diagnostic) or 0 (clean)")
if(NOT PANVK_SHIM_DIAG MATCHES "^[01]$")
    message(FATAL_ERROR "PANVK_SHIM_DIAG must be 0 or 1 (got '${PANVK_SHIM_DIAG}')")
endif()

# libvulkan.so - Vulkan loader shim.
# Loaded by Copper's PluginRenderSpec via System.load() because the plugin
# metadata contains DLOPEN=libvulkan.so. Exports vkGetInstanceProcAddr and
# vkGetDeviceProcAddr (plus the vk_icd* entry points) and loads the bundled
# PanVK ICD (libvulkan_panfrost.so) in a private isolated linker namespace.
add_library(vulkan SHARED
    panvk_shim.c
    nsbypass.c
    func_locator.c
    arm64_func_locator.c
    fake_dlfcn.c
)
set_target_properties(vulkan PROPERTIES OUTPUT_NAME "vulkan")
target_compile_options(vulkan PRIVATE -Wall -Wextra -fvisibility=hidden)
target_compile_definitions(vulkan PRIVATE PANVK_SHIM_DIAG=${PANVK_SHIM_DIAG})
if(ANDROID_ABI STREQUAL "arm64-v8a")
    target_compile_definitions(vulkan PRIVATE USE_ARM64_LOCATOR=1)
endif()
# 16 KB page-size compatible ELF (required on newer Android releases).
target_link_options(vulkan PRIVATE "-Wl,-z,max-page-size=16384")
# Only public NDK/bionic libraries: System.load() runs in the app classloader
# namespace, where non-public platform libraries (libc++.so, libui.so, ...)
# are not resolvable. The ICD's own dependencies are resolved inside the
# isolated namespace created by nsbypass.c.
target_link_libraries(vulkan PRIVATE log dl android)

# libpanvk_linkerhook.so - DF_1_GLOBAL hook loaded into panvk-primary so the
# SONAME-patched system libvulkan.so ("libpanvlk.so") receives PanVK instead of
# the vendor Vulkan HAL.
add_library(panvk_linkerhook SHARED panvk_linkerhook.c)
set_target_properties(panvk_linkerhook PROPERTIES OUTPUT_NAME "panvk_linkerhook")
target_compile_options(panvk_linkerhook PRIVATE -Wall -Wextra -fvisibility=hidden)
target_link_options(panvk_linkerhook PRIVATE "-Wl,-z,global" "-Wl,-z,max-page-size=16384")

# libGLMojo.so - placeholder "desktop GL" library file.
# Copper's V1 PluginRenderSpec.compatibleDevice() requires the GL entry of the
# 'renderer' metadata to exist, and openGlLibrary() returns its absolute path.
# The renderer id contains "panfrost", so usesGles() is false and MojoExec
# prepares libEGL.so in desktop-GL mode; LWJGL never loads GL functions from
# this file because the game uses its native Vulkan renderer.
add_library(glmojo SHARED glmojo_stub.c)
set_target_properties(glmojo PROPERTIES OUTPUT_NAME "GLMojo")
target_compile_options(glmojo PRIVATE -Wall -Wextra -fvisibility=hidden)
target_link_options(glmojo PRIVATE "-Wl,-z,max-page-size=16384")
