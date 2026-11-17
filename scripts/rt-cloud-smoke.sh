#!/usr/bin/env bash
# RT verification smoke for a cloud GPU (Colab/Kaggle T4, Modal, self-hosted).
#
# Usage:
#   scripts/rt-cloud-smoke.sh [build-dir] [--require-rt]
#
# Exits non-zero when --require-rt is set and the device reports no
# VK_KHR_acceleration_structure / VK_KHR_ray_query, or when the GPU test skips.
set -euo pipefail

BUILD_DIR="${1:-build/linux-x64}"
REQUIRE_RT=0
if [[ "${2:-}" == "--require-rt" || "${1:-}" == "--require-rt" ]]; then
    REQUIRE_RT=1
    if [[ "${1:-}" == "--require-rt" ]]; then BUILD_DIR="build/linux-x64"; fi
fi

TESTS="$BUILD_DIR/bin/whale_tests"
if [[ ! -x "$TESTS" ]]; then
    echo "missing $TESTS; build with: cmake --build $BUILD_DIR --target whale_tests" >&2
    exit 2
fi

echo "== Vulkan devices =="
if command -v vulkaninfo >/dev/null 2>&1; then
    vulkaninfo --summary 2>/dev/null | sed -n '1,40p' || true
fi

echo "== ray tracing tests =="
OUT="$(mktemp)"
"$TESTS" --filter raytracing 2>&1 | tee "$OUT"
STATUS=${PIPESTATUS[0]}
SKIPPED=$(grep -c "SKIP raytracing_gpu" "$OUT" || true)
HITS=$(grep -c "raytracing_gpu_ray_query_triangle" "$OUT" || true)

echo "== summary =="
echo "status=$STATUS skipped_gpu_tests=$SKIPPED ran_gpu_test=$HITS build=$BUILD_DIR"

if [[ "$STATUS" -ne 0 ]]; then
    echo "FAIL: raytracing tests failed" >&2
    exit "$STATUS"
fi
if [[ "$REQUIRE_RT" -eq 1 && ( "$SKIPPED" -ne 0 || "$HITS" -eq 0 ) ]]; then
    echo "FAIL: --require-rt was set but the GPU ray-query test did not run." >&2
    echo "      The device lacks VK_KHR_acceleration_structure / VK_KHR_ray_query," >&2
    echo "      or the Vulkan driver/loader is incomplete." >&2
    exit 3
fi

echo "PASS: CPU BVH tests ran; GPU ray-query path $([[ "$HITS" -gt 0 ]] && echo verified || echo skipped)."
