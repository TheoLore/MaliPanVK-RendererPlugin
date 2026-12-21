/*
 * glmojo_stub.c - placeholder library packaged as libGLMojo.so.
 *
 * MaliPanVK-RendererPlugin is a Vulkan-only renderer plugin (no Zink, no
 * OpenGL/GLES renderer). Copper's V1 renderer plugin format, however, expects
 * a 'libGl:libEgl' pair in its metadata and checks that the GL library file
 * exists in the plugin's native library directory. This stub satisfies that
 * check with a valid arm64 shared object; it exports no GL entry points and is
 * never used by the Minecraft Vulkan renderer.
 *
 * SPDX-License-Identifier: MIT
 */

__attribute__((visibility("default")))
const char malipanvk_glmojo_stub[] =
    "MaliPanVK-RendererPlugin: Vulkan-only plugin; libGLMojo.so is a placeholder";
