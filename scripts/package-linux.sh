#!/usr/bin/env bash
# Build the Linux release artifact (portable tar.gz + SHA256SUMS) and verify it.
#
# Usage: scripts/package-linux.sh [bin-dir] [out-dir]
# Environment:
#   WHALE_VERSION        product version (default 0.1.0)
#   WHALE_ARCH           x86_64 | arm64 | aarch64 (default: uname -m)
#   WHALE_EXECUTABLES    comma-separated binaries (default whale_game,whale_editor)
#   WHALE_STRIP          1 to strip staged binaries (default 1)
#   WHALE_ALLOW_DEV_PATHS 1 to skip the checkout-path leak check (default 0)
#   PYTHON             python interpreter (default python3)
#
# Configure a Release build first; see docs/guides/linux-macos-packaging.md.
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
version=${WHALE_VERSION:-0.1.0}
arch=${WHALE_ARCH:-$(uname -m)}
bin_dir=${1:-"$root/build/linux-x64/bin"}
out_dir=${2:-"$root/dist"}
executables=${WHALE_EXECUTABLES:-whale_game,whale_editor}
python_cmd=${PYTHON:-python3}

extra=()
if [ "${WHALE_STRIP:-1}" = "1" ]; then
    extra+=(--strip)
fi
if [ "${WHALE_ALLOW_DEV_PATHS:-0}" != "1" ]; then
    # Absolute checkout paths in a Release binary mean the developer-only
    # data-directory fallbacks were compiled in; refuse to publish it.
    extra+=(--forbid-substring "$root")
fi

"$python_cmd" "$root/scripts/package.py" package \
    --platform linux \
    --bin-dir "$bin_dir" \
    --out-dir "$out_dir" \
    --version "$version" \
    --arch "$arch" \
    --executables "$executables" \
    --verify \
    "${extra[@]}"
