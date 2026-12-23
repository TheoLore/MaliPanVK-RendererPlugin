#!/usr/bin/env bash
# Build libvulkan_panfrost.so from the vendored mali-panvk sources.
#
# Usage: scripts/build_panvk.sh <android-ndk-dir> [output-so]
#
# Requires the host tools listed in third_party/mali-panvk/README.md
# (meson, ninja, pkg-config, glslangValidator, python3-mako/packaging/yaml,
# LLVM 21 + clang + libclc + libllvmspirvlib + spirv-tools).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="$ROOT/third_party/mali-panvk"
NDK="${1:-${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}}"
OUT="${2:-$ROOT/app/build/panvk/generated/arm64-v8a/libvulkan_panfrost.so}"

if [ -z "$NDK" ] || [ ! -d "$NDK" ]; then
    echo "error: pass the Android NDK path or set ANDROID_NDK_HOME" >&2
    exit 1
fi

export BUILD_DIR="${PANVK_BUILD_DIR:-$ROOT/app/build/panvk/android}"
mkdir -p "$BUILD_DIR"

sh "$SRC/build.sh" "$NDK"

mkdir -p "$(dirname "$OUT")"
cp "$BUILD_DIR/libvulkan_panfrost.so" "$OUT.tmp"
mv "$OUT.tmp" "$OUT"
echo "Built $OUT"
