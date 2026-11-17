#pragma once

#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace whale::renderer {

// Camera contract shared by the screen-space passes and their CPU reference implementations.
// `projection` is the unjittered perspective matrix (right-handed, depth [0, 1]); the screen-space
// passes must not inherit TAA's sub-pixel jitter.
struct ScreenSpaceView {
    Mat4 view = Mat4::identity();
    Mat4 projection = Mat4::identity();
    f32 near_plane = 0.1f;
    f32 far_plane = 200.0f;
    u32 width = 1;
    u32 height = 1;

    [[nodiscard]] bool valid() const {
        return width > 0 && height > 0 && near_plane > 0.0f && far_plane > near_plane;
    }
    [[nodiscard]] Mat4 view_projection() const { return projection * view; }
    [[nodiscard]] Mat4 inverse_projection() const { return projection.inverse(); }
};

// ---------------------------------------------------------------------------------------------
// R3 input contract
// ---------------------------------------------------------------------------------------------
//
// R1 (GBuffer/deferred) is not merged on this base commit. Both passes therefore consume the
// minimal depth/normal interface below; the texture formats match `GBufferTargets` from the R1
// branch so the wiring is a handle swap, not a rewrite:
//
//   depth    D32_SFLOAT   sampled depth, 1.0 = background
//   normals  Rgba16Float  rgb = world-space normal (or *0.5+0.5 with `normals_encoded`)
//   material Rgba8Unorm   r = roughness, g = metallic (GBufferC contract)
//
// When `normals` is kInvalid the passes reconstruct normals from depth derivatives. When
// `material` is kInvalid they use the uniform fallback roughness in the settings. That keeps the
// forward path (which has no GBuffer) testable and makes the R1 rebase explicit.
struct SsaoInputs {
    TextureHandle depth = FrameGraph::kInvalid;
    // Optional GBufferB normal target. Raw world-space normals by default.
    TextureHandle normals = FrameGraph::kInvalid;
    bool normals_encoded = false;
};

struct SsaoSettings {
    bool enabled = true;
    // World-space sampling radius. The screen-space disk follows the projected radius, and near
    // pixels use a smaller radius to avoid the close-up temporal artifacts Intel's SSAO documents.
    f32 radius = 0.55f;
    f32 intensity = 1.6f;
    f32 bias = 0.015f;
    // Occluders farther in front of a sample than this are rejected (halo guard).
    f32 thickness = 0.5f;
    f32 power = 1.2f;
    // Bilateral blur: linear-depth sigma in 1/m and the normal-dot power.
    f32 blur_depth_sigma = 10.0f;
    f32 blur_normal_power = 24.0f;
};

// ---------------------------------------------------------------------------------------------
// Optional Hi-Z acceleration for the SSR trace
// ---------------------------------------------------------------------------------------------
//
// The pass consumes the Strata min/max depth pyramid when the caller supplies it. The pyramid is
// the flat, per-frame-slot buffer owned by `strata::StrataHzbPass`; SSR does not allocate a second
// one. The layout mirrors `strata_hzb_build.comp`:
//
//   level 0       mip0_width x mip0_height texels. With `half_mip0` each texel reduces the 2 x 2
//                 sampled-depth block at `2 * position` (clamped at the last odd row/column);
//                 otherwise one texel is one sampled-depth pixel.
//   level l > 0   max(mip0_width >> l, 1) x max(mip0_height >> l, 1).
//   texel         interleaved (min, max) raw depth in [0, 1]. `max == 0` marks an incomplete or
//                 empty cell: the build only marks a cell complete when every covered child is
//                 non-empty, so SSR treats (1, 0) as "unknown" and refines instead of skipping.
//   storage       level 0 first, then level 1, ..., packed with no padding.
//
// The pyramid is external to the FrameGraph. The owning build pass ends with a compute barrier and
// `SsrPass::record_trace()` adds an explicit ShaderWrite -> ShaderRead buffer barrier, so callers
// only need to record the build before the SSR trace pass in the same submission. A cached graph
// binds descriptors once, so a ring-owned pyramid must also set `SsrHzbInput::frame_buffer`; the
// pass then resolves and rebinds the current frame's slot at record time.
struct SsrHzbLayout {
    u32 level_count = 0;
    u32 mip0_width = 0;
    u32 mip0_height = 0;
    bool half_mip0 = false;

    [[nodiscard]] bool valid() const {
        return level_count > 0 && mip0_width > 0 && mip0_height > 0;
    }
};

struct SsrHzbInput {
    // Interleaved (min, max) raw depth, level 0 first. Not owned: the buffer must outlive every
    // graph that references it (the Strata pass retires old generations only after their last
    // submission completes).
    const rhi::Buffer* buffer = nullptr;
    SsrHzbLayout layout{};
    // Optional resolver for a ring-owned pyramid. A cached FrameGraph binds descriptors once, but
    // the producer writes a different ring slot every frame; when set, record_trace() resolves the
    // buffer for the frame it is recording, rewrites binding 7 on that frame's set and barriers
    // that buffer. Without it the build-time `buffer` is used (single-slot caller).
    std::function<const rhi::Buffer*(u64 frame_index)> frame_buffer;
    // Per-frame build result. When set, record_trace() asks it whether the pyramid producer
    // successfully recorded this frame; a false answer forces the linear march for that frame even
    // though a layout and buffer are bound. The sample sets it false at build entry and true only
    // after the build pass records, so a failed build never traces stale pyramid data.
    std::function<bool(u64 frame_index)> frame_ready;

    [[nodiscard]] bool valid() const { return buffer != nullptr && layout.valid(); }
};

// True only when the trace may use the pyramid for this frame: a layout is bound, the producer
// reported success and the per-frame resolver returned a buffer. Any false input selects the
// linear march, which is the same path as "no HZB bound".
[[nodiscard]] bool ssr_hzb_trace_active(bool has_hzb, bool frame_ready,
                                        bool frame_buffer_resolved);

struct SsrInputs {
    TextureHandle depth = FrameGraph::kInvalid;
    TextureHandle normals = FrameGraph::kInvalid;
    // Optional GBufferC material target (r = roughness). When kInvalid the settings'
    // `material_roughness` is used.
    TextureHandle material = FrameGraph::kInvalid;
    // Lit HDR scene color. Required: hits are sampled from this image.
    TextureHandle scene_color = FrameGraph::kInvalid;
    // Optional prefiltered environment cubemap used for misses (the split-sum IBL cube).
    TextureHandle fallback_ibl = FrameGraph::kInvalid;
    // Optional GBuffer velocity (RG16F, screen-space UV motion = current - previous). When
    // kInvalid the temporal accumulator is skipped and the pass keeps the fresh-trace path.
    TextureHandle velocity = FrameGraph::kInvalid;
    // Optional min/max depth pyramid. When invalid the trace runs the 12-step linear march
    // byte-identically; when valid (and `SsrSettings::hiz_enabled`) it runs the Hi-Z traversal.
    SsrHzbInput hzb{};
    f32 fallback_max_lod = 8.0f;
    bool normals_encoded = false;
    bool material_has_metallic = true;
};

// Hard bound on Hi-Z cell visits per ray. The shader declares the same constant
// (`kSsrHzbMaxCells` in ssr_trace.comp); `SsrSettings::hiz_max_cells` may lower it, never raise it.
// Compile-time hard bound (must match ssr_trace.comp). v1 shipped with 64;
// v2 raises the ceiling to 128 so a caller can trace longer rays while the
// default budget stays at kSsrHzbDefaultCells (golden captures unchanged).
inline constexpr u32 kSsrHzbMaxCells = 128;
inline constexpr u32 kSsrHzbDefaultCells = 64;

// Clamps a per-pass request into the shader's hard bound. Exposed as a helper
// so the CPU oracle, the pass and the parameter upload share one rule.
[[nodiscard]] inline u32 ssr_hiz_cell_budget(u32 requested) noexcept {
    return std::clamp(requested, 1u, kSsrHzbMaxCells);
}

// Raw depth at or above this value is sky in the shader (`>= 0.999999`). The CPU oracles use the
// same cut so a depth that is not exactly 1.0 is still treated as background on both sides.
inline constexpr f32 kSsrSkyDepth = 0.999999f;

// Temporal accumulation for the half-resolution SSR trace. The shader ssr_temporal.comp and the
// CPU oracle in this header implement the same rules; section 4 of docs/screen-space.md is the
// contract.
struct SsrTemporalSettings {
    bool enabled = true;
    // Base history weight for a converged static pixel.
    f32 history_alpha = 0.88f;
    // Rougher reflections are lower-frequency and noisier, so they retain slightly more history.
    // Effective alpha = clamp(history_alpha + roughness_boost * roughness / max_roughness, 0, 0.98).
    f32 roughness_boost = 0.08f;
    // Clamp the reprojected history to the current 3x3 trace colour box. 1 keeps the raw
    // min/max box; values below 1 tighten it, values above 1 expand it.
    f32 clamp_scale = 1.0f;
    // Relative linear-depth mismatch (fraction of the current depth) that rejects history.
    f32 depth_rejection = 0.08f;
    // Minimum dot(current normal, reprojected normal). Only used when a normal target is bound.
    f32 normal_rejection = 0.90f;
    // Maximum |roughness(current) - roughness(reprojected)| in GBuffer units.
    f32 roughness_rejection = 0.12f;
    // Maximum motion-vector magnitude in UV units before history is rejected.
    f32 max_velocity = 0.25f;
    // Roughness cutoff used for the roughness-aware alpha. The host copies `SsrSettings::
    // max_roughness` into it before the GPU pass so both sides agree.
    f32 max_roughness = 0.70f;
    // Deterministic camera-cut detector. A larger turn or jump discards history.
    f32 cut_angle_degrees = 45.0f;
    f32 cut_distance = 100.0f;
    // Build-time input: true forces the accumulator to write the current sample every frame
    // (first frame, resize, teleport). Use SsrPass::request_reset() for a one-shot reset;
    // leaving this true disables accumulation until it is cleared.
    bool reset = false;
    // v2 opt-in (GetMaxFramesAccumulated). 0 keeps the v1 blend byte-identical.
    // When > 0, the number of frames a mirror-to-rough surface accumulates is
    // `ssr_max_frames_accumulated(value, roughness)`; history weight tapers to zero as
    // the history reaches that cap, so mirror reflections stop ghosting after 2 frames.
    u32 max_frames_accumulated = 0;
};

struct SsrSettings {
    bool enabled = true;
    u32 steps = 12;
    u32 refine_steps = 4;
    f32 max_distance = 40.0f;
    // View-space tolerance when deciding that the ray crossed a depth surface.
    f32 thickness = 0.35f;
    // Maximum per-pixel roughness that still receives a traced reflection.
    f32 max_roughness = 0.70f;
    // Roughness used when no material target is bound (forward path).
    f32 material_roughness = 0.22f;
    // Fade reflections over the last 20% of the ray and at the screen border.
    f32 edge_fade = 0.05f;
    f32 distance_fade = 0.20f;
    f32 intensity = 0.65f;
    // Half-res resolve: linear-depth difference (meters) tolerated while upsampling.
    f32 resolve_depth_threshold = 0.20f;
    // Hi-Z traversal over `SsrInputs::hzb`. Ignored when no pyramid is bound.
    bool hiz_enabled = true;
    // Level the traversal starts at, clamped to `layout.level_count - 1`.
    u32 hiz_start_level = 3;
    // Cell budget. Clamped to `kSsrHzbMaxCells` (128) by the pass and oracle;
    // the default 64 keeps every v1 capture byte-identical.
    u32 hiz_max_cells = kSsrHzbDefaultCells;
    // Opt-in cone-traced, tile-classified trace. False keeps the linear/Hi-Z path byte-identical.
    // The sample enables it with `--ssr-cone`; it is not part of the default pipeline.
    bool cone_enabled = false;
    // 8x8 tile classifier. A tile is planar when its view normals agree, its non-sky linear depth
    // range is small and its velocity is low. Mixed/sky-heavy tiles are classified, but a sky tile
    // still traces any non-sky centre pixel linearly (it is a silhouette, not "nothing here").
    f32 cone_planar_depth_range = 0.08f;
    f32 cone_planar_normal_coherence = 0.985f;
    f32 cone_planar_max_velocity = 0.02f;
    f32 cone_sky_fraction = 0.875f;
    // Planar tiles use a reduced linear march; complex tiles use the Hi-Z walk when available.
    f32 cone_planar_step_scale = 0.5f;
    // Cone footprint, in full-resolution pixels at 720p, scaled by full_height / 720. The radius
    // grows with roughness and with the march parameter (distance along the ray).
    f32 cone_base_radius = 1.0f;
    f32 cone_roughness_radius = 6.0f;
    f32 cone_distance_radius = 4.0f;
    // Extra accepted thickness (meters) per footprint radius pixel, scaled by
    // `max_distance / full_height`. The centre tap always uses the strict `thickness` rule.
    f32 cone_thickness_scale = 0.5f;

    // the cone radius uses atan(3 * roughness^2), normalized so roughness 1 keeps
    // the same budget; low roughness focuses the cone more sharply than the v1
    // linear term. False keeps the v1 footprint byte-identical.
    bool cone_physical_lobe = false;
    // Temporal accumulation. Disabling it reproduces the pre-temporal fresh-trace resolve.
    SsrTemporalSettings temporal{};
};

// SSR temporal history ring. `SsrPass` reads slot `frame_index % kSsrHistoryRing` and writes
// `(read + 1) % kSsrHistoryRing`; the helper below is the single source of truth for that mapping
// and is unit-tested without a device.
inline constexpr u32 kSsrHistoryRing = 3;

struct SsrHistorySlots {
    u32 read = 0;
    u32 write = 0;
};

[[nodiscard]] constexpr SsrHistorySlots ssr_history_slots(u64 frame_index) {
    const u32 read = static_cast<u32>(frame_index % kSsrHistoryRing);
    return {read, (read + 1u) % kSsrHistoryRing};
}

struct ScreenSpaceCompositeInputs {
    TextureHandle scene_color = FrameGraph::kInvalid;
    TextureHandle depth = FrameGraph::kInvalid;
    TextureHandle ao = FrameGraph::kInvalid;
    TextureHandle reflection = FrameGraph::kInvalid;
    TextureHandle normals = FrameGraph::kInvalid;
    TextureHandle material = FrameGraph::kInvalid;
    bool material_has_roughness = true;
};

struct ScreenSpaceCompositeSettings {
    // The forward path modulates the lit image; deferred lighting consumes the AO target directly
    // and sets `ao_enabled = false` here.
    bool ao_enabled = true;
    bool reflection_enabled = true;
    f32 ao_strength = 0.85f;
    f32 reflection_strength = 0.60f;
    f32 max_roughness = 0.70f;
    f32 material_roughness = 0.22f;
    // Schlick F0 for the screen-space reflection weight (dielectric).
    f32 reflection_f0 = 0.04f;
};

// ---------------------------------------------------------------------------------------------
// CPU reference model
//
// The GLSL passes mirror these functions. They exist so correctness (kernel shape, hemisphere
// visibility, bilateral weights, ray march and fallback) is testable without a Vulkan device.
// ---------------------------------------------------------------------------------------------
inline constexpr u32 kSsaoSampleCount = 16;
inline constexpr u32 kBlueNoiseSize = 64;

// Deterministic cosine-weighted hemisphere kernel, ordered by length from the centre outwards.
[[nodiscard]] std::array<Vec3, kSsaoSampleCount> ssao_sample_kernel();

// Ulichney void-and-cluster blue noise on a tileable `size x size` torus (size must be a power of
// two). Values are a permutation of 0..size*size-1 scaled to 0..255, which makes the tile sample
// the same rotation distribution no matter where it is repeated.
[[nodiscard]] std::vector<u8> generate_blue_noise(u32 size);

// Perspective depth [0,1] to positive view-space distance. Matches the engine's RH ZO projection.
[[nodiscard]] f32 linearize_depth(f32 depth, f32 near_plane, f32 far_plane);

[[nodiscard]] f32 smoothstep01(f32 edge0, f32 edge1, f32 value);

// Bilateral weight for the SSAO blur. `normal_dot` is dot(center_normal, sample_normal).
[[nodiscard]] f32 ssao_bilateral_weight(f32 center_linear_depth, f32 sample_linear_depth,
                                        f32 normal_dot, f32 depth_sigma, f32 normal_power);

// Visibility [0, 1] of a view-space point against a set of view-space occluders. 1 means fully
// lit. The same bias/thickness/range rules run in `ssao.comp`.
[[nodiscard]] f32 ssao_visibility(const Vec3& view_position, const Vec3& view_normal,
                                  std::span<const Vec3> view_occluders, f32 radius, f32 thickness,
                                  f32 bias);

// Fades a reflection out towards the screen border. `margin` is the distance to the nearest
// border in UV units.
[[nodiscard]] f32 ssr_edge_fade(f32 margin, f32 edge_fade);

struct SsrRayHit {
    bool hit = false;
    Vec2 uv{};
    f32 distance = 0.0f;
    f32 confidence = 0.0f;
};

// Screen-space ray march in view space. `sample_depth(uv)` returns raw depth in [0, 1] with a
// top-left UV origin (the same orientation as the scene depth texture). Misses return
// `hit == false`; the GPU pass then writes the IBL fallback color with confidence 0.
[[nodiscard]] SsrRayHit trace_ssr_ray(const ScreenSpaceView& view, const SsrSettings& settings,
                                      const Vec3& view_origin, const Vec3& view_direction,
                                      const std::function<f32(const Vec2&)>& sample_depth);

// Hi-Z cell payload. `min_depth`/`max_depth` are the raw [0, 1] depths stored by the pyramid;
// `max == 0` marks an incomplete/unknown cell, never "contains no geometry".
struct SsrHzbSample {
    f32 min_depth = 1.0f;
    f32 max_depth = 0.0f;
};

// Level extent and flat element offset for a `SsrHzbLayout`. The shader mirrors both functions.
[[nodiscard]] u32 ssr_hzb_level_extent(u32 mip0_extent, u32 level);
[[nodiscard]] u32 ssr_hzb_level_offset(const SsrHzbLayout& layout, u32 level);

// Coverage-exact UV rectangle of one pyramid cell at `level`, in the full-resolution [0, 1] UV
// space. A cell spans `[cell * cell_size, min((cell + 1) * cell_size, full)) / full` where
// `cell_size = (half_mip0 ? 2 : 1) << level`. This is the build's actual coverage; the older
// `cell / ceil(full / cell_size)` form stretched every cell and mis-bounded the last one at odd
// extents. The shader's `hiz_cell_interval()` mirrors these bounds.
struct SsrHzbCellBounds {
    f32 u0 = 0.0f;
    f32 v0 = 0.0f;
    f32 u1 = 0.0f;
    f32 v1 = 0.0f;
};

[[nodiscard]] SsrHzbCellBounds ssr_hiz_cell_bounds(const SsrHzbLayout& layout, u32 level,
                                                   u32 cell_x, u32 cell_y, u32 full_width,
                                                   u32 full_height);

// Deterministic Hi-Z traversal. `sample_hzb(level, x, y)` returns the cell min/max raw depth and
// must follow `layout`. The traversal:
//
//   1. starts at `settings.hiz_start_level` (clamped to the level count - 1) and at the clipped
//      ray start `t_begin`;
//   2. intersects the ray with the current cell's UV rectangle to get the cell's parameter
//      interval, then linearizes the cell's min/max and compares them with the ray's view-space
//      depth interval: a cell is a candidate only when a surface in it can satisfy
//      `0 < surface_z - ray_z <= thickness` somewhere in the interval;
//   3. on a rejected cell, advances `t` to the cell exit and raises the level by one; on a
//      candidate (or an incomplete cell) it descends one level. At level 0 it applies the same
//      point test and thickness rule as `trace_ssr_ray`, then binary-searches the candidate cell
//      and verifies the hit with the same rule before accepting it.
//
// `t` is monotone, the level changes are bounded by the pyramid height and the loop visits at most
// `min(settings.hiz_max_cells, kSsrHzbMaxCells)` cells, so the traversal always terminates.
// When `settings.hiz_enabled` is false, the layout is invalid or `sample_hzb` is empty, this
// delegates to `trace_ssr_ray()` and returns its result unchanged.
[[nodiscard]] SsrRayHit trace_ssr_ray_hiz(
    const ScreenSpaceView& view, const SsrSettings& settings, const SsrHzbLayout& layout,
    const Vec3& view_origin, const Vec3& view_direction,
    const std::function<f32(const Vec2&)>& sample_depth,
    const std::function<SsrHzbSample(u32, u32, u32)>& sample_hzb);

// ---------------------------------------------------------------------------------------------
// Opt-in cone-traced, tile-classified SSR
// ---------------------------------------------------------------------------------------------
//
// The default trace above is a bounded single-ray walk. The opt-in path adds:
//
//   1. an 8x8 tile classifier over the full-resolution depth/normal/velocity inputs. Tiles are
//      `Sky`, `Planar` or `Complex`; the class selects a reduced linear march for planar tiles and
//      the Hi-Z walk (when a pyramid is bound) for complex tiles;
//   2. a deterministic screen-space cone footprint at every candidate: the radius grows with
//      distance and roughness, and a fixed tap pattern (no random sampling) tests a width-aware
//      thickness tolerance. The centre tap keeps the strict `thickness` rule.
//
// `trace_ssr_ray_cone()` mirrors `ssr_trace.comp`'s cone branch. `tile_class` is the classifier
// result for the tile containing the traced centre pixel; the caller computes it with
// `ssr_tile_stats()` + `ssr_classify_tile()`, exactly like the shader does. When
// `settings.cone_enabled` is false this delegates to `trace_ssr_ray_hiz()`.
inline constexpr u32 kSsrTileSize = 8;
inline constexpr u32 kSsrConeTapCount = 16;

enum class SsrTileClass : u32 {
    Sky = 0,
    Planar = 1,
    Complex = 2,
};

struct SsrTileStats {
    u32 sample_count = 0;
    u32 sky_count = 0;
    f32 min_linear_depth = 0.0f;
    f32 max_linear_depth = 0.0f;
    // |sum(unit view normals)| / valid normal count. 1 means perfectly coherent. When no normal
    // callback is supplied (forward path) this is 1 so classification falls back to depth/velocity.
    f32 normal_coherence = 1.0f;
    // Maximum screen-space velocity magnitude in UV units.
    f32 max_velocity = 0.0f;
};

struct SsrTileSampleInputs {
    // Full-resolution raw depth indexed by pixel. Required.
    std::function<f32(u32, u32)> sample_depth;
    // Optional full-resolution unit view-space normal.
    std::function<Vec3(u32, u32)> sample_view_normal;
    // Optional full-resolution GBuffer velocity in UV units.
    std::function<Vec2(u32, u32)> sample_velocity;
};

// Aggregate one 8x8 tile starting at (tile_x, tile_y) * kSsrTileSize. Out-of-range tiles are
// clamped to the last full-resolution pixel and the sample count reflects the covered pixels.
[[nodiscard]] SsrTileStats ssr_tile_stats(const ScreenSpaceView& view, u32 tile_x, u32 tile_y,
                                          const SsrTileSampleInputs& inputs);

// Classifies an aggregate tile. Mirrors `ssr_tile_class()` in ssr_trace.comp.
[[nodiscard]] SsrTileClass ssr_classify_tile(const SsrTileStats& stats,
                                             const SsrSettings& settings);

// Cone-traced march. `tile_class` comes from the classifier for the centre pixel's tile.
// `sample_hzb` may be empty; complex tiles then use the full linear march. Sky tiles never apply
// the cone taps (a non-sky centre is a silhouette) and use the full linear march.
[[nodiscard]] SsrRayHit trace_ssr_ray_cone(
    const ScreenSpaceView& view, const SsrSettings& settings, const SsrHzbLayout& layout,
    SsrTileClass tile_class, const Vec3& view_origin, const Vec3& view_direction,
    const std::function<f32(const Vec2&)>& sample_depth,
    const std::function<SsrHzbSample(u32, u32, u32)>& sample_hzb);

// ---------------------------------------------------------------------------------------------
// SSR resolve oracle
// ---------------------------------------------------------------------------------------------
//
// `ssr_resolve.frag` resolves the half-resolution trace with a confidence-weighted 3x3 bilateral
// gather. The CPU mirror below exists because the shader itself has no readback test; it pins the
// two rules that are easy to get wrong:
//
//   1. every tap is fetched from the half-resolution trace and mapped to the representative
//      full-resolution pixel `min(2 * tap + 1, full_max)`, exactly like ssr_trace.comp;
//   2. RGB is multiplied by the tap confidence *before* the gather, so a neighbouring miss (whose
//      RGB is the IBL fallback) cannot tint a hit. The output alpha is the weighted confidence.
struct SsrResolveTap {
    Vec3 color{};
    // Hit confidence in [0, 1]; 0 marks an IBL fallback/miss write.
    f32 confidence = 0.0f;
};

struct SsrResolveResult {
    Vec3 color{};
    f32 confidence = 0.0f;
};

// Representative full-resolution pixel for a half-resolution tap: min(2 * tap + 1, full - 1).
// Returns {0, 0} for a zero-sized target.
[[nodiscard]] std::array<u32, 2> ssr_resolve_tap_pixel(u32 tap_x, u32 tap_y, u32 full_width,
                                                       u32 full_height);

// Confidence-weighted bilateral gather mirroring the body of ssr_resolve.frag:
//
//   weight(tap) = exp(-|linear(depth(tap)) - linear(depth(centre))| / max(threshold, 1e-3))
//   colour      = sum(rgb * confidence * weight) / sum(confidence * weight)
//   confidence  = sum(confidence * weight) / sum(weight)
//
// `uv` is the full-resolution output UV; the half-resolution centre and the 3x3 taps are clamped
// to the half extent. `sample_reflection(x, y)` returns a half-resolution trace texel and
// `sample_depth(x, y)` returns the raw depth at a full-resolution pixel. When every tap has zero
// confidence the colour is black; the confidence is the weight-normalised value (0 when the
// centre depth is sky).
[[nodiscard]] SsrResolveResult ssr_resolve_gather(
    const Vec2& uv, u32 full_width, u32 full_height, u32 half_width, u32 half_height,
    f32 depth_threshold, f32 near_plane, f32 far_plane,
    const std::function<SsrResolveTap(u32, u32)>& sample_reflection,
    const std::function<f32(u32, u32)>& sample_depth);

// ---------------------------------------------------------------------------------------------
// SSR temporal oracle
// ---------------------------------------------------------------------------------------------

struct SsrTemporalSample {
    Vec3 color{};
    // Hit confidence in [0, 1]; 0 marks an IBL fallback/miss write.
    f32 confidence = 0.0f;
    // v2: number of frames this history has accumulated (used only when
    // SsrTemporalSettings::max_frames_accumulated > 0). Default 0 keeps existing
    // two-field initializers valid.
    u32 frames = 0;
};

struct SsrTemporalSurface {
    // Raw depth in [0, 1], top-left UV origin. 1.0 means background.
    f32 depth = 1.0f;
    // View-space normal (unit length). Callers without a normal target pass the same value for
    // the current and reprojected surface, which disables normal rejection.
    Vec3 normal{0.0f, 0.0f, 1.0f};
    // GBuffer roughness in [0, 1].
    f32 roughness = 0.0f;
};

struct SsrTemporalInputs {
    // Current half-resolution pixel centre in UV units.
    Vec2 uv{};
    SsrTemporalSample current{};
    // Surface at the current pixel.
    SsrTemporalSurface surface{};
    // Surface sampled at `uv - velocity` in the current frame's GBuffer. Without a previous
    // GBuffer this is the standard cheap disocclusion proxy: static surfaces match, newly
    // exposed surfaces and moving silhouettes do not.
    SsrTemporalSurface reprojected{};
    // Screen-space motion vector (current UV - previous UV), as written by the GBuffer.
    Vec2 velocity{};
    SsrTemporalSample history{};
    // 3x3 current-frame trace neighbourhood, row-major. Index 4 is the centre and should equal
    // `current`; a mismatch silently diverges from the shader, which reads the taps and the
    // centre from the same texture.
    std::array<SsrTemporalSample, 9> neighbourhood{};
    f32 near_plane = 0.1f;
    f32 far_plane = 200.0f;
    bool history_valid = true;
    // Host reset (first frame, resize/scale change, camera cut, explicit request).
    bool reset = false;
};

struct SsrTemporalBox {
    Vec3 minimum{};
    Vec3 maximum{};
};

// Min/max over the 3x3 trace taps whose confidence is positive. When no tap credited a hit the
// box collapses to `fallback`, so the history is forced to the current sample.
[[nodiscard]] SsrTemporalBox ssr_temporal_box(std::span<const SsrTemporalSample> taps,
                                              const Vec3& fallback);

enum class SsrTemporalReject : u8 {
    None = 0,
    Reset,
    Offscreen,
    Velocity,
    Depth,
    Normal,
    Roughness,
    NoHistory,
};

// The rejection ladder, in the same order as ssr_temporal.comp. A value other than None means
// the history was discarded for this pixel.
[[nodiscard]] SsrTemporalReject ssr_temporal_reject(const SsrTemporalInputs& inputs,
                                                    const SsrTemporalSettings& settings);

struct SsrTemporalResult {
    Vec3 color{};
    f32 confidence = 0.0f;
    bool accepted = false;
    bool clamped = false;
    // Value written to the persistent history for the next frame. A miss keeps the previous
    // history (so a later hit can still reproject it) while the resolve input becomes confidence 0.
    SsrTemporalSample persistent{};
};

// Confidence-weighted blend of the current stochastic trace and the box-clamped, reprojected
// history. Mirrors the pixel body of ssr_temporal.comp.
[[nodiscard]] SsrTemporalResult ssr_temporal_accumulate(const SsrTemporalInputs& inputs,
                                                        const SsrTemporalSettings& settings);

// Deterministic R2 low-discrepancy offset in [-0.5, 0.5] half-res texels. Sample 0 is (0, 0) so
// the first frame of a sequence matches the unjittered centre tap.
// `GetMaxFramesAccumulated`: mirror
// reflections converge fast and are mostly handled by TAA, so they accumulate
// only 2 frames; rougher surfaces ramp linearly to `max_frames` by roughness 0.05.
// `max_frames` < 2 is clamped to 2; roughness is saturated to [0, 1]. The result
// is a u32 in [2, max(max_frames, 2)].
[[nodiscard]] u32 ssr_max_frames_accumulated(u32 max_frames, f32 roughness) noexcept;

[[nodiscard]] Vec2 ssr_temporal_jitter(u32 sample_index);



// of the R2 sequence; `tile_x/tile_y` identify the trace tile. False delegates
// to the v1 R2 overload byte-for-byte.
[[nodiscard]] Vec2 ssr_temporal_jitter(u32 sample_index, u32 tile_x, u32 tile_y,
                                       u32 frame_index, u32 bounce_index,
                                       u32 max_bounces, bool use_pcg);

// True when the unjittered view turned more than `max_angle_degrees` or the eye moved more than
// `max_distance` since `previous_view`. Used by the pass to reset history on camera cuts.
[[nodiscard]] bool ssr_camera_cut(const Mat4& previous_view, const Mat4& view,
                                  f32 max_angle_degrees, f32 max_distance);

// ---------------------------------------------------------------------------------------------
// GPU passes
// ---------------------------------------------------------------------------------------------

// Half-resolution hemisphere SSAO plus a depth/normal-aware bilateral blur. Returns the blurred
// AO handle at half resolution, or kInvalid when the inputs or device capabilities are missing.
class SsaoPass {
public:
    SsaoPass();
    ~SsaoPass();

    SsaoPass(const SsaoPass&) = delete;
    SsaoPass& operator=(const SsaoPass&) = delete;
    SsaoPass(SsaoPass&&) = delete;
    SsaoPass& operator=(SsaoPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& ssao_shader,
                              const std::filesystem::path& blur_shader);
    void destroy();
    [[nodiscard]] bool valid() const;

    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, const SsaoInputs& inputs,
                                             const ScreenSpaceView& view,
                                             const SsaoSettings& settings);
    // Updates the camera matrices written into the per-frame parameter block. The graph rebuild
    // only happens on resize/toggle, so callers that move the camera must call this every frame
    // before FrameGraph::execute().
    void set_view(const ScreenSpaceView& view) { view_ = view; }

private:
    static constexpr u32 kRing = 3;

    struct Params;
    struct BlurParams;

    void record_ssao(rhi::CommandList& commands, u64 frame_index);
    void record_blur(rhi::CommandList& commands, u64 frame_index);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> ssao_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> blur_layout_;
    std::unique_ptr<rhi::Pipeline> ssao_pipeline_;
    std::unique_ptr<rhi::Pipeline> blur_pipeline_;
    std::unique_ptr<rhi::Sampler> point_sampler_;
    std::unique_ptr<rhi::Sampler> linear_sampler_;
    std::unique_ptr<rhi::Texture> blue_noise_;

    std::array<std::shared_ptr<rhi::Buffer>, kRing> ssao_params_{};
    std::array<std::shared_ptr<rhi::DescriptorSet>, kRing> ssao_sets_{};
    std::array<std::shared_ptr<rhi::Buffer>, kRing> blur_params_{};
    std::array<std::shared_ptr<rhi::DescriptorSet>, kRing> blur_sets_{};

    ScreenSpaceView view_{};
    SsaoSettings settings_{};
    bool has_normals_ = false;
    bool normals_encoded_ = false;
    u32 width_ = 1;
    u32 height_ = 1;
};

// Half-resolution screen-space reflection march (linear by default, optional Hi-Z over the shared
// Strata depth pyramid) with an IBL fallback, followed by a full-resolution depth-aware resolve.
// Returns the full-resolution reflection target (rgb = reflection color, a = SSR hit confidence),
// or kInvalid.
class SsrPass {
public:
    SsrPass();
    ~SsrPass();

    SsrPass(const SsrPass&) = delete;
    SsrPass& operator=(const SsrPass&) = delete;
    SsrPass(SsrPass&&) = delete;
    SsrPass& operator=(SsrPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& trace_shader,
                              const std::filesystem::path& resolve_fragment_shader,
                              const std::filesystem::path& fullscreen_vertex_shader,
                              const std::filesystem::path& temporal_shader = {});
    void destroy();
    [[nodiscard]] bool valid() const;

    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, const SsrInputs& inputs,
                                             const ScreenSpaceView& view,
                                             const SsrSettings& settings);
    void set_view(const ScreenSpaceView& view) { view_ = view; }
    // Discards the accumulated reflection history on the next frame. Resize, render-scale and
    // camera-cut changes are detected automatically; callers use this after a forced teleport.
    void request_reset() { reset_pending_ = true; }

    // Readback accessors for the multi-frame GPU tests and diagnostics. They report what the last
    // recorded frame actually used rather than recomputing it from the frame index, so a test can
    // prove the kRing wiring and the per-frame Hi-Z gate without duplicating the pass logic.
    //
    // `history_texture()` is one persistent half-resolution ring slot (rgb = reflected colour,
    // a = accumulated confidence); it is null before the first temporal frame. The slot named by
    // `last_history_write_slot()` is the one the next frame reads. `resolve_input_texture()` is the
    // graph target sampled by `ssr.resolve`: the temporal accumulator when accumulation is active,
    // otherwise the raw trace. Both pointers are owned by the pass/graph and only valid until the
    // graph or pass is rebuilt.
    [[nodiscard]] const rhi::Texture* history_texture(u32 slot) const;
    // The fresh half-resolution trace target (`rgba` = reflection, `a` = hit confidence). Unlike
    // `resolve_input_texture()` this is the trace output even when temporal accumulation rewrites
    // the resolve input, so diagnostics can read the real stochastic sample.
    [[nodiscard]] const rhi::Texture* trace_texture() const { return trace_texture_; }
    // Half-resolution classification target written by the opt-in cone path (r = SsrTileClass,
    // 0/1/255 byte values for sky/planar/complex). Null on the default path.
    [[nodiscard]] const rhi::Texture* classification_texture() const { return class_texture_; }
    [[nodiscard]] const rhi::Texture* resolve_input_texture() const { return resolve_input_texture_; }
    [[nodiscard]] u32 last_history_read_slot() const { return last_history_read_slot_; }
    [[nodiscard]] u32 last_history_write_slot() const { return last_history_write_slot_; }
    // True when the last recorded frame discarded history (first frame, resize/scale change,
    // camera cut or request_reset()). Only meaningful while temporal accumulation is active.
    [[nodiscard]] bool last_frame_reset() const { return frame_reset_; }
    // True when the last trace kept binding 7 on the Hi-Z path (`params5.x = 1`), false when the
    // per-frame gate forced the linear march.
    [[nodiscard]] bool last_trace_hzb_active() const { return last_trace_hzb_active_; }
    // Deterministic R2 sub-pixel offset (half-resolution texels, [-0.5, 0.5]) the last trace put
    // into `params4.xy`. Zero while temporal accumulation is inactive. A readback replays the CPU
    // trace at the same starting UV by adding `2 * jitter` full-resolution texels.
    [[nodiscard]] Vec2 last_trace_jitter() const { return last_trace_jitter_; }

private:
    static constexpr u32 kRing = kSsrHistoryRing;

    struct Params;
    struct ResolveParams;
    struct TemporalParams;

    void record_trace(rhi::CommandList& commands, u64 frame_index);
    void record_temporal(rhi::CommandList& commands, u64 frame_index);
    void record_resolve(rhi::CommandList& commands, u64 frame_index);
    [[nodiscard]] bool create_history_textures(rhi::Device& device, u32 half_width, u32 half_height);
    void destroy_history();

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> trace_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> temporal_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> resolve_layout_;
    std::unique_ptr<rhi::Pipeline> trace_pipeline_;
    std::unique_ptr<rhi::Pipeline> temporal_pipeline_;
    std::unique_ptr<rhi::Pipeline> resolve_pipeline_;
    std::unique_ptr<rhi::Sampler> point_sampler_;
    std::unique_ptr<rhi::Sampler> linear_sampler_;
    std::unique_ptr<rhi::Sampler> cube_sampler_;
    // 1x1 cube bound when the caller has no IBL fallback. `has_fallback == 0` means it is never
    // sampled.
    std::unique_ptr<rhi::Texture> empty_cube_;
    // 2 x f32 (min = 1, max = 0) bound at the HZB storage-buffer slot when no pyramid is supplied.
    // Vulkan requires every statically used binding to be valid even though the shader takes the
    // linear path; `has_hzb_ == false` means this buffer is never read.
    std::unique_ptr<rhi::Buffer> empty_hzb_;
    // 1x1 placeholder for the classification storage image and velocity sampler. Both are
    // statically used bindings but only read/written on the opt-in cone path.
    std::unique_ptr<rhi::Texture> empty_class_;
    std::unique_ptr<rhi::Texture> empty_velocity_;

    std::array<std::shared_ptr<rhi::Buffer>, kRing> trace_params_{};
    std::array<std::shared_ptr<rhi::DescriptorSet>, kRing> trace_sets_{};
    std::array<std::shared_ptr<rhi::Buffer>, kRing> temporal_params_{};
    std::array<std::shared_ptr<rhi::DescriptorSet>, kRing> temporal_sets_{};
    std::array<std::shared_ptr<rhi::Buffer>, kRing> resolve_params_{};
    std::array<std::shared_ptr<rhi::DescriptorSet>, kRing> resolve_sets_{};
    // One half-resolution history texture per frame slot. The accumulator reads slot N and writes
    // slot (N + 1); there is no copy pass. A slot is reused `kRing` submissions later, and the
    // read/write transitions in record_temporal are explicit barriers rather than a reliance on
    // submission order.
    std::array<std::unique_ptr<rhi::Texture>, kRing> history_{};
    // Last recorded frame's ring mapping and gate state (see the accessors above).
    const rhi::Texture* trace_texture_ = nullptr;
    const rhi::Texture* class_texture_ = nullptr;
    const rhi::Texture* resolve_input_texture_ = nullptr;
    u32 last_history_read_slot_ = 0;
    u32 last_history_write_slot_ = 0;
    bool last_trace_hzb_active_ = false;
    Vec2 last_trace_jitter_{};

    ScreenSpaceView view_{};
    ScreenSpaceView previous_view_{};
    SsrSettings settings_{};
    bool has_normals_ = false;
    bool has_material_ = false;
    bool has_fallback_ = false;
    bool has_velocity_ = false;
    bool has_hzb_ = false;
    bool cone_active_ = false;
    const rhi::Buffer* hzb_buffer_ = nullptr;
    std::function<const rhi::Buffer*(u64)> hzb_frame_buffer_;
    std::function<bool(u64)> hzb_frame_ready_;
    SsrHzbLayout hzb_layout_{};
    bool normals_encoded_ = false;
    bool temporal_active_ = false;
    bool first_frame_ = true;
    bool reset_pending_ = true;
    bool frame_reset_ = true;
    f32 fallback_max_lod_ = 8.0f;
    u32 width_ = 1;
    u32 height_ = 1;
    u32 history_width_ = 0;
    u32 history_height_ = 0;
    u32 temporal_sample_index_ = 0;
};

// Full-resolution composite of AO and SSR into a new HDR target. Used by the forward path until
// R1's deferred lighting consumes the AO/reflection targets directly.
class ScreenSpaceComposite {
public:
    ScreenSpaceComposite();
    ~ScreenSpaceComposite();

    ScreenSpaceComposite(const ScreenSpaceComposite&) = delete;
    ScreenSpaceComposite& operator=(const ScreenSpaceComposite&) = delete;
    ScreenSpaceComposite(ScreenSpaceComposite&&) = delete;
    ScreenSpaceComposite& operator=(ScreenSpaceComposite&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                              const std::filesystem::path& fragment_shader);
    void destroy();
    [[nodiscard]] bool valid() const;

    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph,
                                             const ScreenSpaceCompositeInputs& inputs,
                                             const ScreenSpaceView& view,
                                             const ScreenSpaceCompositeSettings& settings);
    void set_view(const ScreenSpaceView& view) { view_ = view; }

private:
    static constexpr u32 kRing = 3;

    struct Params;

    void record(rhi::CommandList& commands, u64 frame_index);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::Sampler> point_sampler_;
    std::unique_ptr<rhi::Sampler> linear_sampler_;
    std::unique_ptr<rhi::Texture> white_ao_;
    std::unique_ptr<rhi::Texture> empty_reflection_;

    std::array<std::shared_ptr<rhi::Buffer>, kRing> params_{};
    std::array<std::shared_ptr<rhi::DescriptorSet>, kRing> sets_{};
    ScreenSpaceView view_{};
    f32 ao_strength_ = 1.0f;
    f32 reflection_strength_ = 0.0f;
    f32 max_roughness_ = 0.7f;
    f32 material_roughness_ = 0.22f;
    f32 reflection_f0_ = 0.04f;
    bool has_ao_ = false;
    bool has_reflection_ = false;
    bool has_normals_ = false;
    bool has_material_ = false;
    u32 width_ = 1;
    u32 height_ = 1;
};

} // namespace whale::renderer
