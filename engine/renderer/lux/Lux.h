#pragma once

// Many-light deferred lighting for the engine ("Lux" lane).
//
// The lane has two halves:
//
//   * A CPU reference and estimator. It culls local lights into the clustered light grid, builds
//     per-pixel importance weights, draws a fixed number of stratified samples, and implements the
//     temporal/spatial resolve. Every formula here is mirrored in shaders/glsl/lux_*.comp;
//     the tests use this half as the analytic oracle and to pin determinism and the firefly bound.
//   * A GPU pass that consumes the existing R2 cluster buffers inside the deferred lighting frame
//     graph. The base deferred shader is untouched, so the feature-off path stays pixel identical.
//
// Units: metres, seconds, linear RGB. Positions are world space unless a field says "view".
//
// Default path: disabled. `--lux` in the sample selects this module. When the cluster module
// is unavailable (no compute, no R2 buffers) `query_capabilities()` reports `usable() == false`
// and the caller keeps the plain deferred path.

#include "cluster/ClusterGrid.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/GBuffer.h"
#include "whale/renderer/LightFunction.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace whale::renderer::lux {

// ---------------------------------------------------------------------------------------------
// Budget and tuning constants (documented in docs/lux.md).
// ---------------------------------------------------------------------------------------------

// Maximum number of light evaluations per pixel per frame. The default matches the lane brief.
inline constexpr u32 kDefaultBudget = 16;
// The shader's fixed stratum loop and the `--lux-budget` clamp share this ceiling.
inline constexpr u32 kMaxBudget = 32;
inline constexpr u32 kDefaultSeed = 0x51ED2701u;
// A single stochastic sample is clamped to this multiple of the summed importance weights. The
// weights approximate the local diffuse + specular radiance, so the frame estimate is bounded by
// this factor times the analytic upper estimate (see docs/lux.md, "Fireflies").
inline constexpr f32 kDefaultFireflyClamp = 8.0f;
inline constexpr f32 kDefaultHistoryAlpha = 0.10f;
inline constexpr u32 kHistorySlots = 2;

// ---------------------------------------------------------------------------------------------
// CPU reference
// ---------------------------------------------------------------------------------------------

enum class LightType : u32 {
    Point = 0,
    Spot = 1,
    Directional = 2,
};

// One local or directional light in world space. `direction` is the travel direction (the way the
// light points), matching the sample's `SunLighting`; the shading code negates it.
struct Light {
    Vec3 position{};
    Vec3 direction{};
    Vec3 color{1.0f, 1.0f, 1.0f};
    f32 intensity = 1.0f;
    f32 range = 1.0f;
    f32 inner_cos = 1.0f;
    f32 outer_cos = -1.0f;
    u32 type = static_cast<u32>(LightType::Point);
    // Bit 0: the light participates in the shadow mask. Directional lights are shadowed by the
    // cascaded sun map; local lights use the paged local-shadow pages when the provider is bound.
    u32 shadow_mask = 0;
    // 1-based IES profile atlas slot; 0 means no profile. The GPU shading pass samples the atlas
    // supplied in LuxResources::ies_atlas. The CPU estimator treats the slot as opaque metadata;
    // profile-aware CPU estimation is not part of v1.
    u32 ies_profile = 0;
    // 1-based light-function atlas slot; 0 disables the function. The record buffer supplied in
    // LuxResources::light_function_records must be built in canonical_light_order() with the same
    // slot order as this array. The CPU estimator treats the slot as opaque metadata; the GPU
    // pass applies the projection (see docs/light-functions.md).
    u32 light_function = 0;
    f32 light_function_fade = light_function::kDefaultFadeDistance;
    f32 light_function_disabled_brightness = 0.0f;
};

struct Surface {
    Vec3 position{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    Vec3 view{0.0f, 0.0f, 1.0f};
    Vec3 albedo{0.8f, 0.8f, 0.8f};
    f32 metallic = 0.0f;
    f32 roughness = 0.5f;
};

[[nodiscard]] f32 luminance(const Vec3& value);

// Stable content key for a world-space light. The key is built from the light's own fields, never
// from its position in the caller's array, so sorting by it makes a permuted upload produce the
// same cluster list and the same sample stream. The shader relies on the upload being canonical:
// `LuxPass`/the sample sort the light buffer with `canonical_light_order()`.
[[nodiscard]] u64 light_key(const Light& light);

// Indices into `lights`, ascending by `light_key`. Permuting the input array permutes this list
// but leaves the key sequence unchanged.
[[nodiscard]] std::vector<u32> canonical_light_order(std::span<const Light> lights);

// Candidate list reordered by `light_key`. The estimator uses this internally so a permuted
// candidate list yields the same samples; it is exposed for the cluster-plan and parity tests.
[[nodiscard]] std::vector<u32> canonical_candidate_order(std::span<const Light> lights,
                                                         std::span<const u32> candidates);

// Importance target used by both the CPU estimator and the shader. It approximates the radiance
// the light would add at `surface` without visibility, so the sample/PDF ratio stays close to one
// and the estimator needs few samples. Zero when the light cannot reach the surface.
[[nodiscard]] f32 light_weight(const Light& light, const Surface& surface);

// Exact per-light contribution (Lambert diffuse + GGX/Smith/Schlick specular), matching
// deferred_light.comp's evaluate_brdf. No visibility term.
[[nodiscard]] Vec3 evaluate_light(const Light& light, const Surface& surface);

// Uniform random value in [0, 1) for a (seed, frame, pixel, stratum) tuple. Same integer hash as
// the shader so CPU determinism tests describe the GPU stream.
[[nodiscard]] u32 rng_hash(u32 seed, u32 frame, u32 pixel, u32 stratum);
[[nodiscard]] f32 rng_unit(u32 seed, u32 frame, u32 pixel, u32 stratum);

// The four documented sample tiers. `--lux-budget` still accepts 1..32 for compatibility; the
// tier table is the supported 1/2/4/8 quality ladder used by `--lux-samples`.
enum class SampleTier : u32 {
    One = 1,
    Two = 2,
    Four = 4,
    Eight = 8,
};

struct SampleTierCost {
    SampleTier tier = SampleTier::One;
    u32 samples = 1;
    u32 max_light_evaluations = 1; // per pixel per frame, when the cluster is over budget
    f32 relative_cost = 1.0f;      // 1, 2, 4, 8 against the one-sample tier
    f32 relative_error = 1.0f;     // 1/sqrt(samples), normalised to the one-sample tier
};

// Rounds a request down to the nearest supported tier (1/2/4/8), with a floor of one sample.
[[nodiscard]] SampleTier clamp_sample_tier(u32 requested);
[[nodiscard]] SampleTierCost sample_tier_cost(SampleTier tier);
// Maps an arbitrary 1..32 evaluation budget to a reportable tier; values above eight report the
// eight tier because that is the largest stochastic tier the quality table documents.
[[nodiscard]] SampleTier budget_tier(u32 budget);

// One selected light for a pixel. `scale` folds in the importance-sampling ratio and the firefly
// clamp is applied by the estimator after the BRDF evaluation. `slot` is the stratum that produced
// the selection, which keeps a trace reproducible.
struct SampleSelection {
    u32 light_index = 0;
    f32 weight = 0.0f;
    f32 scale = 1.0f;
    u32 slot = 0;
};

// Deterministic sample selection shared by the estimator and the tests. Candidates are first put
// in canonical key order; when the list fits the budget every candidate is returned with scale 1,
// otherwise one systematic stratified CDF sample is drawn per stratum.
[[nodiscard]] std::vector<SampleSelection> select_importance_samples(std::span<const Light> lights,
                                                                     std::span<const u32> candidates,
                                                                     const Surface& surface, u32 budget,
                                                                     u32 seed, u32 frame, u32 pixel);

struct EstimatorStats {
    u32 candidate_count = 0;
    u32 evaluated_count = 0; // light evaluations in this pixel this frame
    u32 clamped_count = 0;   // samples that hit the firefly clamp
    f32 total_weight = 0.0f;
};

// Sums every candidate light exactly. This is the reference for the estimator test and the
// "no budget pressure" path of the estimator itself.
[[nodiscard]] Vec3 estimate_analytic(std::span<const Light> lights, std::span<const u32> candidates,
                                     const Surface& surface);

// Budgeted, stratified importance sampling over the candidate list.
//
//   * candidate_count <= budget: every candidate is evaluated exactly; no noise, no reseeding.
//   * otherwise: exactly min(budget, candidate_count) samples are drawn, one per stratum of the
//     importance CDF. Stratum offsets are reseeded from (seed, frame, pixel), so the estimator is
//     deterministic for a fixed seed but changes every frame.
//
// The result is unbiased for the stratified distribution and is clamped per sample to
// `firefly_clamp * total_weight / sample_count` (luminance), which bounds a frame to
// `firefly_clamp` times the analytic importance estimate. `stats` may be null.
//
// `visibility` is parallel to `lights` and is applied to the selected light's contribution only;
// it is not folded into the importance weight, so shadowed and unshadowed lights keep the same
// selection distribution and a sampled light never loses (or leaks) its shadow term. An empty span
// means visibility 1 everywhere.
[[nodiscard]] Vec3 estimate_stochastic(std::span<const Light> lights, std::span<const u32> candidates,
                                       const Surface& surface, u32 budget, u32 seed, u32 frame, u32 pixel,
                                       f32 firefly_clamp = kDefaultFireflyClamp,
                                       EstimatorStats* stats = nullptr, std::span<const f32> visibility = {});

struct TemporalParams {
    f32 base_alpha = kDefaultHistoryAlpha;
    f32 disocclusion_alpha = 0.45f;
    f32 depth_threshold = 0.02f;  // relative view-depth difference
    f32 normal_threshold = 0.85f; // dot(current, history) below this is a disocclusion
    f32 motion_threshold_px = 8.0f;
};

// Blend factor for the current sample. alpha 1 discards history. `normal_dot` is the dot product
// of the current and reprojected history normals; `motion_pixels` is the reprojection length.
[[nodiscard]] f32 temporal_alpha(f32 view_depth, f32 history_depth, f32 normal_dot, f32 motion_pixels,
                                 bool history_valid, const TemporalParams& params = {});

// One exponential step of the temporal resolve. `extent` is the per-channel neighbourhood extent
// (max - min) and `scale` the clamp multiplier (1.0 by default).
[[nodiscard]] Vec3 denoise_temporal(const Vec3& history, const Vec3& current, const Vec3& minimum,
                                    const Vec3& maximum, f32 alpha, f32 scale = 1.0f);

// ---------------------------------------------------------------------------------------------
// Cluster candidate gathering
// ---------------------------------------------------------------------------------------------

// One cluster's candidate list after culling. The lights are unique indices in ascending order
// (the order the R2 compute shader writes), and overflow is counted instead of written.
struct CandidateList {
    std::array<u32, cluster::kMaxLightsPerCluster> lights{};
    u32 count = 0;
    u32 dropped = 0;
};

// CPU mirror of the cluster compute shader for one cluster box. Reads the view-space lights and
// returns the same compact list assign_lights_cpu would write, without touching the shared list.
[[nodiscard]] CandidateList gather_cluster_candidates(std::span<const cluster::ClusterLight> view_lights,
                                                      const cluster::ClusterAabb& box,
                                                      u32 max_lights = cluster::kMaxLightsPerCluster);

// ---------------------------------------------------------------------------------------------
// Capabilities and fallback
// ---------------------------------------------------------------------------------------------

enum class ShadowPath : u32 {
    None = 0,
    CascadedSun = 1, // CSM for the directional light; local lights use the optional page provider
    PagedAtlas = 2,  // Umbra clipmaps plus Lux local pages when both are configured
};

struct Capabilities {
    bool compute = false;
    bool cluster_module = false;
    bool temporal_history = false;
    bool paged_atlas = false;

    // The lane may run when it can dispatch compute and the R2 cluster grid is present.
    [[nodiscard]] bool usable() const { return compute && cluster_module; }
};

[[nodiscard]] Capabilities query_capabilities(const rhi::Device& device, bool cluster_module_present,
                                              bool paged_atlas_present);

// Picks the shadow source: Umbra page table when present and valid, then CSM, then none.
[[nodiscard]] ShadowPath select_shadow_path(const Capabilities& capabilities, bool csm_available);

struct Budget {
    u32 lights_per_pixel = kDefaultBudget;

    [[nodiscard]] bool valid() const { return lights_per_pixel >= 1 && lights_per_pixel <= kMaxBudget; }
};

// Clamps a requested budget into [1, kMaxBudget]. Non-zero requests never disable the lane.
[[nodiscard]] Budget clamp_budget(u32 requested);

// Number of light evaluations for a cluster: all candidates when they fit, otherwise the budget.
[[nodiscard]] u32 sample_count_for(u32 candidate_count, const Budget& budget);

// ---------------------------------------------------------------------------------------------
// GPU pass
// ---------------------------------------------------------------------------------------------

// std140 block mirror of the shaders' `LuxParams`. The sample fills one per frame slot.
struct FrameParams {
    Mat4 inv_view_projection;
    Mat4 view;
    Mat4 inv_view;
    Vec4 camera_position; // xyz
    Vec4 grid;            // tiles_x, tiles_y, slices, cluster_count
    Vec4 viewport;        // width, height, slice_scale, slice_bias
    Vec4 sampling;        // light_count, budget, seed, frame_index
    Vec4 tuning;          // firefly_clamp, history_alpha, debug_mode, history_valid
    Vec4 resolution;      // width, height, 1/width, 1/height
};
static_assert(sizeof(FrameParams) == 288, "FrameParams must match the std140 shader block");

// Optional local-light shadow provider. `uniforms`, `pages` and `lights` are the per-slot records
// from lux::LocalShadowAtlas; `atlas` is the shared Depth32Float page array and `atlas_handle` is
// its FrameGraph import, used to order the depth render before this pass. When the provider is
// absent the pass binds zeroed defaults and the shader returns visibility 1.
struct ShadowInputs {
    bool local_shadows = false;
    std::span<const rhi::Buffer* const> uniforms;
    std::span<const rhi::Buffer* const> pages;
    std::span<const rhi::Buffer* const> lights;
    const rhi::Texture* atlas = nullptr;
    TextureHandle atlas_handle = FrameGraph::kInvalid;
};

// Per-slot cluster buffers. The R2 culler owns one staging slot today, so the sample creates one
// culler per frame slot and passes the matching handles here.
struct LuxResources {
    std::span<const rhi::Buffer* const> cluster_uniforms;
    std::span<const rhi::Buffer* const> cluster_lights;
    std::span<const rhi::Buffer* const> cluster_ranges;
    std::span<const rhi::Buffer* const> cluster_indices;
    ShadowInputs shadows;
    // Optional IES atlas (512x512 RGBA16F, see ies::compose_atlas). Null binds a 1x1 white
    // fallback, so a frame without profiles is exactly the previous output.
    const rhi::Texture* ies_atlas = nullptr;
    // Optional per-slot light-function record buffers (80-byte records, see LightFunction.h). The
    // buffer must be ordered by canonical_light_order() and cover every canonical light index.
    // An empty span or a null entry binds the zeroed 1024-record fallback, which disables every
    // function. Null atlas binds a 1x1 white fallback.
    std::span<const rhi::Buffer* const> light_function_records;
    const rhi::Texture* light_function_atlas = nullptr;

    [[nodiscard]] bool valid() const {
        const usize slots = cluster_uniforms.size();
        if (slots == 0 || cluster_lights.size() != slots || cluster_ranges.size() != slots ||
            cluster_indices.size() != slots) {
            return false;
        }
        return light_function_records.empty() || light_function_records.size() == slots;
    }
};

// Fullscreen compute extension of the deferred lighting path:
//
//   lux.lighting  reads GBuffer + the R2 cluster grid, writes a stochastic local-light
//                        estimate (`raw`, alpha = candidate coverage for the debug heat view)
//   lux.resolve   spatial + temporal resolve and additive composite into the lit image;
//                        debug mode replaces the composite with the light-count/heat view
//   lux.history*  copies the resolved image into both history slots
//
// The pass owns its history textures. The base deferred lighting pass is not modified.
class LuxPass {
public:
    static constexpr u32 kLightingSetCount = 4;
    static constexpr u32 kResolveSetCount = 3;

    LuxPass();
    ~LuxPass();

    LuxPass(const LuxPass&) = delete;
    LuxPass& operator=(const LuxPass&) = delete;
    LuxPass(LuxPass&&) = delete;
    LuxPass& operator=(LuxPass&&) = delete;

    // `slots` is the frame-in-flight count (2 in the renderer/sample).
    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& lighting_shader,
                              const std::filesystem::path& resolve_shader, u32 slots);
    void destroy();
    [[nodiscard]] bool valid() const;

    // Writes the per-slot uniform block. Call before add_to_graph() on a graph rebuild, then once
    // per frame before execute() so the sample seed and history flag are current.
    [[nodiscard]] bool update_frame(u32 slot, const FrameParams& params);

    // Forgets temporal history (first frame, resize, teleport). The next update_frame() with
    // history_valid = 0 resolves from the current frame only.
    void reset_history();

    // Adds the Lux passes and returns the new lit color handle, or kInvalid. The caller
    // keeps the returned handle as the HDR input of the exposure chain.
    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, const GBufferTargets& gbuffer,
                                             TextureHandle lit, const LuxResources& resources);

    // Resolved local lighting after the temporal pass (transient; used by tests/debug overlays
    // after add_to_graph). kInvalid before the first graph build.
    [[nodiscard]] TextureHandle resolved_handle() const { return resolved_handle_; }

private:
    struct SlotSets {
        std::unique_ptr<rhi::DescriptorSet> lighting_frame;
        std::unique_ptr<rhi::DescriptorSet> lighting_inputs;
        std::unique_ptr<rhi::DescriptorSet> lighting_output;
        std::unique_ptr<rhi::DescriptorSet> lighting_shadow;
        std::unique_ptr<rhi::DescriptorSet> resolve_frame;
        std::unique_ptr<rhi::DescriptorSet> resolve_inputs;
        std::unique_ptr<rhi::DescriptorSet> resolve_output;
    };

    [[nodiscard]] bool ensure_history(u32 width, u32 height);
    void destroy_history();

    rhi::Device* device_ = nullptr;
    u32 slots_ = 0;
    u32 width_ = 0;
    u32 height_ = 0;
    TextureHandle resolved_handle_ = FrameGraph::kInvalid;
    bool history_valid_ = false;

    std::unique_ptr<rhi::DescriptorSetLayout> lighting_frame_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> lighting_input_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> lighting_output_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> lighting_shadow_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> resolve_frame_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> resolve_input_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> resolve_output_layout_;
    std::unique_ptr<rhi::Sampler> point_sampler_;
    std::unique_ptr<rhi::Sampler> ies_sampler_;
    std::unique_ptr<rhi::Sampler> light_function_sampler_;

    std::unique_ptr<rhi::Pipeline> lighting_pipeline_;
    std::unique_ptr<rhi::Pipeline> resolve_pipeline_;

    std::vector<std::unique_ptr<rhi::Buffer>> frame_buffers_;
    std::vector<SlotSets> sets_;

    std::array<std::unique_ptr<rhi::Texture>, kHistorySlots> history_;
    std::unique_ptr<rhi::Buffer> empty_shadow_uniforms_;
    std::unique_ptr<rhi::Buffer> empty_shadow_pages_;
    std::unique_ptr<rhi::Buffer> empty_shadow_lights_;
    std::unique_ptr<rhi::Texture> empty_shadow_atlas_;
    std::unique_ptr<rhi::Texture> empty_ies_atlas_;
    std::unique_ptr<rhi::Buffer> empty_light_function_records_;
    std::unique_ptr<rhi::Texture> empty_light_function_atlas_;
};

} // namespace whale::renderer::lux
