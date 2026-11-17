#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <array>
#include <span>
#include <string_view>
#include <vector>

// CPU reference for the screen-space outline edge terms and toon shadow banding.
//
// The arithmetic here is the same as shaders/glsl/outline_edge.frag and the
// toon_shadow_band() helper in shaders/glsl/include/toon.glsl. Keeping a CPU
// copy lets the unit tests pin the threshold, dilation and quantization
// behaviour without a GPU, while the shader stays the shipping implementation.
namespace whale::renderer {

enum class OutlineMode : u32 {
    Off = 0,
    Depth = 1,
    Stencil = 2,
    Both = 3,
};

[[nodiscard]] std::string_view outline_mode_name(OutlineMode mode);
[[nodiscard]] bool parse_outline_mode(std::string_view text, OutlineMode& out);

// Raw [0, 1] depth-buffer value to positive view-space depth. Values at or
// past 0.999999 are background and linearise to 1e6, matching the shader.
[[nodiscard]] f32 outline_linear_depth(f32 raw_depth, f32 near_plane, f32 far_plane);

// View-space position reconstructed from a [0, 1] UV and linear depth. UV is
// top-left origin; the shader uses the same fullscreen UV convention.
[[nodiscard]] Vec3 outline_view_position(f32 uv_x, f32 uv_y, f32 linear_depth,
                                         f32 tan_half_fov_y, f32 aspect);

// 3x3 tap order shared with the shader:
//   0 1 2      (-x,-y) (0,-y) (+x,-y)
//   3 4 5      (-x, 0) centre (+x, 0)
//   6 7 8      (-x,+y) (0,+y) (+x,+y)
// `outline_depth_edge_value` returns the relative Laplacian; a pixel is an
// edge when the value exceeds `depth_threshold`.
[[nodiscard]] f32 outline_depth_edge_value(const std::array<f32, 9>& linear_depths);

// Normal-aware second term. Two normals are estimated from the centre and the
// two tangent pairs; a crease is any surface where they disagree. Returns a
// value in [0, 2] (1 - dot), and 0 for a degenerate centre.
[[nodiscard]] f32 outline_normal_edge_value(const std::array<Vec3, 9>& view_positions);

// True when the depth term or (when normal_threshold > 0) the normal term
// fires. `normal_threshold <= 0` keeps the legacy depth-only behaviour.
[[nodiscard]] bool outline_is_edge(const std::array<f32, 9>& linear_depths,
                                   const std::array<Vec3, 9>& view_positions,
                                   f32 depth_threshold, f32 normal_threshold);

// Chebyshev-ring dilation of a single-channel object mask. A pixel is marked
// (255) when it is not already inside the mask and any mask sample lies within
// `radius_px` pixels on either axis. Pixels inside the mask stay 0 so the
// composite never paints over the object itself.
[[nodiscard]] std::vector<u8> dilate_outline_mask(std::span<const u8> mask, u32 width,
                                                  u32 height, u32 radius_px);

// Quantizes a shadow factor into `bands` equal steps and blends by `banding`.
// banding == 0 returns the input unchanged, so a default toon material keeps
// the pre-banding output byte-identical.
[[nodiscard]] f32 toon_shadow_band(f32 shadow, f32 banding, f32 bands);

// Four bands is the shipped anime/hybrid count.
inline constexpr f32 kToonShadowBands = 4.0f;

} // namespace whale::renderer
