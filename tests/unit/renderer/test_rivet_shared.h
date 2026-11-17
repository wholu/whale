#pragma once

// The rivet tests' shared helpers, moved out of test_rivet.cpp by the module-layout split
// lane. Every unit includes this header, so a helper is defined once and no unit carries a
// copy it does not call.
//
// The definitions are byte-identical to the ones they came from, modulo the `inline` the
// header adds (proved by build/verify_rivet_split.py); nothing else changed.

#include "whale/math/Math.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/RenderScale.h"
#include "whale/renderer/TaaCpu.h"
#include "rivet/Rivet.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <utility>
#include <vector>

using namespace whale;


[[nodiscard]] inline Mat4 test_projection() {
    return Mat4::perspective_rh_zo(radians(60.0f), 16.0f / 9.0f, 0.1f, 200.0f);
}

[[nodiscard]] inline Vec2 project_direct(const Mat4& view_projection, const Vec3& world) {
    const Vec4 clip = view_projection * Vec4(world, 1.0f);
    return {clip.x / clip.w * 0.5f + 0.5f, 0.5f - clip.y / clip.w * 0.5f};
}

[[nodiscard]] inline f32 device_depth(const Mat4& view_projection, const Vec3& world) {
    const Vec4 clip = view_projection * Vec4(world, 1.0f);
    return clip.z / clip.w;
}

[[nodiscard]] inline ClampBox box_of(f32 value, f32 radius) {
    ClampBox box;
    box.minimum = Vec3(value - radius);
    box.maximum = Vec3(value + radius);
    return box;
}

// IEEE-754 binary16 encode/decode for the small GPU parity target. The test values are exact
// quarters, so the only loss is the target format's own precision.
[[nodiscard]] inline u16 to_half(f32 value) {
    const u32 bits = std::bit_cast<u32>(value);
    const u16 sign = static_cast<u16>((bits >> 16) & 0x8000u);
    const u32 magnitude = bits & 0x7fffffffu;
    if (magnitude >= 0x47800000u) {
        return static_cast<u16>(sign | 0x7c00u);
    }
    if (magnitude < 0x38800000u) {
        return sign;
    }
    const u32 exponent = ((magnitude >> 23) & 0xffu) - 112u;
    const u32 mantissa = magnitude & 0x7fffffu;
    u32 half = sign | (exponent << 10) | (mantissa >> 13);
    if ((mantissa & 0x1fffu) > 0x1000u) {
        ++half;
    }
    return static_cast<u16>(half);
}

[[nodiscard]] inline f32 from_half(u16 half) {
    const u32 sign = static_cast<u32>(half & 0x8000u) << 16;
    const u32 exponent = (half >> 10) & 0x1fu;
    u32 mantissa = half & 0x3ffu;
    u32 bits = 0;
    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else {
            u32 normal_exponent = 127u - 15u + 1u;
            while ((mantissa & 0x400u) == 0) {
                mantissa <<= 1;
                --normal_exponent;
            }
            mantissa &= 0x3ffu;
            bits = sign | (normal_exponent << 23) | (mantissa << 13);
        }
    } else if (exponent == 31) {
        bits = sign | 0x7f800000u | (mantissa << 13);
    } else {
        bits = sign | ((exponent + 112u) << 23) | (mantissa << 13);
    }
    return std::bit_cast<f32>(bits);
}

// std140 layout of rivet_upscale.frag's RivetUpscaleParams.
struct UpscaleParityParams {
    Vec4 extents;
    Vec4 control;
    Vec4 lens;
};
static_assert(sizeof(UpscaleParityParams) == 48, "upscale parity params must match std140");

// std140 layout of rivet_resolve.frag's RivetResolveParams.
struct ResolveParityParams {
    Vec4 viewport;
    Vec4 lens;
    Mat4 inverse_view_projection;
    Mat4 previous_view_projection;
    Vec4 control;
    Vec4 rejection;
    Vec4 quality;
    Vec4 closest;
    Vec4 ladder;
    u32 frame = 0;
    u32 pad[3] = {0, 0, 0};
};
static_assert(sizeof(ResolveParityParams) == 256, "resolve parity params must match std140");

// One resolved texel from a deterministic, half-exact pattern.
[[nodiscard]] inline Vec3 parity_texel(u32 x, u32 y) {
    static constexpr f32 kLevels[4] = {0.0f, 0.25f, 0.5f, 0.75f};
    return Vec3{kLevels[(x + y) % 4u], kLevels[(x * 3u + y) % 4u], kLevels[(x + 2u * y) % 4u]};
}

// Effect shaders (shipping GLSL compiled into the test effect directory).
[[nodiscard]] inline std::vector<u8> read_effect_spirv(const char* filename) {
    const std::filesystem::path path =
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / filename;
#else
        std::filesystem::path("shaders") / filename;
#endif
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}


