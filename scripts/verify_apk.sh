#!/usr/bin/env bash
# Verify a built MaliPanVK-RendererPlugin APK.
#
# Usage: EXPECT_DIAG=0 scripts/verify_apk.sh path/to/app.apk
#   EXPECT_DIAG=1 asserts that the diagnostic shim (TRACE/PROF strings) is present.
#
# Requires Android build-tools 34.0.0 (apksigner, aapt2) and NDK r29
# (llvm-nm, llvm-readelf). ANDROID_HOME / ANDROID_SDK_ROOT and
# ANDROID_NDK_HOME are honoured.
set -euo pipefail

APK="${1:?usage: verify_apk.sh <path-to-apk>}"
EXPECT_DIAG="${EXPECT_DIAG:-0}"
[ -f "$APK" ] || { echo "ERROR: APK not found: $APK" >&2; exit 1; }

ANDROID_HOME="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}"
BUILD_TOOLS="${BUILD_TOOLS:-$ANDROID_HOME/build-tools/34.0.0}"
ANDROID_NDK_HOME="${ANDROID_NDK_HOME:-${ANDROID_NDK:-$ANDROID_HOME/ndk/29.0.14206865}}"
TC="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin"

APKSIGNER="$BUILD_TOOLS/apksigner"
AAPT2="$BUILD_TOOLS/aapt2"
NM="$TC/llvm-nm"
READELF="$TC/llvm-readelf"

for tool in "$APKSIGNER" "$AAPT2" "$NM" "$READELF"; do
    [ -x "$tool" ] || { echo "ERROR: required tool missing: $tool" >&2; exit 1; }
done

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

echo "==> APK: $APK"
ls -lh "$APK"

# ---------------------------------------------------------------------------
# 1. Signature
# ---------------------------------------------------------------------------
echo "==> Checking APK signature"
"$APKSIGNER" verify --verbose --print-certs "$APK" | tee "$TMP/apksigner.txt"
grep -q "Verifies" "$TMP/apksigner.txt" || { echo "ERROR: APK not verified" >&2; exit 1; }

# ---------------------------------------------------------------------------
# 2. Manifest metadata, package and SDK levels
# ---------------------------------------------------------------------------
echo "==> Dumping manifest"
"$AAPT2" dump xmltree --file AndroidManifest.xml "$APK" > "$TMP/manifest.xmltree"
"$AAPT2" dump badging "$APK" > "$TMP/badging.txt"
grep -E "^(package:|sdkVersion:|targetSdkVersion:|native-code:|application-label:)" "$TMP/badging.txt" || true

python3 - "$TMP/manifest.xmltree" "$TMP/badging.txt" "$TMP/apksigner.txt" <<'PY'
import re, sys

manifest_path, badging_path, signer_path = sys.argv[1:4]
text = open(manifest_path, encoding="utf-8", errors="replace").read()
badging = open(badging_path, encoding="utf-8", errors="replace").read()
signer = open(signer_path, encoding="utf-8", errors="replace").read()

def decode(rhs: str) -> str:
    rhs = rhs.strip()
    if rhs.startswith('"'):
        out, i = [], 1
        while i < len(rhs):
            c = rhs[i]
            if c == "\\" and i + 1 < len(rhs):
                out.append(rhs[i + 1]); i += 2; continue
            if c == '"':
                break
            out.append(c); i += 1
        return "".join(out)
    if rhs.startswith("(type 0x12)"):
        return "true" if rhs.endswith("0xffffffff") else "false"
    return rhs

tags = []
cur_tag, cur_attrs = None, {}
for line in text.splitlines():
    m = re.match(r"^\s*E:\s+(\S+)", line)
    if m:
        if cur_tag is not None:
            tags.append((cur_tag, cur_attrs))
        cur_tag, cur_attrs = m.group(1), {}
        continue
    m = re.match(r"^\s*A:\s+([^\s(]+)(?:\([^)]*\))?=(.*)$", line)
    if m and cur_tag is not None:
        key = m.group(1).split(":")[-1]
        cur_attrs[key] = decode(m.group(2))
if cur_tag is not None:
    tags.append((cur_tag, cur_attrs))

errors = []
app_attrs = next((a for t, a in tags if t == "application"), {})
if app_attrs.get("extractNativeLibs") not in ("true", "0xffffffff"):
    errors.append(f"extractNativeLibs is not true: {app_attrs.get('extractNativeLibs')!r}")

metas = {}
for t, a in tags:
    if t == "meta-data" and "name" in a:
        metas[a["name"]] = a.get("value", "")
expected_meta = {
    "fclPlugin": "true",
    "des": "Mali PanVK (Vulkan)",
    "renderer": "panvk-panfrost:libGLMojo.so:libEGL.so",
    "boatEnv": "DLOPEN=libvulkan.so",
    "pojavEnv": "DLOPEN=libvulkan.so",
    "minMCVer": "26.2",
    "maxMCVer": "",
}
for k, v in expected_meta.items():
    if metas.get(k) != v:
        errors.append(f"meta-data {k}: expected {v!r}, got {metas.get(k)!r}")
if "POJAV_RENDERER" in metas.get("pojavEnv", ""):
    errors.append("pojavEnv must not contain POJAV_RENDERER")

def badging_has(pattern, label):
    if not re.search(pattern, badging, re.M):
        errors.append(f"badging: missing {label} (pattern {pattern!r})")

badging_has(r"^package: name='io\.github\.theolore\.malipanvk' versionCode='4' versionName='1\.1\.0'", "package/version")
badging_has(r"^sdkVersion:'31'$", "minSdk 31")
badging_has(r"^targetSdkVersion:'34'$", "targetSdk 34")
m = re.search(r"^native-code:\s*(.*)$", badging, re.M)
if not m or [x.strip().strip("'") for x in m.group(1).split(",")] != ["arm64-v8a"]:
    errors.append(f"native-code must be only arm64-v8a, got {m.group(1) if m else None!r}")
badging_has(r"^application-label:'Mali PanVK Renderer'", "application label")

if errors:
    print("\n".join("FAIL: " + e for e in errors), file=sys.stderr)
    sys.exit(1)
print("Manifest metadata, package and SDK levels: OK")
PY

# ---------------------------------------------------------------------------
# 3. APK contents (native libs compressed for legacy extraction, assets, licenses)
# ---------------------------------------------------------------------------
echo "==> Checking APK contents"
python3 - "$APK" <<'PY'
import sys, zipfile

apk = sys.argv[1]
required_libs = [
    "lib/arm64-v8a/libvulkan.so",
    "lib/arm64-v8a/libpanvk_linkerhook.so",
    "lib/arm64-v8a/libGLMojo.so",
    "lib/arm64-v8a/libvulkan_panfrost.so",
]
required_assets = [
    "assets/licenses/PanVK-LICENSE.txt",
    "assets/licenses/PanVK-NOTICE.txt",
    "assets/licenses/PanVK-THIRD_PARTY_NOTICES.md",
    "assets/licenses/panvk-shim-Apache-2.0.txt",
    "assets/licenses/shim-NOTICE.txt",
    "assets/licenses/Copper-mojoexec-MIT.txt",
]
errors = []
with zipfile.ZipFile(apk) as z:
    infos = {i.filename: i for i in z.infolist()}
    for name in required_libs + required_assets + ["AndroidManifest.xml", "resources.arsc"]:
        if name not in infos:
            errors.append(f"missing entry: {name}")
        elif infos[name].file_size == 0:
            errors.append(f"empty entry: {name}")
    libs = sorted(n for n in infos if n.startswith("lib/") and n.endswith(".so"))
    if libs != sorted(required_libs):
        errors.append(f"unexpected native libs: {libs}")
    for name in required_libs:
        if name in infos and infos[name].compress_type != zipfile.ZIP_DEFLATED:
            errors.append(f"{name} is not deflate-compressed (compress_type={infos[name].compress_type})")
    dex = [n for n in infos if n.endswith(".dex")]
    if not dex:
        errors.append("no classes.dex in APK")
if errors:
    print("\n".join("FAIL: " + e for e in errors), file=sys.stderr)
    sys.exit(1)
print("APK entries, compression and bundled licenses: OK")
PY

LIBDIR="$TMP/lib/arm64-v8a"
unzip -q "$APK" 'lib/arm64-v8a/*.so' -d "$TMP"

# ---------------------------------------------------------------------------
# 4. ELF checks: ELF class/machine, SONAME, NEEDED, exports, 16 KB pages,
#    shim build kind and PanVK binary integrity
# ---------------------------------------------------------------------------
echo "==> Checking ELF metadata"
"$NM" -D --defined-only "$LIBDIR/libvulkan.so" > "$TMP/shim.nm"
"$READELF" -d "$LIBDIR/libvulkan.so" > "$TMP/shim.dyn"
"$READELF" -h "$LIBDIR/libvulkan.so" > "$TMP/shim.ehdr"
"$READELF" -l --wide "$LIBDIR/libvulkan.so" > "$TMP/shim.phdr"
"$NM" -D --defined-only "$LIBDIR/libpanvk_linkerhook.so" > "$TMP/hook.nm"
"$READELF" -d "$LIBDIR/libpanvk_linkerhook.so" > "$TMP/hook.dyn"
"$READELF" -h "$LIBDIR/libpanvk_linkerhook.so" > "$TMP/hook.ehdr"
"$READELF" -l --wide "$LIBDIR/libpanvk_linkerhook.so" > "$TMP/hook.phdr"
"$READELF" -d "$LIBDIR/libGLMojo.so" > "$TMP/glmojo.dyn"
"$READELF" -h "$LIBDIR/libGLMojo.so" > "$TMP/glmojo.ehdr"
"$READELF" -l --wide "$LIBDIR/libGLMojo.so" > "$TMP/glmojo.phdr"
"$NM" -D --defined-only "$LIBDIR/libvulkan_panfrost.so" > "$TMP/panvk.nm"
"$READELF" -d "$LIBDIR/libvulkan_panfrost.so" > "$TMP/panvk.dyn"
"$READELF" -h "$LIBDIR/libvulkan_panfrost.so" > "$TMP/panvk.ehdr"
"$READELF" -l --wide "$LIBDIR/libvulkan_panfrost.so" > "$TMP/panvk.phdr"

python3 - "$TMP" "$LIBDIR" "$EXPECT_DIAG" <<'PY'
import hashlib, os, re, sys

tmp, libdir, expect_diag = sys.argv[1:4]
errors = []

def read(name):
    return open(os.path.join(tmp, name), encoding="utf-8", errors="replace").read()

def check_elf(prefix, label):
    hdr = read(prefix + ".ehdr")
    if not re.search(r"Class:\s+ELF64", hdr):
        errors.append(f"{label}: not ELF64")
    if not re.search(r"Machine:\s+AArch64", hdr):
        errors.append(f"{label}: not AArch64")
    loads = [l for l in read(prefix + ".phdr").splitlines() if l.strip().startswith("LOAD")]
    if not loads:
        errors.append(f"{label}: no LOAD segments")
    for l in loads:
        cols = l.split()
        try:
            align = int(cols[-1], 16)
        except ValueError:
            align = -1
        if align != 0x4000:
            errors.append(f"{label}: LOAD alignment {cols[-1]}, expected 0x4000 ({l.strip()})")

for prefix, label in [("shim", "libvulkan.so"), ("hook", "libpanvk_linkerhook.so"), ("glmojo", "libGLMojo.so"), ("panvk", "libvulkan_panfrost.so")]:
    check_elf(prefix, label)

# --- shim exports ---
nm = read("shim.nm")
exported = {line.split()[-1] for line in nm.splitlines() if line.strip()}
required_exports = {
    "vkGetInstanceProcAddr",
    "vkGetDeviceProcAddr",
    "vk_icdGetInstanceProcAddr",
    "vk_icdGetPhysicalDeviceProcAddr",
    "vk_icdNegotiateLoaderICDInterfaceVersion",
}
for sym in sorted(required_exports):
    if sym not in exported:
        errors.append(f"libvulkan.so: missing exported symbol {sym}")

# --- shim SONAME / NEEDED ---
shim_dyn = read("shim.dyn")
if not re.search(r"SONAME.*\[libvulkan\.so\]", shim_dyn):
    errors.append("libvulkan.so: SONAME is not libvulkan.so")
needed = set(re.findall(r"Shared library: \[([^\]]+)\]", shim_dyn))
allowed_needed = {"liblog.so", "libandroid.so", "libdl.so", "libc.so", "libm.so"}
extra = needed - allowed_needed
if extra:
    errors.append(f"libvulkan.so: non-public DT_NEEDED libraries: {sorted(extra)}")

# --- shim build kind ---
shim_bin = open(os.path.join(libdir, "libvulkan.so"), "rb").read()
if b"pan_force_enable_shader_atomics" not in shim_bin:
    errors.append("libvulkan.so: shader atomics override option string missing")
if b"panvk_linkerhook_unloads" not in shim_bin:
    errors.append("libvulkan.so: linkerhook unload counter lookup missing")
if b"android_unload_sphal_library" not in shim_bin:
    errors.append("libvulkan.so: linkerhook unload protection lookup missing")
if b"PANVK_BC7_COMPACT" not in shim_bin:
    errors.append("libvulkan.so: low-RAM BC7 compact default missing")
has_trace = b"PANVK_SHIM_TRACE" in shim_bin
has_prof = b"PANVK_SHIM_PROF" in shim_bin
if expect_diag == "1":
    if not (has_trace and has_prof):
        errors.append("diagnostic build expected but PANVK_SHIM_TRACE/PROF strings are absent")
else:
    if has_trace or has_prof:
        errors.append("clean build contains PANVK_SHIM_TRACE/PROF (diagnostic wrappers leaked into release)")

# --- linkerhook ---
hook_dyn = read("hook.dyn")
if not re.search(r"SONAME.*\[libpanvk_linkerhook\.so\]", hook_dyn):
    errors.append("libpanvk_linkerhook.so: SONAME is not libpanvk_linkerhook.so")
if not re.search(r"GLOBAL", hook_dyn):
    errors.append("libpanvk_linkerhook.so: missing DF_1_GLOBAL flag (-Wl,-z,global)")
hook_exported = {line.split()[-1] for line in read("hook.nm").splitlines() if line.strip()}
for sym in ("panvk_linkerhook_pass_handles", "panvk_linkerhook_hits", "panvk_linkerhook_unloads", "android_dlopen_ext", "android_load_sphal_library", "android_unload_sphal_library", "atrace_get_enabled_tags"):
    if sym not in hook_exported:
        errors.append(f"libpanvk_linkerhook.so: missing exported symbol {sym}")

# --- GLMojo placeholder ---
if not re.search(r"SONAME.*\[libGLMojo\.so\]", read("glmojo.dyn")):
    errors.append("libGLMojo.so: SONAME is not libGLMojo.so")

# --- PanVK ICD ---
if not re.search(r"SONAME.*\[libvulkan_panfrost\.so\]", read("panvk.dyn")):
    errors.append("libvulkan_panfrost.so: SONAME is not libvulkan_panfrost.so")
panvk_path = os.path.join(libdir, "libvulkan_panfrost.so")
panvk_exported = {line.split()[-1] for line in read("panvk.nm").splitlines() if line.strip()}
for sym in ("HMI", "vk_icdGetInstanceProcAddr", "vk_icdGetPhysicalDeviceProcAddr", "vk_icdNegotiateLoaderICDInterfaceVersion"):
    if sym not in panvk_exported:
        errors.append(f"libvulkan_panfrost.so: missing exported symbol {sym}")
panvk_bin = open(panvk_path, "rb").read()
for opt in (b"PANVK_BC7_COMPACT", b"pan_force_enable_shader_atomics"):
    if opt not in panvk_bin:
        errors.append(f"libvulkan_panfrost.so: runtime option {opt.decode()} missing")
digest = hashlib.sha256(panvk_bin).hexdigest()

if errors:
    print("\n".join("FAIL: " + e for e in errors), file=sys.stderr)
    sys.exit(1)

print(f"Shim exports: {sorted(required_exports)}")
print(f"Shim DT_NEEDED: {sorted(needed)}")
print(f"Shim build: {'diagnostic (PANVK_SHIM_DIAG=1)' if expect_diag == '1' else 'clean (PANVK_SHIM_DIAG=0)'}")
print("All four libraries: ELF64 AArch64, 16 KB (0x4000) LOAD alignment, SONAMEs OK")
print("PanVK ICD exports, runtime options and low-RAM defaults: OK")
print(f"PanVK ICD SHA-256: {digest}")
PY

echo "==> All APK checks passed"
