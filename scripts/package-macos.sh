#!/usr/bin/env bash
# Build whale.app, embed optional frameworks (MoltenVK/vulkan-loader), sign it,
# archive it, and verify the archive.
#
# Usage: scripts/package-macos.sh [bin-dir] [out-dir]
# Environment:
#   WHALE_VERSION            product version (default 0.1.0)
#   WHALE_ARCH               universal | arm64 | x86_64 (default universal)
#   WHALE_EXECUTABLES        comma-separated binaries (default whale_game,whale_editor)
#   WHALE_CODESIGN_IDENTITY  "Developer ID Application: ..." or "-" for ad-hoc
#                          (default "-"; ad-hoc output is not notarizable)
#   WHALE_ENTITLEMENTS       entitlements plist (default cmake/macos/whale.entitlements)
#   WHALE_FRAMEWORKS         space-separated dylibs to embed in Contents/Frameworks
#   WHALE_VULKAN_ICD         Vulkan ICD json to rewrite and embed (requires its
#                          library in WHALE_FRAMEWORKS)
#   WHALE_STRIP              1 to strip staged binaries (default 1)
#   WHALE_ALLOW_DEV_PATHS    1 to skip the checkout-path leak check (default 0)
#   PYTHON                 python interpreter (default python3)
#
# Notarization is a separate, networked step: scripts/notarize-macos.sh.
set -euo pipefail

if [ "$(uname -s)" != "Darwin" ]; then
    echo "package-macos.sh must run on macOS (codesign/install_name_tool)" >&2
    exit 1
fi

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
version=${WHALE_VERSION:-0.1.0}
arch=${WHALE_ARCH:-universal}
bin_dir=${1:-"$root/build/macos-universal/bin"}
out_dir=${2:-"$root/dist"}
executables=${WHALE_EXECUTABLES:-whale_game,whale_editor}
identity=${WHALE_CODESIGN_IDENTITY:--}
entitlements=${WHALE_ENTITLEMENTS:-"$root/cmake/macos/whale.entitlements"}
python_cmd=${PYTHON:-python3}

stage_args=(
    --platform macos
    --bin-dir "$bin_dir"
    --out-dir "$out_dir"
    --version "$version"
    --arch "$arch"
    --executables "$executables"
)
for framework in ${WHALE_FRAMEWORKS:-}; do
    stage_args+=(--framework "$framework")
done
if [ -n "${WHALE_VULKAN_ICD:-}" ]; then
    stage_args+=(--vulkan-icd "$WHALE_VULKAN_ICD")
fi

# `stage` prints the bundle path on the last line; keep it separate from logs.
stage_output=$("$python_cmd" "$root/scripts/package.py" stage "${stage_args[@]}")
bundle=$(printf '%s\n' "$stage_output" | tail -n 1)
contents="$bundle/Contents"
frameworks="$contents/Frameworks"

add_rpath() {
    local binary=$1
    if ! otool -l "$binary" | grep -q "@executable_path/../Frameworks"; then
        install_name_tool -add_rpath "@executable_path/../Frameworks" "$binary"
    fi
}

if compgen -G "$frameworks/*.dylib" >/dev/null; then
    for binary in "$contents"/MacOS/*; do
        [ -f "$binary" ] || continue
        while IFS= read -r dependency; do
            base=$(basename "$dependency")
            if [ -f "$frameworks/$base" ]; then
                install_name_tool -change "$dependency" "@rpath/$base" "$binary"
            fi
        done < <(otool -L "$binary" | tail -n +2 | awk '{print $1}')
        add_rpath "$binary"
    done
    for library in "$frameworks"/*.dylib; do
        install_name_tool -id "@rpath/$(basename "$library")" "$library"
    done
fi

# Strip staged copies only, after load commands are final. Signing follows, so
# the signature covers the stripped binary.
if [ "${WHALE_STRIP:-1}" = "1" ]; then
    for binary in "$contents"/MacOS/*; do
        [ -f "$binary" ] || continue
        strip -x "$binary"
    done
fi

sign_target() {
    local target=$1
    if [ "$identity" = "-" ]; then
        # Ad-hoc signatures have no timestamp; they only satisfy local execution
        # and are rejected by notarization.
        codesign --force --sign - "$target" >/dev/null
    else
        local sign_args=(--force --options runtime --timestamp --sign "$identity")
        if [ -n "$entitlements" ] && [ -f "$entitlements" ]; then
            sign_args+=(--entitlements "$entitlements")
        fi
        codesign "${sign_args[@]}" "$target"
    fi
}

# Sign nested code first: a bundle seal covers the binaries inside it.
if compgen -G "$frameworks/*.dylib" >/dev/null; then
    for library in "$frameworks"/*.dylib; do
        sign_target "$library"
    done
fi
for binary in "$contents"/MacOS/*; do
    [ -f "$binary" ] || continue
    sign_target "$binary"
done
sign_target "$bundle"

if [ "$identity" = "-" ]; then
    codesign --verify --strict --verbose=2 "$bundle"
else
    codesign --verify --deep --strict --verbose=2 "$bundle"
fi

archive_args=(
    --platform macos
    --stage "$bundle"
    --out-dir "$out_dir"
    --version "$version"
    --arch "$arch"
    --executables "$executables"
    --verify
)
if [ "${WHALE_ALLOW_DEV_PATHS:-0}" != "1" ]; then
    archive_args+=(--forbid-substring "$root")
fi

"$python_cmd" "$root/scripts/package.py" archive "${archive_args[@]}"

echo "bundle: $bundle"
if [ "$identity" = "-" ]; then
    echo "note: ad-hoc signed. Re-run with WHALE_CODESIGN_IDENTITY to enable notarization." >&2
fi
