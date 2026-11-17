#pragma once

#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/RenderScale.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <memory>
#include <span>

namespace whale::renderer::rivet {

// Temporal super resolution (Rivet) v1.
//
// The scene is rendered at `output / scale` with a Halton(2,3) sub-pixel jitter. This module
// keeps a persistent internal-resolution history, reprojects it with the velocity buffer (or
// the previous view-projection for static pixels), rejects disoccluded and luminance-changed
// history, clamps what remains to the current neighbourhood, rectifies the accumulated
// resampling blur, and reconstructs the output with a Lanczos-lite filter plus an
// energy-preserving sharpen.
//
// Everything in the first half of this header is a pure CPU reference. The GLSL passes mirror
// these functions, so the unit tests can pin the math without a Vulkan device. The reference
// implementation's observable behavior and citations live in docs/design/rivet-behavior-spec.md.

inline constexpr u32 kHistorySampleCap = 16;
inline constexpr u32 kMaxJitterSamples = 16;

// Bounded history weight. The blend is `mix(history, current, alpha)`, so `1 - alpha` is the
// fraction of the previous frame that survives. With the 16-sample cap and the 1/16 static
// floor, `alpha` is in [1/16, 1] and the history weight is in [0, 15/16]. A rejected pixel has
// alpha = 1 and therefore no history weight at all.
inline constexpr f32 kMinHistoryBlend = 1.0f / static_cast<f32>(kHistorySampleCap);
inline constexpr f32 kMaxHistoryWeight = 1.0f - kMinHistoryBlend;

// ---------------------------------------------------------------- jitter sequence

// Radical inverse in `base`. Deterministic for every index.
[[nodiscard]] f32 halton(u32 index, u32 base);

// Sub-pixel offset in internal pixels, centred on zero: [-0.5, 0.5). `frame_index` wraps at
// `sample_count` (8 or 16). Sample 0 is the first element of the sequence, not the origin.
[[nodiscard]] Vec2 jitter_offset(u32 frame_index, u32 sample_count = 8);

// ---------------------------------------------------------------- reprojection

struct Reprojection {
    Vec2 uv{};
    bool on_screen = false;
};

// Projects a top-down UV + device depth [0, 1] through the previous view-projection.
// `uv` uses the engine's top-down convention (NDC y is up, UV y points down).
[[nodiscard]] Reprojection project_previous_uv(const Mat4& previous_view_projection,
                                              const Mat4& inverse_current_view_projection,
                                              const Vec2& uv, f32 device_depth);

// Linearises a [0, 1] device depth with the same near/far convention as the scene.
// The epsilon floors mirror the resolve/upscale shaders exactly:
//   near >= 1e-4, far >= near + 1e-4, denominator >= 1e-5.
[[nodiscard]] f32 linearize_depth(f32 device_depth, f32 near_plane, f32 far_plane);

// World-space tolerance for one pixel at `linear_depth`, used by the disocclusion test:
// epsilon = 2 * tan_half_fov_y * depth / viewport_height * pixel_radius * 2.
[[nodiscard]] f32 depth_tolerance(f32 linear_depth, f32 tan_half_fov_y, u32 viewport_height,
                                  f32 pixel_radius = 3.0f);

// True when the previous surface is far enough from the current one to be a new surface.
// The floor on `epsilon` is 1e-5, matching rivet_resolve.frag's
// `max(depth_epsilon, 1.0e-5)` so the oracle and GPU disagree only on float rounding.
[[nodiscard]] bool is_disoccluded(f32 current_linear_depth, f32 previous_linear_depth,
                                  f32 epsilon);

// ---------------------------------------------------------------- colour analysis

[[nodiscard]] f32 luminance(const Vec3& color);

struct ClampBox {
    Vec3 minimum{};
    Vec3 maximum{};
};

// Variance clipping over the current 3x3 neighbourhood: mean +/- gamma * standard deviation.
// `gamma` rises with motion so fast edges keep more of the current frame.
[[nodiscard]] ClampBox neighbourhood_box(std::span<const Vec3> samples, f32 gamma);

// Closest point inside the box along the mean->history direction. Returns the original point
// when it is already inside.
[[nodiscard]] Vec3 clip_to_box(const ClampBox& box, const Vec3& history);
[[nodiscard]] bool box_contains(const ClampBox& box, const Vec3& color);

// Relative luminance difference, used as a shading-change rejection.
[[nodiscard]] bool is_luma_rejected(const Vec3& current, const Vec3& history, f32 threshold);

// High-pass restoration of the reprojected history: h + strength * (h - blur). Clamped at 0.
[[nodiscard]] Vec3 rectify_history(const Vec3& history, const Vec3& blurred, f32 strength);

// ---------------------------------------------------------------- temporal quality (v2)

// YCoCg (dominant-luma) transform. This is the orthonormal form used by the clamp:
//   Y  = (R + 2G + B) / 4
//   Co = (R - B) / 2
//   Cg = (-R + 2G - B) / 4
// Decode: R = Y + Co - Cg, G = Y + Cg, B = Y - Co - Cg.
// Chroma shares one scale, so a variance box is not stretched by a bright luma outlier.
[[nodiscard]] Vec3 encode_ycocg(const Vec3& rgb);
[[nodiscard]] Vec3 decode_ycocg(const Vec3& ycocg);

struct NeighbourhoodStats {
    Vec3 mean{};
    Vec3 deviation{};
    Vec3 minimum{};
    Vec3 maximum{};
};

// Mean, standard deviation and observed min/max over the supplied tap list.
[[nodiscard]] NeighbourhoodStats neighbourhood_stats(std::span<const Vec3> samples);

enum class ClampSpace : u32 {
    Rgb = 0,
    YCoCg = 1,
};

struct ClampSettings {
    ClampSpace space = ClampSpace::Rgb;
    u32 radius = 1;   // 1 => 3x3 (9 taps), 2 => 5x5 (25 taps). The caller supplies the taps.
    f32 gamma = 1.0f; // standard-deviation multiplier
    bool enabled = true;
};

// Variance clamp in `settings.space`. The box is mean +/- gamma*stddev intersected with the
// observed min/max so the history can never leave the neighbourhood. Returns `history`
// unchanged when disabled. `samples` holds (2*radius+1)^2 taps in row-major order.
[[nodiscard]] Vec3 clamp_history(std::span<const Vec3> samples, const Vec3& history,
                                 const ClampSettings& settings);

// Velocity buffer contract: Rg16Float, UV-space screen displacement for one frame
// (previous_uv = current_uv - velocity). At 1920 px, a 1 px/frame displacement
// (~5.2e-4 UV) has a half-float ULP of about 4.8e-7 UV (~0.001 px); only implausibly
// large values lose absolute precision, which the validator rejects.
struct VelocityValidation {
    Vec2 velocity{};         // finite, magnitude-clamped value safe to reproject with
    bool valid = true;       // false when the source was non-finite or out of budget
    bool corrected = false;  // the source value was non-finite or clamped
};

// Rejects NaN/Inf and clamps implausible screen-space displacement. `max_screen_fraction`
// is the largest accepted |velocity| as a fraction of the screen (0.25 = a quarter screen
// per frame). A rejected velocity must not be used for reprojection.
[[nodiscard]] VelocityValidation validate_velocity(const Vec2& velocity,
                                                   f32 max_screen_fraction = 0.25f);

struct DisocclusionInputs {
    bool reset = false;
    bool on_screen = true;
    bool velocity_rejected = false;
    bool depth_rejected = false;
    bool normal_rejected = false;
    bool cop_rejected = false; // packed candidate failed its normal/velocity guard
    bool cop_velocity_rejected = false; // the closest candidate's guide velocity disagreed
    bool cop_missing = false;  // COP found no previous candidate for a non-sky pixel
    bool luma_rejected = false;
};

struct HistoryConfidence {
    f32 value = 1.0f;             // 0 = untrusted, 0.5 = luma-only, 1 = fully trusted
    bool valid = false;           // the reprojected history may be blended
    bool use_spatial_fallback = false;
};

// Collapses the rejection signals into one confidence value for the blend and the debug view.
// Reset, off-screen, velocity, depth, normal and COP rejection invalidate the history; a
// luma-only rejection keeps half confidence (the surface is the same but its shading changed).
// A velocity rejection still reprojects on screen and therefore uses the spatial fallback;
// reset and genuinely off-screen reprojections do not.
[[nodiscard]] HistoryConfidence history_confidence(const DisocclusionInputs& inputs);

// 3x3 spatial estimate for an invalid history: (1 2 1 / 2 4 2 / 1 2 1) / 16, skipping taps
// whose relative luminance differs from the centre by more than `luma_threshold`. Returns the
// centre tap when every neighbour is rejected. Row-major, centre at index 4.
[[nodiscard]] Vec3 spatial_fallback_3x3(std::span<const Vec3, 9> taps,
                                        f32 luma_threshold = 0.25f);

// ---------------------------------------------------------------- closest-occluder packing (v3)

// One candidate from the reprojected previous-frame surface. The resolve gathers a row-major
// (2*radius+1)^2 neighbourhood around the reprojected UV. `velocity` is the current-frame
// velocity of the corresponding current pixel, used as a motion-consistency guide: a thin
// object and the background behind it move differently, so a background tap cannot stand in
// for the object's history (and vice versa).
struct OccluderSample {
    f32 linear_depth = 0.0f; // previous-frame linear depth; <= 0 means no surface
    Vec3 normal{};
    Vec2 uv{};               // previous-frame UV of this candidate
    Vec2 velocity{};         // current-frame UV-space velocity at this candidate's pixel
    bool has_normal = false;
};

struct OccluderSettings {
    u32 radius = 1;                 // 1 => 3x3, 2 => 5x5
    f32 normal_threshold = 0.9f;    // dot(n_cur, n_tap) at or above this is fully consistent
    f32 velocity_tolerance = 1.5f;  // pixels; a larger disagreement is a different surface
};

struct PackedOccluder {
    bool valid = false;
    f32 depth = 0.0f;            // closest candidate linear depth
    Vec3 normal{};
    Vec2 uv{};                   // previous-frame UV of the selected candidate
    Vec2 velocity{};
    f32 normal_weight = 0.0f;    // smooth 0 (inconsistent) .. 1 (consistent)
    f32 velocity_error = 0.0f;   // pixels between the candidate and the current velocity
    u32 index = 0;               // row-major tap index
    bool center = false;         // the selected candidate is the centre tap
    bool has_normal = false;
    bool consistent = false;     // normal and guide velocity both agree with the current pixel
};

// Packs the closest occluder from a reprojected depth/normal neighbourhood. Candidates are
// ranked by linear depth (nearest first); equal depths prefer the centre. A candidate is
// *consistent* when its previous normal agrees with the current normal and its guide velocity
// is within `velocity_tolerance` pixels. The closest consistent candidate wins, unless the
// centre candidate is also consistent and within 5% of that depth (then the centre keeps the
// sub-pixel reprojection). When none is consistent the closest candidate overall is returned
// so the caller's normal/velocity guard can reject it (conservative at silhouettes).
// This is the gather form of closest-occluder packing; the shaders sample the same neighbourhood.
[[nodiscard]] PackedOccluder pack_closest_occluder(std::span<const OccluderSample> samples,
                                                   const Vec3& current_normal,
                                                   const Vec2& current_velocity,
                                                   const Vec2& resolution,
                                                   const OccluderSettings& settings);

// ---------------------------------------------------------------- resolve (CPU oracle)

struct RivetSettings {
    bool enabled = false;
    // output / internal in [1, 4]. add_to_graph() calls resize() when this differs from the
    // current internal extent, so the setting is authoritative even if the host never calls
    // resize() itself.
    f32 upscale = 2.0f;
    f32 sharpness = 0.20f;     // 0..1, 3x3 unsharp strength
    u32 debug = 0;             // 0 off, 1 history, 2 rejection, 3 clamp, 4 confidence, 5 closest occluder
    f32 luma_rejection = 0.45f;
    // Standard-deviation multiplier for clamp_mode 1 (YCoCg). Mode 0 is the frozen v1 RGB box
    // with its own motion-driven 1 -> 2 gamma ramp and ignores this value; see
    // docs/rivet-temporal.md.
    f32 clamp_gamma = 1.0f;
    f32 rectification = 0.25f;
    f32 depth_reject_pixels = 3.0f;

    // v2 quality knobs. The defaults reproduce the v1 image exactly.
    u32 clamp_mode = 0;              // 0 legacy RGB variance, 1 YCoCg variance, 2 disabled
    u32 clamp_radius = 1;            // 1 => 3x3, 2 => 5x5 (modes 1 only)
    bool velocity_validation = true; // reject NaN/Inf/implausible velocity (v1 would smear)
    f32 max_velocity_screen = 0.25f; // largest accepted |velocity| as a screen fraction
    bool spatial_fallback = false;   // disoccluded pixels average the current 3x3

    // v3 closest-occluder packing (COP). Defaults off, so the v1/v2 resolve is unchanged.
    bool cop = false;                  // pack the closest previous depth/normal candidate
    u32 cop_radius = 1;                // 1 => 3x3, 2 => 5x5 previous-frame taps
    f32 cop_normal_threshold = 0.9f;   // previous/current normal agreement for a candidate
    f32 cop_velocity_tolerance = 1.5f; // pixels of guide-velocity disagreement

    // v4 quality ladder. The defaults keep the v1/v2/v3 image: a 9-tap Catmull-Rom history
    // fetch and the Lanczos-lite reconstruction. Performance trades both for bilinear taps,
    // Quality upgrades the reconstruction to a 4x4 Catmull-Rom kernel.
    u32 history_filter = 1;    // 0 bilinear (4 taps from the linear sampler), 1 Catmull-Rom (9)
    u32 reconstruction = 1;    // 0 bilinear (4 taps), 1 Lanczos-lite (dynamic 3x3..9x9), 2 Catmull-Rom (4x4)
};

// ---------------------------------------------------------------- quality ladder

// Three documented operating points. `relative_cost` is a tap-count index for the resolve plus
// reconstruction (the sharpen pass is counted at one extra 9-tap pass); it is a planning number,
// not a GPU measurement. See docs/rivet-temporal.md for the measured table.
enum class RivetQuality : u32 {
    Performance = 0,
    Balanced = 1,
    Quality = 2,
};

struct RivetQualityProfile {
    RivetQuality quality = RivetQuality::Balanced;
    RivetSettings settings{};
    f32 relative_cost = 1.0f;    // relative tap count vs. Performance
    u32 resolve_taps = 0;        // clamp + history fetch + rectification taps per pixel
    u32 reconstruction_taps = 0; // output-side taps per output pixel at 2x
};

[[nodiscard]] const char* quality_name(RivetQuality quality);
[[nodiscard]] RivetQualityProfile quality_profile(RivetQuality quality);

struct ResolveInputs {
    Vec3 current{};
    Vec3 history{};
    Vec3 history_blurred{};
    f32 history_sample_count = 0.0f;
    f32 motion_pixels = 0.0f;
    bool on_screen = true;
    bool reset = false;
    bool disoccluded = false;
    ClampBox box{};
    f32 luma_rejection = 0.45f;
    f32 rectification = 0.25f;

    // v2: when the history is rejected, use the spatial estimate instead of the current sample.
    Vec3 spatial_fallback{};
    bool spatial_fallback_valid = false;
    // v2: a velocity that failed validation invalidates the history even if depth matches.
    bool velocity_rejected = false;
    // v2: skip the box clamp (the caller already proved the history is in range).
    bool clamp_enabled = true;
    // v3: the packed closest candidate failed its normal or guide-velocity guard.
    bool cop_rejected = false;
    bool cop_velocity_rejected = false;
    // v3: COP was on screen but found no previous candidate. The shader treats this as a
    // disocclusion (`cop_missing_rejected`), not as a reason to trust the centre sample.
    bool cop_missing = false;
    // v3: the packed candidate came from a dilated (non-centre) tap. The shader skips both the
    // high-pass rectification and the variance clamp for it, because the current neighbourhood
    // is background-dominated and would pull a thin surface back towards the background.
    bool cop_dilated = false;
};

struct ResolveOutput {
    Vec3 color{};
    f32 alpha = 1.0f;
    f32 sample_count = 1.0f;
    bool rejected = false;
    bool clipped = false;
    f32 confidence = 1.0f; // 1 trusted, 0.5 luma-only, 0 invalidated
};

// Mirrors rivet_resolve.frag's blend. `sample_count` is the history length *after* this frame.
[[nodiscard]] ResolveOutput resolve_pixel(const ResolveInputs& inputs);

// ---------------------------------------------------------------- reconstruction

// Lanczos-lite weight used by the upscale: saturate(1 - 1.9x^2 + 0.9x^4) with
// x^2 = saturate(upscale_factor^2 * |delta|^2). `delta` is in internal texels.
[[nodiscard]] f32 lanczos_lite_weight(f32 upscale_factor, const Vec2& delta);

// Tap support of the shader's dynamic Lanczos-lite kernel. The quartic reaches zero at
// |delta| = 1 / upscale_factor = upscale internal texels, so the shader uses
// `radius = ceil(upscale)` and `(2*radius+1)^2` taps: 3x3 at 1x, 5x5 at 2x, 7x7 at 3x, 9x9 at
// 4x. This helper clamps `upscale` to at least 1; RivetPass::resize() additionally clamps
// the requested output scale to [1, 4].
[[nodiscard]] u32 lanczos_lite_radius(f32 upscale);
[[nodiscard]] u32 lanczos_lite_tap_count(f32 upscale);

// Actual output/internal ratio. `render_extent` rounds the internal extent down, so an odd
// output width or a non-integer scale does not land on the nominal value; sampling with the
// nominal factor would drift up to half an internal texel across the frame.
[[nodiscard]] f32 effective_output_scale(u32 output_width, u32 internal_width);

// Per-tap linear-depth similarity used by all three reconstruction kernels:
//   1                                     when |tap - centre| <= depth_epsilon
//   max(floor, 1 - |tap - centre| / max(depth_epsilon, 1e-4))
// `floor` is 0.05 in the shaders. Mirrors rivet_upscale.frag exactly.
[[nodiscard]] f32 reconstruction_depth_similarity(f32 tap_linear_depth,
                                                  f32 center_linear_depth,
                                                  f32 depth_epsilon,
                                                  f32 similarity_floor = 0.05f);

// Energy-preserving 3x3 unsharp kernel: centre = 1 + 8s/9, all other taps -s/9. Row-major.
using SharpenKernel = std::array<f32, 9>;
[[nodiscard]] SharpenKernel sharpen_kernel(f32 strength);

// Applies a 3x3 kernel. taps is row-major around the centre (index 4).
[[nodiscard]] Vec3 apply_sharpen(const SharpenKernel& kernel, std::span<const Vec3, 9> taps);

// ---------------------------------------------------------------- reconstruction kernels

// Catmull-Rom basis for `t` in [0, 1], ordered by tap offset -1, 0, +1, +2. The four weights
// sum to 1 for every t (partition of unity) and the basis interpolates the centre taps
// (t = 0 -> { 0, 1, 0, 0 }). The negative lobes are what recovers edge contrast that bilinear
// magnification loses; `reconstruct_catmull_rom` clamps the final colour at zero.
using CatmullRomWeights = std::array<f32, 4>;
[[nodiscard]] CatmullRomWeights catmull_rom_weights(f32 t);

// Bilinear reconstruction over 4 taps ordered (0,0), (1,0), (0,1), (1,1) relative to
// `base = floor(input_position - 0.5)`; `fraction` is in [0, 1].
[[nodiscard]] Vec3 reconstruct_bilinear(std::span<const Vec3, 4> taps, const Vec2& fraction);

// Quartic Lanczos-lite reconstruction over a square tap grid. `taps` and `deltas`
// are row-major and must have the same size; `deltas` are each tap's clamped
// centre minus the output sample position, in internal texel units, and
// `upscale_factor` is 1 / upscale, matching the shader's `factor`. The tap radius
// must cover `upscale` texels: (2*ceil(upscale)+1)^2 taps, i.e. 3x3 at 1x,
// 5x5 at 2x, 7x7 at 3x and 9x9 at 4x. `depth_similarity` is optional and, when
// supplied, must have one multiplier per tap (see reconstruction_depth_similarity);
// it multiplies each Lanczos weight exactly as the shader's depth-similarity term does.
// Non-finite taps/deltas are skipped so the oracle cannot propagate NaN.
[[nodiscard]] Vec3 reconstruct_lanczos_lite(std::span<const Vec3> taps,
                                            std::span<const Vec2> deltas,
                                            f32 upscale_factor,
                                            std::span<const f32> depth_similarity = {});

// Catmull-Rom reconstruction over 16 taps, row-major for y = -1..2 and x = -1..2. `fraction`
// is the sub-texel position in [0, 1]. Mirrors the reconstruction branch in rivet_upscale.frag.
[[nodiscard]] Vec3 reconstruct_catmull_rom(std::span<const Vec3, 16> taps,
                                           const Vec2& fraction);

// ---------------------------------------------------------------- history reset guard

struct HistoryLimits {
    f32 max_position_delta = 2.0f;    // metres in one frame
    f32 max_forward_angle = 15.0f;    // degrees in one frame
};

// Detects camera cuts and resolution changes that must discard the history. Cheap and
// allocation-free; the sample calls update() once per frame before the graph executes.
class HistoryGuard {
public:
    // Returns true when the history must be reset this frame.
    bool update(const Vec3& position, const Mat4& view, u32 width, u32 height,
                const HistoryLimits& limits = {});
    void request_reset() { reset_pending_ = true; }
    void invalidate() { valid_ = false; }
    [[nodiscard]] bool valid() const { return valid_; }

private:
    Vec3 position_{};
    Vec3 forward_{};
    u32 width_ = 0;
    u32 height_ = 0;
    bool valid_ = false;
    bool reset_pending_ = true;
};

// ---------------------------------------------------------------- GPU pass

// The GPU half of the module: three raster passes (resolve, upscale, sharpen) plus three
// history copies. Everything is created once and resized with the swapchain; the graph is
// rebuilt on resize/toggle, so resize() recreates the persistent textures.
class RivetPass {
public:
    static constexpr u32 kRing = 3;

    RivetPass();
    ~RivetPass();

    RivetPass(const RivetPass&) = delete;
    RivetPass& operator=(const RivetPass&) = delete;
    RivetPass(RivetPass&&) = delete;
    RivetPass& operator=(RivetPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                              const std::filesystem::path& resolve_shader,
                              const std::filesystem::path& upscale_shader,
                              const std::filesystem::path& sharpen_shader);
    void destroy();
    [[nodiscard]] bool valid() const;

    // Recreates the internal-resolution history at output/scale. Discards history. The device
    // must be the one passed to create(); a different device is rejected because the pipelines
    // and history are bound to it. Repeating the current device, scale and output/internal
    // extents is a no-op, so an unrelated graph rebuild keeps the temporal history.
    // add_to_graph() calls this automatically when RivetSettings::upscale changes.
    void resize(rhi::Device& device, f32 upscale);
    void request_reset() { reset_pending_ = true; }
    // Actual output/internal width ratio selected by the last resize(). render_extent() rounds
    // the internal extent, so for non-integer or odd sizes this differs from the nominal
    // RivetSettings::upscale; the reconstruction kernel uses this value.
    [[nodiscard]] f32 effective_upscale() const noexcept { return effective_upscale_; }

    // Per-frame camera data. Must be called before graph.execute(): the resolve pass reads
    // these values while recording. Matrices are unjittered.
    void set_frame(const Mat4& inverse_view_projection, const Mat4& previous_view_projection,
                   f32 near_plane, f32 far_plane, f32 tan_half_fov_y);

    // Adds rivet.resolve / rivet.upscale / rivet.sharpen and the history copies. `normals` may be
    // kInvalid (forward path): normal-based rejection is then disabled. Returns the
    // output-resolution colour handle, or kInvalid.
    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, TextureHandle color,
                                             TextureHandle velocity, TextureHandle depth,
                                             TextureHandle normals, const RivetSettings& settings);

    [[nodiscard]] Extent2D internal_extent() const { return internal_; }
    [[nodiscard]] Extent2D output_extent() const { return output_; }

private:
    struct ResolveParams {
        Vec4 viewport;      // internal width, internal height, output width, output height
        Vec4 lens;          // near, far, tan_half_fov_y, unused
        Mat4 inverse_view_projection;
        Mat4 previous_view_projection;
        Vec4 control;       // reset, debug, clamp gamma, luma rejection
        Vec4 rejection;     // depth reject pixels, rectification, use normals, spatial fallback
        Vec4 quality;       // clamp mode, clamp radius, max velocity, validate velocity
        Vec4 closest;       // COP enable, radius, normal threshold, velocity tolerance
        Vec4 ladder;        // history filter, reconstruction, quality mode, unused
        u32 frame = 0;
        u32 pad[3] = {0, 0, 0};
    };
    static_assert(sizeof(ResolveParams) == 256, "ResolveParams must match std140");

    struct UpscaleParams {
        Vec4 extents; // output width, output height, internal width, internal height
        Vec4 control; // upscale factor, debug, depth tolerance scale, reconstruction mode
        Vec4 lens;    // near, far, tan_half_fov_y, unused
    };
    static_assert(sizeof(UpscaleParams) == 48);

    struct SharpenParams {
        Vec4 control; // width, height, sharpness, unused
    };
    static_assert(sizeof(SharpenParams) == 16);

    void record_resolve(rhi::CommandList& commands, u64 frame_index, const RivetSettings& settings);
    void record_upscale(rhi::CommandList& commands, u64 frame_index, const RivetSettings& settings);
    void record_sharpen(rhi::CommandList& commands, u64 frame_index, const RivetSettings& settings);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> resolve_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> upscale_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> sharpen_layout_;
    std::unique_ptr<rhi::Sampler> linear_sampler_;
    std::unique_ptr<rhi::Sampler> point_sampler_;
    std::unique_ptr<rhi::Pipeline> resolve_pipeline_;
    std::unique_ptr<rhi::Pipeline> upscale_pipeline_;
    std::unique_ptr<rhi::Pipeline> sharpen_pipeline_;

    std::unique_ptr<rhi::Texture> history_color_;
    std::unique_ptr<rhi::Texture> history_depth_;
    std::unique_ptr<rhi::Texture> history_normal_;
    std::unique_ptr<rhi::Texture> dummy_normal_;

    std::array<std::shared_ptr<rhi::Buffer>, kRing> resolve_params_{};
    std::array<std::shared_ptr<rhi::DescriptorSet>, kRing> resolve_sets_{};
    std::array<std::shared_ptr<rhi::Buffer>, kRing> upscale_params_{};
    std::array<std::shared_ptr<rhi::DescriptorSet>, kRing> upscale_sets_{};
    std::array<std::shared_ptr<rhi::Buffer>, kRing> sharpen_params_{};
    std::array<std::shared_ptr<rhi::DescriptorSet>, kRing> sharpen_sets_{};

    u32 pending_resets_ = 3;
    bool reset_pending_ = true;
    bool normals_bound_ = false;
    f32 upscale_ = 2.0f;
    f32 effective_upscale_ = 1.0f;
    Extent2D internal_{1, 1};
    Extent2D output_{1, 1};

    Mat4 inverse_view_projection_ = Mat4::identity();
    Mat4 previous_view_projection_ = Mat4::identity();
    f32 near_plane_ = 0.1f;
    f32 far_plane_ = 200.0f;
    f32 tan_half_fov_y_ = 0.5f;
};

} // namespace whale::renderer::rivet
