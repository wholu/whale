#pragma once

// Private helpers shared by the three screen-space test translation units
// (test_screen_space.cpp, test_screen_space_courtyard.cpp and
// test_screen_space_gpu.cpp).
//
// The three files used to be one 6000-line translation unit, so these helpers
// sat in its anonymous namespace. Several tests in each unit still call them,
// and an anonymous namespace is per-translation-unit, so per
// docs/design/module-layout.md the shared ones live here as `inline`
// definitions: one definition across the three units, never installed.

#include "whale/math/Math.h"
#include "whale/renderer/ScreenSpace.h"
#include "strata/StrataHzb.h"
#include "test_paths.h"

#include <cmath>
#include <cstring>
#include <filesystem>
#include <vector>

namespace screen_space_test {

inline whale::renderer::ScreenSpaceView make_view() {
    whale::renderer::ScreenSpaceView view;
    view.view = whale::Mat4::look_at_rh({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f});
    view.projection = whale::Mat4::perspective_rh_zo(whale::radians(60.0f), 16.0f / 9.0f, 0.1f, 100.0f);
    view.near_plane = 0.1f;
    view.far_plane = 100.0f;
    view.width = 320;
    view.height = 180;
    return view;
}

inline whale::f32 depth_at_view_z(const whale::Mat4& projection, whale::f32 view_z) {
    const whale::Vec4 clip = projection * whale::Vec4(0.0f, 0.0f, view_z, 1.0f);
    return clip.z / clip.w;
}

inline std::filesystem::path effect_shader_dir() {
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
    return test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR);
#elif defined(WHALE_R0_SHADER_DIR)
    return test::absolute_path(WHALE_R0_SHADER_DIR);
#else
    return std::filesystem::path("shaders");
#endif
}

[[nodiscard]] inline whale::u16 to_half(whale::f32 value) {
    whale::u32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const whale::u32 sign = (bits >> 16u) & 0x8000u;
    const whale::u32 exponent = (bits >> 23u) & 0xffu;
    whale::u32 mantissa = bits & 0x7fffffu;
    if (exponent == 0xffu) {
        return static_cast<whale::u16>(sign | 0x7c00u | (mantissa != 0u ? 0x0200u : 0u));
    }
    const whale::i32 shifted = static_cast<whale::i32>(exponent) - 127 + 15;
    if (shifted >= 0x1f) {
        return static_cast<whale::u16>(sign | 0x7c00u);
    }
    if (shifted <= 0) {
        return static_cast<whale::u16>(sign);
    }
    const whale::u32 rounded = mantissa + 0x1000u;
    return static_cast<whale::u16>(sign | (static_cast<whale::u32>(shifted) << 10u) | (rounded >> 13u));
}

[[nodiscard]] inline whale::f32 from_half(whale::u16 half) {
    const whale::u32 sign = static_cast<whale::u32>(half & 0x8000u) << 16u;
    const whale::u32 exponent = (half >> 10u) & 0x1fu;
    const whale::u32 mantissa = half & 0x3ffu;
    whale::u32 bits = 0;
    if (exponent == 0u) {
        if (mantissa == 0u) {
            bits = sign;
        } else {
            whale::f32 value = static_cast<whale::f32>(mantissa) / 1024.0f;
            value *= std::pow(2.0f, -14.0f);
            std::memcpy(&bits, &value, sizeof(bits));
            bits |= sign;
        }
    } else if (exponent == 0x1fu) {
        bits = sign | 0x7f800000u | (mantissa << 13u);
    } else {
        bits = sign | ((exponent + 112u) << 23u) | (mantissa << 13u);
    }
    whale::f32 value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

struct TestSsrHzb {
    whale::renderer::strata::StrataHzbPyramid pyramid;
    whale::renderer::SsrHzbLayout layout;
};

inline TestSsrHzb build_ssr_hzb(whale::u32 width, whale::u32 height,
                                const std::vector<whale::f32>& depth, bool half_mip0 = true) {
    whale::renderer::strata::StrataHzbBuildOptions options;
    options.half_mip0 = half_mip0;
    TestSsrHzb result;
    result.pyramid =
        whale::renderer::strata::strata_hzb_build_cpu(width, height, depth, options);
    result.layout.level_count = static_cast<whale::u32>(result.pyramid.levels.size());
    result.layout.mip0_width = result.pyramid.width;
    result.layout.mip0_height = result.pyramid.height;
    result.layout.half_mip0 = half_mip0;
    return result;
}

inline whale::renderer::SsrHzbSample sample_ssr_hzb(
    const whale::renderer::strata::StrataHzbPyramid& pyramid, whale::u32 level, whale::u32 x,
    whale::u32 y) {
    const whale::renderer::strata::StrataHzbLevel& info = pyramid.levels[level];
    const whale::usize index =
        static_cast<whale::usize>(info.offset) + static_cast<whale::usize>(y) * info.width + x;
    return {pyramid.min_depth[index], pyramid.max_depth[index]};
}

inline whale::Vec2 project_test_uv(const whale::renderer::ScreenSpaceView& view,
                                 const whale::Vec3& position) {
    const whale::Vec4 clip = view.projection * whale::Vec4(position, 1.0f);
    return {clip.x / clip.w * 0.5f + 0.5f, 0.5f - clip.y / clip.w * 0.5f};
}

} // namespace screen_space_test
