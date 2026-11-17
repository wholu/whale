#pragma once

// CPU reference for the Strata hierarchical-Z (HZB) occlusion pass.
//
// The runtime builds a two-value depth pyramid from the previous frame's scene depth and tests
// the next frame's cluster cut against it. The pyramid is a standard power-of-two reduction of
// the [0, 1] depth buffer (0 = near, 1 = far):
//
//   level 0      full resolution; `min` and `max` both hold the texel depth
//   level l      half the extent of level l-1 in each axis, clamped to at least one texel
//   max_depth    farthest covered surface depth; 0 means "incomplete/empty cell"
//   min_depth    nearest covered surface depth; 1 means "incomplete/empty cell"
//
// A coarse texel is *complete* only when all four of its children are complete and non-empty.
// That is the conservative rule for occlusion: a cell that contains any empty pixel (sky or a
// disocclusion) must never reject a box, because the box could be visible through that pixel.
// The shader implements the same rule; see shaders/glsl/strata_hzb_build.comp and
// strata_cull.comp.
//
// The box test mirrors NaniteHZBCull.ush's contract (read-only reference): project the world
// AABB, pick a coarse mip whose texels are fully covered by the screen rect, and compare the
// box's *nearest* depth against the cell's *farthest* depth. Only when the box is behind every
// surface in every covered cell is it rejected. Near-plane crossings, sub-pixel rects, very
// large rects and empty cells all fall back to "visible". This makes the HZB decision a strict
// subset of the unfiltered cut (monotonic) and popping-free at the cost of missed occlusions.
//
// Mip 0 can be built at half extent (the runtime default). Its texels then cover a 2 x 2 block
// of full-resolution depth, exactly like the reference HZB's hard-coded half-resolution start.
// The rounding rule is documented on strata_hzb_mip0_extent(); tests pin both it and the
// resulting rect math against the full-resolution reference.
//
// A cluster rejected by the previous-frame pyramid is re-tested against the *current* frame's
// pyramid by strata_hzb_repair_cut_cpu(), which mirrors the GPU post/repair pass. That is what
// removes one-frame popping when a dynamic occluder moves.

#include "whale/asset/Strata.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

#include <span>
#include <vector>

namespace whale::renderer::strata {

inline constexpr u32 kStrataHzbMaxLevels = 16;
// Depth values at or above this are treated as the far plane ("no surface written"). The
// standard [0, 1] projection clears to exactly 1.0, so the margin only absorbs precision.
inline constexpr f32 kStrataHzbEmptyDepth = 0.99999f;

struct StrataHzbLevel {
    u32 width = 0;
    u32 height = 0;
    u32 offset = 0; // first texel of this level in the flat arrays
};

struct StrataHzbBuildOptions {
    // Build mip 0 at half extent. Each level-0 texel then reduces the 2 x 2 full-resolution
    // depth block at `2 * position` (clamped at the last odd row/column). This cuts level-0
    // texel work to 25% and is the runtime default; false reproduces the merged full-resolution
    // mip 0 bit-for-bit.
    bool half_mip0 = false;
};

struct StrataHzbPyramid {
    // Mip 0 extent. When `half_mip0` is set these are half of the sampled depth extent.
    u32 width = 0;
    u32 height = 0;
    // Sampled depth extent. The box test projects into this space and maps the resulting pixel
    // rect down to mip 0, so it must stay the full-resolution extent.
    u32 pixel_width = 0;
    u32 pixel_height = 0;
    bool half_mip0 = false;
    std::vector<StrataHzbLevel> levels;
    std::vector<f32> min_depth;
    std::vector<f32> max_depth;

    [[nodiscard]] bool valid() const {
        return width != 0u && height != 0u && !levels.empty() && min_depth.size() == max_depth.size() &&
               !max_depth.empty();
    }
    [[nodiscard]] usize texel_count() const { return max_depth.size(); }
};

// Full extent -> mip 0 extent. Half mode rounds *up*: every full-resolution pixel belongs to a
// texel, and a box touching only the trailing odd row/column can still be tested. The rule is
// `(extent + 1) / 2`, clamped to at least one texel. It matches the reference's hard-coded
// half-resolution start on even extents and is the documented conservative choice for odd ones.
[[nodiscard]] u32 strata_hzb_mip0_extent(u32 full_extent, bool half_mip0);

// Levels = highest set bit of max(mip0 width, mip0 height) + 1; level l is
// (max(width >> l, 1), max(height >> l, 1)). The chain always ends at 1 x 1.
[[nodiscard]] u32 strata_hzb_level_count(u32 width, u32 height);
// Builds the min/max pyramid from a standard [0, 1] depth buffer whose size is at least
// width * height. Returns an empty pyramid for a zero extent or a short buffer. `width` and
// `height` are the sampled depth extent; the mip 0 extent comes from options.half_mip0.
[[nodiscard]] StrataHzbPyramid strata_hzb_build_cpu(u32 width, u32 height, std::span<const f32> depth,
                                                   const StrataHzbBuildOptions& options = {});

struct StrataHzbTestOptions {
    // Absolute and relative slack added to the cell maximum before a box is rejected. Larger
    // values are safer (fewer false occlusions) at the cost of a weaker cut.
    f32 depth_bias = 1.5e-4f;
    f32 relative_bias = 2.0e-3f;
    // A rect covering more than this fraction of the screen is always treated as visible. Large
    // clusters are the ones most likely to straddle a depth discontinuity and most expensive to
    // get wrong; this is the documented large-cluster fallback.
    f32 max_screen_area = 0.5f;
    // Upper bound on the number of coarse texels one test may touch.
    u32 max_cells = 64;
};

struct StrataHzbTest {
    bool occluded = false;
    u32 level = 0; // level that produced the decision (0 = mip 0)
    u32 cells = 0; // texels touched at that level
};

// Inclusive full-resolution pixel-centre rect mapped to the inclusive coarse-texel rect that is
// *fully covered* at `level`. Exposed so tests pin the half-resolution rounding at every edge.
struct StrataHzbTexelRect {
    i32 x0 = 0;
    i32 y0 = 0;
    i32 x1 = 0;
    i32 y1 = 0;
    bool valid = false;
};

[[nodiscard]] StrataHzbTexelRect strata_hzb_texel_rect_cpu(const StrataHzbPyramid& pyramid, i32 pixel_x0,
                                                           i32 pixel_y0, i32 pixel_x1, i32 pixel_y1,
                                                           u32 level);

// Projects `bounds_min`/`bounds_max` through `model` and `view_projection` and tests the
// conservative screen rect against the pyramid. Returns occluded only when the box is behind
// every surface in every fully covered texel. Near-plane crossings, boxes whose rect covers no
// pixel centre, large rects, empty cells and malformed pyramids return false.
[[nodiscard]] StrataHzbTest strata_hzb_test_bounds_cpu(const StrataHzbPyramid& pyramid,
                                                       const Mat4& view_projection, const Vec3& bounds_min,
                                                       const Vec3& bounds_max,
                                                       const Mat4& model = Mat4::identity(),
                                                       const StrataHzbTestOptions& options = {});

struct StrataHzbFilterStats {
    u32 tested = 0;
    u32 rejected = 0;
    u32 cells = 0; // total texels touched by all rejected tests
};

// Filters an already computed cut. Output order is the input order, so the result is
// deterministic and byte-for-byte equal to the input when the HZB is invalid or disabled.
// `triangle_count` and `max_error_px` are recomputed from the surviving clusters. When
// `rejected` is non-null it receives the removed cluster indices in the same order, which is
// the frozen input list of the current-frame repair pass.
[[nodiscard]] bool strata_hzb_filter_cut_cpu(const asset::StrataAsset& strata, const asset::StrataCut& cut,
                                             const StrataHzbPyramid& pyramid, const asset::StrataView& view,
                                             asset::StrataCut& out, StrataHzbFilterStats* stats = nullptr,
                                             const StrataHzbTestOptions& options = {},
                                             std::vector<u32>* rejected = nullptr);

struct StrataHzbRepairStats {
    u32 tested = 0;          // clusters carried into the repair list
    u32 restored = 0;        // visible again against the current-frame pyramid
    u32 still_rejected = 0;  // still behind a current surface
    u32 cells = 0;           // texels touched by all repair tests
};

// Re-tests *only* the clusters rejected by the previous-frame pass against the current-frame
// pyramid. Output order is the input (`rejected`) order, so the repair list is deterministic.
// An invalid current pyramid returns an empty repair list (the caller then draws nothing extra).
[[nodiscard]] bool strata_hzb_repair_cut_cpu(const asset::StrataAsset& strata,
                                             std::span<const u32> rejected,
                                             const StrataHzbPyramid& current,
                                             const asset::StrataView& view, asset::StrataCut& out,
                                             StrataHzbRepairStats* stats = nullptr,
                                             const StrataHzbTestOptions& options = {});

struct StrataHzbFrameStats {
    u32 tested = 0;             // clusters in the unfiltered cut
    u32 pre_repair_rejected = 0;
    u32 repaired = 0;
    u32 still_rejected = 0;
    u32 final_visible = 0;
    u32 cells = 0;
};

// One-frame CPU mirror of the GPU main + repair pair: filter against `previous`, then re-test
// the rejected subset against `current`. `main_out` and `repair_out` are separate draw lists
// (the sample issues two indirect draws from the same split); their union has no duplicates and
// the final visible set equals filtering the cut against `current` alone whenever `previous` is
// at least as conservative, which the caller guarantees with the view-compatibility gate.
[[nodiscard]] bool strata_hzb_frame_cpu(const asset::StrataAsset& strata, const asset::StrataCut& cut,
                                        const StrataHzbPyramid& previous,
                                        const StrataHzbPyramid& current, const asset::StrataView& view,
                                        asset::StrataCut& main_out, asset::StrataCut& repair_out,
                                        StrataHzbFrameStats* stats = nullptr,
                                        const StrataHzbTestOptions& options = {});

// Per-frame view stamp used to reject a stale pyramid after a camera cut or resize. A pyramid is
// valid only for a similar pose: the same extent, near plane and aspect, a camera translation
// within `max_distance`, and a forward vector within `max_angle_radians`.
struct StrataHzbViewStamp {
    Mat4 view_projection = Mat4::identity();
    Vec3 eye{};
    Vec3 forward{0.0f, 0.0f, -1.0f};
    f32 near_plane = 0.1f;
    f32 tan_half_fov_y = 0.57735026f;
    u32 width = 0;
    u32 height = 0;
};

[[nodiscard]] bool strata_hzb_view_compatible_cpu(const StrataHzbViewStamp& previous,
                                                  const StrataHzbViewStamp& current, f32 max_distance = 0.5f,
                                                  f32 max_angle_radians = 0.034906585f);

} // namespace whale::renderer::strata
