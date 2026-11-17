#pragma once

#include "whale/math/Vec.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/rhi/Device.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace whale::renderer {

// Glint L1: a uniform diffuse probe volume with octahedral irradiance and depth moments.
//
// The module is written from the DDGI concept (probe grid, octahedral irradiance, depth moments,
// Chebyshev visibility, hysteresis, relocation) and the public behavior notes in
// docs/design/glint-probes-notes.md. No engine source is copied.
//
// Conventions
// -----------
// * Probes sit at cell centres: origin + (coord + 0.5) * spacing.
// * Irradiance is stored per probe in an octahedral map with `kIrradianceTexels^2` texels and a
// one-texel replication border. A texel stores E/pi, the cosine-weighted average incoming
// radiance for that direction. This is the same quantity the R1 IBL irradiance cube stores
// (`ibl_irradiance.frag`), so probe ambient and IBL ambient are directly interchangeable:
// a Lambertian surface reflects `albedo * kD * E/pi * ao` in both paths.
// * Depth moments are stored per probe in an octahedral map with `kDepthTexels^2` texels:
// r = E[distance], g = E[distance^2]. A shader turns them into a Chebyshev visibility bound.
// The alpha channel is the per-probe validity flag (1 once traced).
// * Octahedral encode/decode matches shaders/glsl/include/octahedral.glsl.
inline constexpr u32 kGlintIrradianceTexels = 8;
inline constexpr u32 kGlintDepthTexels = 8;
inline constexpr u32 kGlintBorderTexels = 1;
inline constexpr u32 kGlintIrradianceStride = kGlintIrradianceTexels + 2 * kGlintBorderTexels;
inline constexpr u32 kGlintDepthStride = kGlintDepthTexels + 2 * kGlintBorderTexels;
inline constexpr u32 kGlintMaxRays = 256;
inline constexpr u32 kGlintMaxProbes = 65536;
// The atlas is laid out independently of the grid: probes map to atlas tiles row-major with this
// many tiles per row, keeping both atlas dimensions under the 4096 minimum guarantee.
inline constexpr u32 kGlintAtlasTilesX = 64;
// --glint-intensity sanity bounds. The probe field is calibrated so 1.0 is the physically
// correct replacement for the IBL diffuse term; the range allows deliberate art direction
// without letting a typo blow out the frame.
inline constexpr f32 kGlintMinIntensity = 0.0f;
inline constexpr f32 kGlintMaxIntensity = 4.0f;
inline constexpr f32 kGlintDefaultIntensity = 1.0f;
// Firefly clamp for traced radiance. The sky cube contains the analytic sun disk (a few
// thousand times the sky radiance inside a ~0.5 degree cone); a single ray landing in it would
// otherwise dominate a probe texel. The clamp is far above any diffuse courtyard radiance.
inline constexpr f32 kGlintMaxRayRadiance = 32.0f;

// P1 quality-lane flags. The bits travel in GlintGpuVolume::quality.x so the shaders can select
// the quality path without a second uniform block. All bits are zero for `--glint` alone, which
// keeps the R12 output byte-identical.
inline constexpr u32 kGlintQualityClamp = 1u << 0u;     // neighbour min/max temporal clamp
inline constexpr u32 kGlintQualityAdaptive = 1u << 1u;  // variance/coverage ray budget
inline constexpr u32 kGlintQualityConfidence = 1u << 2u; // confidence-weighted IBL blend
inline constexpr u32 kGlintQualityDenoise = 1u << 3u;    // L2 temporal + bilateral denoise
inline constexpr u32 kGlintQualityHzb = 1u << 4u;        // HZB reflection traversal
inline constexpr u32 kGlintQualityDebug = 1u << 5u;      // quality debug view
inline constexpr u32 kGlintQualityDiffuse = 1u << 6u;    // L2 diffuse injection
// Second-bounce radiosity (--glint-bounce2). Adds a second light generation to the surface cache
// so bounce light can travel one extra hop within a frame instead of only converging across
// frames. Off by default; the flag-off path is byte-identical because the extra buffer is never
// bound and the shader's total-indirect function returns the single generation.
inline constexpr u32 kGlintQualityBounce2 = 1u << 7u;
// Near-field tap depth rejection (GlintNearField stage 3, --glint-near-field-depth). Reported in
// GlintGpuSurfaceParams::counts[3] of the surface-cache params, above kGlintQualityMask because the
// mask is the shared volume's quality word (bits 0-7) and bits 8-9 are the denoise radius.
inline constexpr u32 kGlintQualityNearFieldDepth = 1u << 10u;
inline constexpr u32 kGlintQualityMask = 0xFFu;

// Neighbour clamp: the bounds are computed from a snapshot of the previous frame's atlas in a
// separate pass, so the update dispatch never reads a tile another group is writing (the R12
// cross-group race). The bounds are expanded by this fraction to avoid clipping genuine change.
inline constexpr f32 kGlintClampExpand = 0.05f;
// Adaptive ray budget is a fraction of `--glint-rays` in [0.5, 1.0], driven by the previous
// frame's per-probe luminance variance and valid coverage. The budget therefore never exceeds
// the fixed R12 ray count.
inline constexpr f32 kGlintAdaptiveMinScale = 0.5f;

// HZB traversal limits. Level 0 is the full-resolution depth pyramid; the traversal may descend
// one level per iteration and advances one cell per step.
inline constexpr u32 kGlintHzbMaxLevels = 16;
inline constexpr u32 kGlintHzbMaxSteps = 256;
// Relative NDC-depth thickness of a screen-space hit, matching the L2b trace contract.
inline constexpr f32 kGlintHzbThickness = 0.02f;

// Smoothstep fade distance at the probe volume faces, in normalised volume units. The bottom
// face is the ground plane and is intentionally not faded.
inline constexpr f32 kGlintEdgeFade = 0.04f;

// ---------------------------------------------------------------------------------------------
// World-scale selection (--glint-world)
// ---------------------------------------------------------------------------------------------
//
// The fixed R12 volume is a courtyard-sized box. The world mode makes the same dense probe grid
// follow the camera by snapping its x/z origin in whole probe cells. A probe cell keeps its atlas
// tile while it stays inside the volume: tile(probe) = (cell + rotation) mod dims, where the
// rotation is the camera anchor modulo the grid. Moving the volume by one cell therefore rotates
// the tile mapping instead of moving the atlas, so retained probes keep their history. The one
// cell that enters on the leading face reuses the tile of the cell that left on the trailing face;
// both sit in the faded boundary band (kGlintEdgeFade), and the entering tile is invalidated by
// its cell tag (see GlintProbeState::normal[3] in world mode). The deferred sampler does not read
// the tag itself, so that slot can show the previous cell's irradiance for one scheduling cycle
// before the entering probe is traced; the boundary fade is what hides it.
inline constexpr f32 kGlintWorldDefaultRadius = 16.0f;
// Keep the volume while the camera stays within this fraction of the radius. Snapping only
// outside the core gives a wide hysteresis band, so a camera hovering at a snap boundary does not
// oscillate.
inline constexpr f32 kGlintWorldDefaultCore = 0.6f;
// Fraction of the volume radius between snaps. Quantised to whole probe cells by the selector.
inline constexpr f32 kGlintWorldDefaultSnap = 0.5f;
inline constexpr u32 kGlintWorldMaxBudget = 2048;
// Far-field fallback: sky ambient plus a coarse sun term, weighted by this coarse visibility.
inline constexpr f32 kGlintFarSunVisibility = 0.25f;
inline constexpr f32 kGlintWorldDefaultFarWeight = 0.5f;
inline constexpr f32 kGlintWorldDefaultMaxHistory = 0.95f;
// Temporal rejection: a relative change above this ratio takes at least the rejection alpha.
inline constexpr f32 kGlintWorldRejectRatio = 0.5f;
inline constexpr f32 kGlintWorldRejectAlpha = 0.75f;

// Result of glint_world_select(). `origin` is the snapped volume origin, `rotation` is the atlas
// tile rotation (anchor cell modulo dims) and `generation` increments on every snap.
struct GlintWorldSelection {
    Vec3 origin{};
    Vec3 center{};
    std::array<u32, 3> rotation{0u, 0u, 0u};
 // Integer anchor in snap steps from the authored centre. x/z are used; y is always 0.
    std::array<i64, 3> anchor{0, 0, 0};
    u32 generation = 0;
    bool moved = false;
    bool active = false;
};

// Sum of trilinear * Chebyshev visibility at which the probe field is trusted completely. The
// normal weight and the crush are excluded: they shape the average, they do not signal whether
// the probes have data for this point.
inline constexpr f32 kGlintFullSupport = 0.4f;

struct GlintVolume {
    Vec3 origin{-21.0f, 0.0f, -21.0f};
    Vec3 extent{42.0f, 9.0f, 42.0f};
    std::array<u32, 3> dims{32, 16, 32};
    u32 rays = 64;
 // Probes traced per frame. The grid refreshes over ceil(probe_count / update_budget) frames.
    u32 update_budget = 256;
    u32 seed = 0x9E3779B9u;
    f32 intensity = kGlintDefaultIntensity;
 // Retained fraction of the previous estimate. Combined with the per-probe age in the update
 // shader; 0 makes every trace replace the history.
    f32 hysteresis = 0.94f;
    f32 max_distance = 40.0f;
 // Relocation starts when the mean hit distance is below this fraction of the smallest spacing.
    f32 relocation_threshold = 0.6f;
 // Relative bias applied to the Chebyshev distance test (fraction of the probe distance).
    f32 depth_bias = 0.02f;
 // Upper bound on single-ray radiance written by the trace pass (firefly clamp).
    f32 max_ray_radiance = kGlintMaxRayRadiance;
 // Neighbour min/max clamp tightness: the fraction of the previous-frame bound span added as
 // slack. 0 clamps to the exact min/max, 1 allows a full span of overshoot. Default is the R12
 // kGlintClampExpand so `--glint-quality` keeps its previous output.
    f32 clamp_expand = kGlintClampExpand;
 // P1 quality bits (kGlintQuality*). Zero keeps the R12 behavior exactly.
    u32 quality = 0;
 // World-scale selection (--glint-world). Disabled keeps the fixed R12 volume and therefore the
 // exact R12 output; every world term below is gated by this flag.
    bool world = false;
    f32 world_radius = kGlintWorldDefaultRadius;
    f32 world_core = kGlintWorldDefaultCore;
    f32 world_snap = kGlintWorldDefaultSnap;
 // Weight of the coarse far-field replacement outside the local volume, 0..1.
    f32 far_field_weight = kGlintWorldDefaultFarWeight;
 // Upper bound on the retained history weight (1 - alpha) in the world path.
    f32 temporal_max_history = kGlintWorldDefaultMaxHistory;

    [[nodiscard]] bool valid() const;
    [[nodiscard]] Vec3 spacing() const;
    [[nodiscard]] u32 probe_count() const;
    [[nodiscard]] u32 index(u32 x, u32 y, u32 z) const;
    [[nodiscard]] Vec3 position(u32 index) const;
    [[nodiscard]] u32 atlas_tiles_x() const {
        return std::min(kGlintAtlasTilesX, std::max(probe_count(), 1u));
    }
    [[nodiscard]] u32 atlas_tiles_y() const {
        return (probe_count() + atlas_tiles_x() - 1) / atlas_tiles_x();
    }
    [[nodiscard]] u32 irradiance_width() const { return atlas_tiles_x() * kGlintIrradianceStride; }
    [[nodiscard]] u32 irradiance_height() const { return atlas_tiles_y() * kGlintIrradianceStride; }
    [[nodiscard]] u32 depth_width() const { return atlas_tiles_x() * kGlintDepthStride; }
    [[nodiscard]] u32 depth_height() const { return atlas_tiles_y() * kGlintDepthStride; }
};

// A box proxy for probe ray tracing. The courtyard is a set of boxes; the fallback path uses the
// same data on the CPU for reference tests.
struct GlintBox {
    Vec3 min;
    Vec3 max;
    Vec3 albedo{0.55f, 0.55f, 0.55f};
    f32 emissive = 0.0f;
};

struct GlintSun {
    Vec3 direction{0.35f, 0.82f, 0.45f}; // surface-to-sun
    Vec3 color{2.6f, 2.45f, 2.2f};
    Vec3 ambient{0.16f, 0.19f, 0.24f};
};

// Deterministic camera-relative selection. Only x/z move; y keeps the authored ground alignment.
// The anchor is an integer number of snap steps from the authored volume centre. The anchor is
// only recomputed when the camera leaves the core, so the result is stable under jitter and does
// not depend on frame timing.
[[nodiscard]] GlintWorldSelection glint_world_select(const GlintVolume& base, f32 radius,
                                                     f32 core_fraction, f32 snap_fraction,
                                                     const Vec3& camera,
                                                     const GlintWorldSelection& previous);
// The volume a selection describes: x/z extent 2*radius, authored y and dims.
[[nodiscard]] GlintVolume glint_world_volume(const GlintVolume& base,
                                             const GlintWorldSelection& selection, f32 radius);
// Resident atlas slot of a local probe: (local + rotation) mod dims. With an inactive selection
// this is the identity, which is the fixed path.
[[nodiscard]] u32 glint_world_slot(const GlintVolume& volume,
                                   const GlintWorldSelection& selection, u32 local);
// World position of a local probe under a selection (cell centres, no relocation offset).
[[nodiscard]] Vec3 glint_world_probe_position(const GlintVolume& volume,
                                              const GlintWorldSelection& selection, u32 local);
// Hard per-frame update schedule. At most `budget` entries are written. Without `last_traced` the
// contract is the legacy one: half of the budget is reserved for the nearest probes to the camera
// (deterministic, distance then index); the rest is a round-robin block over the grid so no probe
// starves. With `last_traced` (one entry per probe, the frame the probe was last scheduled,
// `kGlintProbeNeverTraced` for never-traced) the schedule is staleness-priority driven instead:
// never-traced probes take bucket 0 first, then probes ascend a log2 staleness histogram —
// staleness divided by a camera-proximity ring so near probes age into importance faster — and
// each bucket is walked with a per-frame rotation so membership inside a bucket stays fair. The
// rotation is deterministic in (frame_index, index). Returns the number written.
inline constexpr u32 kGlintProbeNeverTraced = 0xFFFFFFFFu;
[[nodiscard]] u32 glint_world_schedule(const GlintVolume& volume,
                                       const GlintWorldSelection& selection, const Vec3& camera,
                                       u32 budget, u64 frame_index, std::span<u32> out,
                                       std::span<const u32> last_traced = {});

// Far-field sun lobe. `glint_far_field_irradiance` returns the E/pi term a Lambertian
// surface facing `direction` receives; `glint_far_field_radiance` returns the trace-miss
// radiance (3/2 * the irradiance term) whose cosine-weighted probe average matches it.
// Both are coarse approximations, not a sun-disc convolution.
[[nodiscard]] Vec3 glint_far_field_irradiance(const GlintSun& sun, const Vec3& direction,
                                              f32 weight);
[[nodiscard]] Vec3 glint_far_field_radiance(const GlintSun& sun, const Vec3& direction,
                                            f32 weight);
// Distance at which a ray leaves the local probe volume. Returns max_distance for a ray that
// starts outside or travels parallel to a face.
[[nodiscard]] f32 glint_volume_exit_distance(const GlintVolume& volume, const Vec3& origin,
                                             const Vec3& direction, f32 max_distance);
// Temporal alpha for the world path. `history_weight = 1 - alpha` is bounded by max_history,
// resident changes reset history, and a large relative change rejects stale history.
[[nodiscard]] f32 glint_world_temporal_alpha(f32 base_hysteresis, f32 age, f32 previous,
                                             f32 current, bool resident_changed,
                                             f32 max_history);

// ---------------------------------------------------------------------------------------------
// CPU reference math. These functions mirror shaders/glsl/include/glint.glsl and the two compute
// shaders statement for statement, so the GPU tests can compare against a device-independent
// implementation.
// ---------------------------------------------------------------------------------------------

[[nodiscard]] Vec2 glint_octahedral_encode(const Vec3& direction);
[[nodiscard]] Vec3 glint_octahedral_decode(const Vec2& octahedral);
// Centre direction of an octahedral texel, `texels x texels` over the full sphere.
[[nodiscard]] Vec3 glint_octahedral_texel_direction(u32 x, u32 y, u32 texels);
// (x, y) of the nearest texel for a direction.
struct GlintTexelCoord {
    u32 x = 0;
    u32 y = 0;
};
[[nodiscard]] GlintTexelCoord glint_octahedral_texel(const Vec3& direction, u32 texels);
// Solid angle of one texel when the sphere is split evenly: 4*pi / texels^2.
[[nodiscard]] f32 glint_octahedral_texel_solid_angle(u32 texels);

[[nodiscard]] u32 glint_hash_u32(u32 value);
[[nodiscard]] u32 glint_ray_seed(u32 probe_index, u32 ray_index, u32 frame_index, u32 seed);
// Uniform sphere direction from a Hammersley sequence rotated per probe/frame (deterministic).
[[nodiscard]] Vec3 glint_ray_direction(u32 probe_index, u32 ray_index, u32 frame_index, u32 seed);

[[nodiscard]] f32 glint_chebyshev_visibility(f32 mean, f32 mean_squared, f32 distance);
[[nodiscard]] f32 glint_probe_normal_weight(const Vec3& pixel_to_probe, const Vec3& normal);
[[nodiscard]] f32 glint_weight_crush(f32 weight);
// Adaptive temporal blend factor in [0, 1]: larger when the estimate moves more.
[[nodiscard]] f32 glint_hysteresis_alpha(f32 base_hysteresis, f32 previous, f32 current);
// One frame of relocation, clamped to half the smallest probe spacing.
[[nodiscard]] Vec3 glint_relocate_offset(const GlintVolume& volume, const Vec3& previous_offset,
                                         const Vec3& average_hit_normal, f32 mean_hit_distance,
                                         f32 backface_ratio);

// ---------------------------------------------------------------------------------------------
// P1 quality: neighbour clamp, adaptive ray budget, confidence
// ---------------------------------------------------------------------------------------------

// Bounds of one probe's 7-tile neighbourhood (its own octahedral tile plus the six axial
// neighbours), evaluated over a snapshot of the previous frame's atlas. A separate pass fills
// these records before the update dispatch, which is what removes the cross-group write race:
// the update reads only this record, never a tile another group may be writing.
struct GlintProbeBounds {
    Vec3 minimum{};
    Vec3 maximum{};
    f32 mean = 0.0f;
    f32 variance = 0.0f;
    f32 coverage = 0.0f;
    f32 confidence = 0.0f;
    f32 ray_scale = 1.0f;
    bool valid = false;
};

[[nodiscard]] GlintProbeBounds glint_compute_probe_bounds_cpu(
    const GlintVolume& volume, std::span<const Vec3> irradiance,
    std::span<const u8> probe_validity, u32 probe, const Vec3& camera_position);
// Clamp a blended texel to the expanded bounds. Non-finite values fall back to the previous
// value; the expansion is `kGlintClampExpand` of the bound span per channel.
[[nodiscard]] Vec3 glint_clamp_to_bounds_cpu(const Vec3& value, const GlintProbeBounds& bounds,
                                             f32 expand = kGlintClampExpand);
// --glint-clamp parser/validator: NaN maps to kGlintClampExpand, otherwise clamped to [0, 1].
[[nodiscard]] f32 glint_clamp_tightness(f32 expand);
// Adaptive ray count in [base * kGlintAdaptiveMinScale, base]. Higher variance, lower coverage
// and closer probes keep more rays. Deterministic and order-independent.
[[nodiscard]] u32 glint_adaptive_ray_budget_cpu(u32 base_rays, f32 variance, f32 mean,
                                                f32 coverage, f32 distance);
// Confidence of a depth-moment estimate from its relative variance. 1 for a flat moment
// distribution, falling towards 0 as the variance grows.
[[nodiscard]] f32 glint_probe_confidence_cpu(f32 variance, f32 mean);
// Quality-weighted probe interpolation weight. `quality` false returns the raw weight, which
// keeps the R12 blend exact.
[[nodiscard]] f32 glint_confidence_weight_cpu(f32 weight, f32 confidence, bool quality);

// ---------------------------------------------------------------------------------------------
// P1 quality: hierarchical-Z (HZB) screen traversal
// ---------------------------------------------------------------------------------------------
//
// Level 0 is the full-resolution depth image; each subsequent level stores the maximum NDC depth
// of a 2x2 block. The traversal is our own conservative screen-space DDA: while the ray depth is
// behind every surface in a cell it advances a whole cell and may coarsen; when it is in front it
// descends to a finer level and finally accepts a level-0 hit. This is the standard max-HZB
// contract described by Greene et al. (Hierarchical Z-Buffer Visibility, 1993) and Wyman (2016);
// no engine code was used.
struct GlintHzbLevel {
    u32 width = 0;
    u32 height = 0;
    u32 offset = 0; // first float in GlintHzb::data
};

struct GlintHzb {
    u32 width = 0;
    u32 height = 0;
    std::vector<GlintHzbLevel> levels;
    std::vector<f32> data;
};

[[nodiscard]] GlintHzb glint_hzb_build_cpu(u32 width, u32 height, std::span<const f32> depth);
// Traces a screen segment against the max pyramid. `start_depth`/`end_depth` are NDC depths.
// Returns true and the hit parameter in [0,1] when a cell contains a surface at or behind the
// ray. A miss returns false and t = 1.
[[nodiscard]] bool glint_hzb_traverse_cpu(const GlintHzb& hzb, Vec2 start_uv, Vec2 end_uv,
                                          f32 start_depth, f32 end_depth, f32 thickness,
                                          f32& out_t, u32& out_steps);
// Linear reference used by the traversal test.
[[nodiscard]] bool glint_screen_trace_bruteforce_cpu(std::span<const f32> depth, u32 width,
                                                     u32 height, Vec2 start_uv, Vec2 end_uv,
                                                     f32 start_depth, f32 end_depth, f32 thickness,
                                                     f32& out_t);

struct GlintRaySample {
    Vec3 direction;
    Vec3 radiance;
    f32 distance = 0.0f;
    bool hit = false;
    Vec3 hit_normal;
};

struct GlintProbeUpdate {
 // Row-major octahedral texels, `texels * texels`.
    std::array<Vec3, kGlintIrradianceTexels * kGlintIrradianceTexels> irradiance{};
    std::array<Vec2, kGlintDepthTexels * kGlintDepthTexels> moments{};
    Vec3 offset;
};

// Mirrors glint_probe_update.comp: tent-splat every ray into the octahedral maps, normalise the
// cosine weights, and blend with the previous texels using the adaptive hysteresis.
[[nodiscard]] GlintProbeUpdate glint_update_probe_cpu(
    const GlintVolume& volume, std::span<const GlintRaySample> rays,
    std::span<const Vec3> previous_irradiance, std::span<const Vec2> previous_moments,
    const Vec3& previous_offset, u32 frame_index);

// Constant ambient sky used by the synthetic scene tests; the shipping path samples the IBL cube.
[[nodiscard]] Vec3 glint_trace_radiance_cpu(const GlintBox& box, const Vec3& normal,
                                            const GlintSun& sun, const Vec3& albedo);
// CPU mirror of the trace shader's firefly clamp (`glint_clamp_ray_radiance(vec3, float)`).
[[nodiscard]] Vec3 glint_clamp_ray_radiance(const Vec3& radiance, f32 limit);
[[nodiscard]] bool glint_box_intersect(const GlintBox& box, const Vec3& origin, const Vec3& direction,
                                       f32 max_distance, f32& out_distance, Vec3& out_normal);
[[nodiscard]] bool glint_occluded(std::span<const GlintBox> boxes, const Vec3& origin,
                                  const Vec3& direction, f32 max_distance);

struct GlintFieldSample {
 // E/pi over the valid probes: the same units as the IBL irradiance cube. A Lambertian
 // surface reflects `albedo * kD * irradiance * ao` (times the intensity knob).
    Vec3 irradiance;
 // Sum of the crushed trilinear * normal * visibility weights. Diagnostic only; 0 means
 // "outside the volume / no valid probe" and the caller must use the IBL fallback.
    f32 weight = 0.0f;
 // Fraction of the 8-corner trilinear stencil backed by a traced probe (0..1).
    f32 valid_fraction = 0.0f;
 // Fade near the side/top faces of the volume, in [0, 1].
    f32 edge_fade = 0.0f;
 // saturate(visibility_support / kGlintFullSupport): 1 when the Chebyshev test does not
 // reject the interpolation stencil.
    f32 confidence = 0.0f;
 // Product of the three terms above. This is the blend factor used by deferred lighting:
 // `ambient = mix(ibl_diffuse, probe_diffuse, coverage)`. Exactly 0 means "IBL only".
    f32 coverage = 0.0f;
    u32 probes_used = 0;
};

// --glint-intensity sanity clamp. NaN maps to the default; out-of-range values are clamped.
[[nodiscard]] f32 glint_clamp_intensity(f32 intensity);
[[nodiscard]] f32 glint_clamp_ray_radiance(f32 max_radiance);

// Trilinear probe interpolation with per-probe Chebyshev visibility. `irradiance` and `moments`
// are flat per-probe texel arrays (`probe * texels * texels + y * texels + x`). `probe_validity`
// is optional per-probe 0/1 flags; an empty span means every probe is valid (the GPU path reads
// the depth-atlas alpha instead). `probe_stale` is optional per-probe 0/1 flags where nonzero
// means the probe's resident cell tag no longer matches the current grid cell; such probes are
// skipped before they contribute, exactly like the shader's world-mode tag check. An
// out-of-range probe against a non-empty `probe_stale` span is treated as stale.
[[nodiscard]] GlintFieldSample glint_sample_field_cpu(
    const GlintVolume& volume, const Vec3& position, const Vec3& normal,
    std::span<const Vec3> irradiance, std::span<const Vec2> moments,
    std::span<const Vec3> probe_offsets = {}, std::span<const u8> probe_validity = {},
    std::span<const u8> probe_stale = {}, f32 stochastic_random = -1.0f);


// eight trilinear corners chosen by CDF over the eight weights. Opt-in only;
// the default sample() path keeps the full eight-corner trilinear filter.
struct GlintStochasticCorner {
    u32 x = 0;
    u32 y = 0;
    u32 z = 0;
};
[[nodiscard]] GlintStochasticCorner glint_stochastic_trilinear_corner(f32 tx, f32 ty, f32 tz,
                                                                     f32 random) noexcept;

// 2-sample stochastic variant: one blue-noise scalar produces
// two corners via (r+0)/2 and (r+1)/2, each weighted 0.5. Returns both corners
// so callers can average two field samples; `random` is clamped to [0,1).
// read-only from (VOLUME_DOWNSAMPLE_FACTOR == 2).
struct GlintStochasticCornerPair {
    GlintStochasticCorner first{};
    GlintStochasticCorner second{};
};
[[nodiscard]] GlintStochasticCornerPair glint_two_stochastic_corners(f32 tx, f32 ty, f32 tz,
                                                                        f32 random) noexcept;

// Hammersley16 / R2Sequence: deterministic low-discrepancy
// 2D sample sequences used for temporal probe jitter. Both return points in
// [0,1)^2. `random` is the UE2 uint2 scramble (x,y), default 0.

// with std::bit_cast/reverse-bit helpers, no the reference shader code copied.
[[nodiscard]] Vec2 glint_hammersley16(u32 index, u32 num_samples, u32 scramble_x,
                                          u32 scramble_y) noexcept;
[[nodiscard]] Vec2 glint_r2_sequence(u32 index) noexcept;

// `Rand3DPCG16`: stateless 3D hash with a simple MAD Feistel
// permutation, returning 16 well-shuffled bits per component.

[[nodiscard]] Vec3 glint_rand3d_pcg16(i32 x, i32 y, i32 z) noexcept;

// stateless per-dimension

// tile coordinate, dimension, bounce and frame. Returns three floats in [0,1).
[[nodiscard]] Vec3 glint_path_random16(u32 tile_x, u32 tile_y, u32 dimension,
                                           u32 frame_index, u32 bounce_index,
                                           u32 max_bounces) noexcept;

// `GetSpecularLobeHalfAngle`, from Moving
// Frostbite to PBR 3.0): the half-angle in radians of the specular lobe that
// preserves 75% of the energy — atan(3 * roughness^2). Monotonic in [0, atan(3)].
[[nodiscard]] f32 glint_specular_lobe_half_angle(f32 roughness) noexcept;

// `GetSpecularDominantDirFactor`, Moving
// Frostbite to PBR 3.0): the lerp weight toward the normal for the dominant
// direction of a GGX lobe. S = saturate(1 - roughness); result = S * (sqrt(S) + roughness).
[[nodiscard]] f32 glint_specular_dominant_dir_factor(f32 roughness) noexcept;

// `AVBOITWeightedBlendedWeight`, McGuire & Bavoil 2013):
// w(z) = max(pow(max(z / depth_start, 1), -exponent), 1/255). Monotonically
// decreasing with distance, clamped for R11G11B10 accumulation precision.
// `depth_start <= 0` or non-finite inputs return 1 (disabled).
[[nodiscard]] f32 glint_weighted_blended_weight(f32 depth, f32 depth_start,
                                                   f32 exponent) noexcept;


// divided by sqrt(update_speed) in [0.5, 8] and halved while editing. Faster
// updates therefore converge sooner and respond quicker.
[[nodiscard]] u32 glint_probe_max_frames(u32 base, f32 update_speed, bool editing) noexcept;


// cosine-weighted hemisphere map. Given a unit direction returns (u,v) in
// [0,1)^2 where u = phi/(2pi), v = cos(theta)^2 — the coordinates reads
// back from an SH/Radiosity probe. Degenerate directions map to (0,0).
// read-only from; in C++.
[[nodiscard]] Vec2 glint_cosine_sample_inverse(const Vec3& direction) noexcept;

// `SampleRadianceCacheProbeWithParallaxCorrection` (simple sphere variant):
// reprojects a world-space direction through a sphere around the probe and
// returns the attenuation correction factor. `radius <= 0` disables parallax
// (identity), keeping the non-parallax path exact.
// read-only from; formula
// here, no shader code copied.
struct GlintParallaxResult {
    Vec3 direction{};
    f32 correction = 1.0f;
    bool hit = false;
};
[[nodiscard]] GlintParallaxResult glint_sphere_parallax(const Vec3& sample_position,
                                                           const Vec3& world_direction,
                                                           const Vec3& probe_position,
                                                           f32 radius) noexcept;

// Radiometric contract of the deferred ambient term. Returns the diffuse ambient and the
// coverage used. `ibl_diffuse` and `probe_diffuse` are both `albedo * kD * E/pi * ao`; the
// probe term REPLACES the IBL term and is never added on top of it. When `enabled` is false,
// `coverage` is 0 or the probe term is not finite, the result is exactly `ibl_diffuse`.
struct GlintAmbientBlend {
    Vec3 diffuse;
    f32 coverage = 0.0f;
};
[[nodiscard]] GlintAmbientBlend glint_blend_diffuse_ambient(bool enabled, f32 intensity,
                                                           const Vec3& probe_irradiance,
                                                           f32 coverage,
                                                           const Vec3& ibl_diffuse,
                                                           const Vec3& albedo, const Vec3& kd,
                                                           f32 ao);

// World-scale ambient: the near result plus the coarse far-field sun lobe outside the probe
// coverage. Off, weight 0, or coverage 1 returns `near_blend` unchanged (bit-identical).
[[nodiscard]] GlintAmbientBlend glint_blend_world_ambient(bool enabled,
                                                          const GlintAmbientBlend& near_blend,
                                                          const GlintSun& sun,
                                                          const Vec3& normal, f32 far_weight,
                                                          const Vec3& albedo, const Vec3& kd,
                                                          f32 ao);

// GPU-facing std140 block. The layout is part of the shader contract in glint.glsl.
struct GlintGpuVolume {
    f32 origin[4]{};
    f32 spacing[4]{};
    u32 dims[4]{};
    f32 params[4]{}; // intensity, hysteresis, max_distance, relocation_threshold
    u32 tracing[4]{}; // rays, seed, frame, enabled
    u32 atlas[4]{};   // irradiance texels, depth texels, atlas tiles x, atlas tiles y
    f32 sun_direction[4]{};
    f32 sun_color[4]{};
    f32 sky_ambient[4]{};
    u32 scene[4]{}; // box count, probe offset, probe budget, reserved
    f32 camera_position[4]{};
    f32 limits[4]{}; // max ray radiance, edge fade, full visibility support, reserved
    u32 quality[4]{}; // x kGlintQuality bits, y bounds generation, z debug mode, w reserved
 // World-scale selection block. world: x enabled, y far-field weight, z max retained history,
 // w coarse far sun visibility. residency: xyz atlas tile rotation, w snap generation.
    f32 world[4]{};
    u32 residency[4]{};
 // Signed x/z cell anchors biased by 2^20, so shaders can derive an absolute cell tag.
    u32 anchors[4]{};
};
static_assert(sizeof(GlintGpuVolume) == 256, "GlintGpuVolume must match the 256-byte std140 block");

// 48-byte box record. kind is 0 for a solid box, 1 for a two-sided/ground slab.
struct GlintGpuBox {
    f32 min[4]{};
    f32 max_emissive[4]{};
    f32 albedo[4]{};
};
static_assert(sizeof(GlintGpuBox) == 48, "GlintGpuBox must match the 48-byte storage record");

// 32-byte probe state record (relocation offset + oriented average hit normal).
struct GlintGpuProbeState {
    f32 offset[4]{}; // xyz offset, w = relocation blend
    f32 normal[4]{}; // xyz average hit normal, w = backface ratio (fixed) / resident cell tag (world)
};
static_assert(sizeof(GlintGpuProbeState) == 32, "GlintGpuProbeState must match 32 bytes");

// 48-byte ray record (radiance, hit, direction).
struct GlintGpuRay {
    f32 radiance[4]{};  // rgb radiance, w = distance
    f32 normal[4]{};    // xyz hit normal, w = 1 when hit
    f32 direction[4]{}; // xyz unit ray direction
};
static_assert(sizeof(GlintGpuRay) == 48, "GlintGpuRay must match 48 bytes");

// 48-byte neighbour-bounds record written by glint.probe_bounds before the update dispatch.
struct GlintGpuProbeBounds {
    f32 minimum[4]{}; // rgb min (previous-frame snapshot), w = mean luminance
    f32 maximum[4]{}; // rgb max, w = relative variance
    f32 stats[4]{};   // x ray budget, y coverage, z confidence, w valid (1)
};
static_assert(sizeof(GlintGpuProbeBounds) == 48, "GlintGpuProbeBounds must match 48 bytes");

// ---------------------------------------------------------------------------------------------
// GPU passes
// ---------------------------------------------------------------------------------------------
//
// Two compute passes update the field every frame:
// glint.probe_trace one workgroup per probe, 64 lanes trace `volume.rays` rays
// glint.probe_update one 8x8 group per probe fills irradiance + depth moments, applies
// hysteresis, and writes the relocation state for the next frame
// glint.probe_border replicates each probe tile's interior edge into its border texels
//
// Textures are owned by this pass (persistent history) and imported into the graph each frame so
// deferred.lighting can declare a ShaderRead edge.
class GlintPass {
public:
    static constexpr u32 kProbeStateSet = 0;
    static constexpr u32 kIblSet = 1;
    static constexpr u32 kIrradianceUpdateSet = 0;
    static constexpr u32 kUpdateOutputSet = 1;
    static constexpr u32 kProbeThreads = 64;
    static constexpr u32 kUpdateGroup = 8;

    GlintPass();
    ~GlintPass();

    GlintPass(const GlintPass&) = delete;
    GlintPass& operator=(const GlintPass&) = delete;
    GlintPass(GlintPass&&) = delete;
    GlintPass& operator=(GlintPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& trace_shader,
                              const std::filesystem::path& update_shader,
                              const std::filesystem::path& border_shader,
                              const std::filesystem::path& bounds_shader = {});
    void destroy();
    [[nodiscard]] bool valid() const;

 // Re-allocates the atlases when the volume or scene changes. Safe to call once per graph build.
    [[nodiscard]] bool configure(const GlintVolume& volume, std::span<const GlintBox> boxes,
                                 const GlintSun& sun);

 // Replaces the box proxy list after configure(). The probe field reads the box buffer on every
 // trace, so a content edit (the --lava emissive pulse) lands on the next update without
 // reconfiguration. Geometry changes are not supported: the probe schedule and world selection
 // were built for the configured boxes, and the box count must stay the same.
    [[nodiscard]] bool update_boxes(std::span<const GlintBox> boxes);

 // Uploads the per-frame view parameters into the ring buffer for the current frame slot.
 // With `volume.world` set, the x/z origin is advanced by the deterministic snap rule and the
 // per-frame update schedule is rebuilt before the block is uploaded.
    void update_frame(const GlintVolume& volume, const GlintSun& sun, u64 frame_index,
                      const Vec3& camera_position);
    [[nodiscard]] const GlintWorldSelection& world_selection() const { return world_selection_; }
    [[nodiscard]] u32 scheduled_probes() const { return schedule_count_; }
 // Test hook: shade sky misses and surface ambient from `GlintSun::ambient` instead of the
 // baked cube. Keeps the GPU/CPU reference comparison exact.
    void set_uniform_sky(bool enabled) { uniform_sky_ = enabled; }
 // Binds the baked irradiance cube used by ray misses and surface ambient.
    void set_ibl_texture(const rhi::Texture& irradiance_cube);
 // Records trace/update/border directly, bypassing the FrameGraph. Used by the GPU reference
 // tests; the frame path uses add_to_graph() so liveness and barriers are handled by the graph.
    void record_probe_passes(rhi::CommandList& commands);

 // Adds glint.probe_trace, glint.probe_update and glint.probe_border. `irradiance_cube` is the
 // baked IBL cube used for ray misses and surface ambient, and keeps the IBL bake live.
 // Returns true when the passes were added.
    [[nodiscard]] bool add_to_graph(FrameGraph& graph, TextureHandle irradiance_cube,
                                    TextureHandle& out_irradiance, TextureHandle& out_depth);

    [[nodiscard]] const rhi::Texture* irradiance_atlas() const { return irradiance_atlas_.get(); }
    [[nodiscard]] const rhi::Texture* depth_atlas() const { return depth_atlas_.get(); }
    [[nodiscard]] rhi::Texture* irradiance_atlas() { return irradiance_atlas_.get(); }
    [[nodiscard]] rhi::Texture* depth_atlas() { return depth_atlas_.get(); }
    [[nodiscard]] const rhi::Buffer* volume_buffer() const;
    [[nodiscard]] const rhi::Buffer* volume_buffer_for(u64 frame_index) const;
    [[nodiscard]] const rhi::Buffer* probe_state_buffer() const { return probe_state_.get(); }
    [[nodiscard]] const rhi::Buffer* probe_bounds_buffer() const { return probe_bounds_.get(); }
    [[nodiscard]] const GlintVolume& volume() const { return volume_; }
    [[nodiscard]] u32 box_count() const { return static_cast<u32>(box_records_.size()); }
    [[nodiscard]] bool enabled() const { return enabled_; }

private:
    struct FrameSlot {
        std::unique_ptr<rhi::Buffer> volume;
        std::unique_ptr<rhi::Buffer> schedule;
        std::unique_ptr<rhi::DescriptorSet> probe_state;
        std::unique_ptr<rhi::DescriptorSet> ibl;
        std::unique_ptr<rhi::DescriptorSet> update_output;
    };

    [[nodiscard]] bool create_atlases(u32 width, u32 height);
    [[nodiscard]] bool create_slots();
    void record_bounds(rhi::CommandList& commands);
    void record_trace(rhi::CommandList& commands);
    void record_update(rhi::CommandList& commands);
    void record_border(rhi::CommandList& commands);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> probe_state_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> ibl_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> update_output_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> bounds_input_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> bounds_atlas_layout_;
    std::unique_ptr<rhi::Sampler> point_sampler_;
    std::unique_ptr<rhi::Sampler> ibl_sampler_;
    std::unique_ptr<rhi::Pipeline> bounds_pipeline_;
    std::unique_ptr<rhi::Pipeline> trace_pipeline_;
    std::unique_ptr<rhi::Pipeline> update_pipeline_;
    std::unique_ptr<rhi::Pipeline> border_pipeline_;

    std::unique_ptr<rhi::Texture> irradiance_atlas_;
    std::unique_ptr<rhi::Texture> depth_atlas_;
    std::unique_ptr<rhi::Buffer> boxes_;
    std::unique_ptr<rhi::Buffer> rays_;
    std::unique_ptr<rhi::Buffer> probe_state_;
    std::unique_ptr<rhi::Buffer> probe_bounds_;
    std::vector<FrameSlot> slots_;
    struct BoundsSlot {
        std::unique_ptr<rhi::DescriptorSet> input;
        std::unique_ptr<rhi::DescriptorSet> atlas;
    };
    std::vector<BoundsSlot> bounds_slots_;

    GlintVolume volume_{};
    GlintSun sun_{};
    GlintWorldSelection world_selection_{};
    std::vector<u32> schedule_;
    u32 schedule_count_ = 0;
 // CPU shadow of each probe's last-scheduled frame, the staleness input of the priority
 // scheduler. Host-side bookkeeping only: the GPU probe_state keeps its own history for
 // hysteresis and this never reads back.
    std::vector<u32> probe_last_traced_;
    u32 world_generation_ = 0;
 // Geometry pinned at configure(). update_frame() may change world placement and
 // budgets, but not the ray stride, dims or probe count the buffers were sized for.
    u32 configured_rays_ = 0;
    u32 configured_probe_count_ = 0;
    u32 configured_budget_ = 0;
    std::array<u32, 3> configured_dims_{0u, 0u, 0u};
    std::vector<GlintBox> box_records_;
    u64 frame_index_ = 0;
    bool enabled_ = false;
    bool uniform_sky_ = false;
};

} // namespace whale::renderer
