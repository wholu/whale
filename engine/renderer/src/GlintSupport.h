#pragma once

// Shared helpers for the Glint render translation units, split out of
// engine/renderer/src/Glint.cpp by the module-layout split lane.
//
// One internal header next to the sources, never installed. The three anonymous-namespace
// helper blocks moved here verbatim, still inside `namespace whale::renderer`, with their
// definitions marked `inline`: one definition across the units, and no unit warns about
// a helper it does not call.

#include "whale/renderer/Glint.h"

#include "whale/core/Log.h"
#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>


namespace whale::renderer {
namespace {


constexpr f32 kPi = 3.14159265358979323846f;

inline std::vector<u8> read_binary_file(const std::filesystem::path& path) {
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

inline f32 sign_not_zero(f32 value) { return value >= 0.0f ? 1.0f : -1.0f; }

inline f32 radical_inverse_vdc(u32 bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return static_cast<f32>(bits) * 2.3283064365386963e-10f;
}

// Bilinear tap of an octahedral map inside one probe tile. `texels` is the interior size; the
// border texel is not part of the CPU array, so coordinates are clamped to the last interior
// texel (the GPU path clamps to the replication border instead).
inline Vec3 sample_octahedral_rgb(std::span<const Vec3> data, u32 probe, u32 texels, const Vec3& dir) {
    const Vec2 encoded = glint_octahedral_encode(dir);
    const f32 px = (encoded.x * 0.5f + 0.5f) * static_cast<f32>(texels) - 0.5f;
    const f32 py = (encoded.y * 0.5f + 0.5f) * static_cast<f32>(texels) - 0.5f;
    const f32 fx = std::floor(px);
    const f32 fy = std::floor(py);
    const f32 tx = px - fx;
    const f32 ty = py - fy;
    const auto load = [&](i32 x, i32 y) -> Vec3 {
        x = std::clamp(x, 0, static_cast<i32>(texels) - 1);
        y = std::clamp(y, 0, static_cast<i32>(texels) - 1);
        const usize index = static_cast<usize>(probe) * texels * texels +
                            static_cast<usize>(y) * texels + static_cast<usize>(x);
        return index < data.size() ? data[index] : Vec3{};
    };
    const Vec3 c00 = load(static_cast<i32>(fx), static_cast<i32>(fy));
    const Vec3 c10 = load(static_cast<i32>(fx) + 1, static_cast<i32>(fy));
    const Vec3 c01 = load(static_cast<i32>(fx), static_cast<i32>(fy) + 1);
    const Vec3 c11 = load(static_cast<i32>(fx) + 1, static_cast<i32>(fy) + 1);
    const Vec3 top = c00 * (1.0f - tx) + c10 * tx;
    const Vec3 bottom = c01 * (1.0f - tx) + c11 * tx;
    return top * (1.0f - ty) + bottom * ty;
}

inline Vec2 sample_octahedral_rg(std::span<const Vec2> data, u32 probe, u32 texels, const Vec3& dir) {
    const Vec2 encoded = glint_octahedral_encode(dir);
    const f32 px = (encoded.x * 0.5f + 0.5f) * static_cast<f32>(texels) - 0.5f;
    const f32 py = (encoded.y * 0.5f + 0.5f) * static_cast<f32>(texels) - 0.5f;
    const f32 fx = std::floor(px);
    const f32 fy = std::floor(py);
    const f32 tx = px - fx;
    const f32 ty = py - fy;
    const auto load = [&](i32 x, i32 y) -> Vec2 {
        x = std::clamp(x, 0, static_cast<i32>(texels) - 1);
        y = std::clamp(y, 0, static_cast<i32>(texels) - 1);
        const usize index = static_cast<usize>(probe) * texels * texels +
                            static_cast<usize>(y) * texels + static_cast<usize>(x);
        return index < data.size() ? data[index] : Vec2{};
    };
    const Vec2 c00 = load(static_cast<i32>(fx), static_cast<i32>(fy));
    const Vec2 c10 = load(static_cast<i32>(fx) + 1, static_cast<i32>(fy));
    const Vec2 c01 = load(static_cast<i32>(fx), static_cast<i32>(fy) + 1);
    const Vec2 c11 = load(static_cast<i32>(fx) + 1, static_cast<i32>(fy) + 1);
    const Vec2 top = c00 * (1.0f - tx) + c10 * tx;
    const Vec2 bottom = c01 * (1.0f - tx) + c11 * tx;
    return top * (1.0f - ty) + bottom * ty;
}



inline i64 floor_mod_i64(i64 value, i64 divisor) {
    if (divisor <= 0) {
        return 0;
    }
    const i64 remainder = value % divisor;
    return remainder < 0 ? remainder + divisor : remainder;
}



inline f32 hzb_fetch(const GlintHzb& hzb, u32 level, u32 x, u32 y) {
    if (level >= hzb.levels.size()) {
        return 0.0f;
    }
    const GlintHzbLevel& info = hzb.levels[level];
    x = std::min(x, info.width - 1u);
    y = std::min(y, info.height - 1u);
    return hzb.data[static_cast<usize>(info.offset) + static_cast<usize>(y) * info.width + x];
}


} // namespace

} // namespace whale::renderer
