#pragma once

// CPU oracle and measurement helpers for the forward temporal resolve (TAA).
//
// The resolve in `shaders/glsl/taa_resolve.frag` mirrors `taa::resolve()`:
//   - validate the Rg16Float velocity pair and clamp implausible screen displacements
//   - optional history-depth and normal rejection
//   - optional closest-occluder packing (v3): a previous depth/normal gather keeps the closest
//     normal/velocity-consistent candidate for disocclusion, the velocity guard and the
//     history fetch
//   - YCoCg (or legacy RGB) variance clamp with a tunable radius
//   - spatial 3x3 fallback when the history is invalid
//   - confidence value for the debug view
//
// Defaults reproduce the legacy resolve, so the CPU reference also pins the default path.
// The ghost/flicker probes in `tests/unit/renderer/test_taa.cpp` use these helpers without a
// Vulkan device; the limitation is documented in `docs/rivet-quality.md`.

#include "whale/math/Vec.h"
#include "rivet/Rivet.h"

#include <array>
#include <cstddef>
#include <span>

namespace whale::renderer::taa {

enum class ClampMode : u32 {
    LegacyRgb = 0, // v1: 3x3 mean +/- 1..2 sigma
    YCoCg = 1,     // v2: radius-selectable variance clamp in YCoCg
    Disabled = 2,  // history is not clipped
};

struct Settings {
    ClampMode clamp = ClampMode::LegacyRgb;
    u32 clamp_radius = 1;           // 1 => 3x3, 2 => 5x5 (YCoCg mode)
    f32 clamp_gamma = 1.0f;
    bool velocity_validation = true;
    f32 max_velocity_screen = 0.25f;
    bool depth_rejection = false;   // compare against the reprojected history depth
    f32 depth_edge_threshold = 0.02f;
    bool normal_rejection = false;  // compare against the reprojected normal
    bool spatial_fallback = false;  // disoccluded pixels average the current 3x3

    // v3 closest-occluder packing. Off by default; `cop` implicitly enables the depth test
    // (and the normal test when the caller supplies normals).
    bool cop = false;
    u32 cop_radius = 1;                 // 1 => 3x3, 2 => 5x5 previous-frame taps
    f32 cop_normal_threshold = 0.9f;
    f32 cop_velocity_tolerance = 1.5f;  // pixels
};

struct Inputs {
    Vec3 current{};
    Vec3 history{};          // reprojected history colour
    Vec2 velocity{};         // UV-space <- Rg16Float
    Vec2 resolution{1.0f, 1.0f};
    f32 depth = 0.0f;        // linear depth
    f32 previous_depth = 0.0f;
    Vec3 normal{};
    Vec3 previous_normal{};
    bool has_normal = false;
    bool on_screen = true;
    bool reset = false;
    bool sky = false;        // device depth == 1: no meaningful previous surface
    bool depth_edge = false; // current-frame 3x3 depth discontinuity
    // Row-major taps. 9 taps for 3x3; 25 taps for a 5x5 YCoCg radius.
    std::array<Vec3, 25> taps{};
    u32 tap_count = 9;
    // Row-major previous-frame candidates around the reprojected UV, for closest-occluder
    // packing. `count` is 0 when the caller has no previous surface neighbourhood.
    std::array<rivet::OccluderSample, 25> history_taps{};
    u32 history_tap_count = 0;
};

struct Output {
    Vec3 color{};
    f32 alpha = 1.0f;
    f32 confidence = 1.0f;
    bool disoccluded = false;
    bool clipped = false;
    Vec2 velocity{};
    // Closest-occluder packing result. `cop_used` is false when the feature is off or no
    // candidate survived; `cop_rejected` is true when the packed candidate failed the normal or
    // guide-velocity guard. `cop_uv` is the selected candidate's previous-frame texel; when
    // `cop_center` is true the caller keeps `inputs.velocity`'s sub-pixel `previous_uv` instead.
    bool cop_used = false;
    bool cop_center = false;
    bool cop_rejected = false;
    f32 cop_depth = 0.0f;
    f32 cop_normal_weight = 0.0f;
    f32 cop_velocity_error = 0.0f;
    Vec2 cop_uv{};
};

// Mirrors the shader resolve for one pixel.
[[nodiscard]] Output resolve(const Inputs& inputs, const Settings& settings);

// Per-pixel absolute difference statistics between two resolved frames. Used by the static
// convergence probe; a converged frame pair has mean/max below the budgets in the doc.
struct FrameDelta {
    f64 mean_abs = 0.0;
    f64 max_abs = 0.0;
    f64 p99_abs = 0.0;
    usize samples = 0;
};

[[nodiscard]] FrameDelta frame_delta(std::span<const Vec3> previous,
                                     std::span<const Vec3> current);

// A pixel is bright when its luma exceeds `background + threshold * (object - background)`.
// Pixels above that level outside [object_begin_x, object_end_x] are trailing history.
struct GhostStats {
    u32 ghost_pixels = 0;
    u32 object_pixels = 0;
    u32 trail_pixels = 0; // horizontal distance from the true object bounds
    f32 ratio = 0.0f;     // ghost / object
};

[[nodiscard]] GhostStats measure_ghost(std::span<const Vec3> frame, u32 width, u32 height,
                                       u32 object_begin_x, u32 object_end_x, f32 object_level,
                                       f32 background_level, f32 threshold = 0.5f);

} // namespace whale::renderer::taa
