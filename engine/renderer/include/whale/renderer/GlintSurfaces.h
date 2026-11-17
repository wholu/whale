#pragma once

#include "whale/asset/GlintCards.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Glint.h"
#include "whale/renderer/GlintLocalLights.h"
#include "whale/renderer/GlintNearField.h"
#include "whale/rhi/Device.h"

#include <array>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace whale::renderer {

// Glint L2: a card-based surface cache plus half-resolution rough reflections.
//
// The cache is a structured-texel atlas. One card owns one 128 x 128 page; a second, always
// resident parent atlas stores a 32 x 32 coarse copy of sixteen cards per parent page. When a
// hi-res page is not resident the page-table record points at the parent slot, so sampling
// degrades in resolution instead of returning black.
//
// Per-texel surface record (20 bytes, five u32):
//   w0  albedo, sqrt-encoded RGBA8 (alpha = validity)
//   w1  card-space normal XY in 8 bits each, normalised depth in 16 bits
//   w2  emissive, linear RGB8 scaled by 4
//   w3  direct irradiance RG, two half floats
//   w4  direct irradiance B, flags, two half floats
//
// Indirect light lives in a quarter-resolution (32 x 32 per page) irradiance atlas (two half
// floats per texel) and in an L1 SH probe buffer (sixteen u32 half-pairs per card). The split
// between direct and indirect is deliberate: radiosity probes read the previous frame's indirect
// term, so the cache can never light itself in the same frame.
//
// All CPU functions in this header mirror the shipping shaders statement for statement. They are
// the reference used by the unit tests and the source of the documented equations.

inline constexpr u32 kGlintSurfacePageSize = 128;
inline constexpr u32 kGlintSurfaceParentSlotSize = 32;
inline constexpr u32 kGlintSurfaceParentSlotsPerAxis = 4;
inline constexpr u32 kGlintSurfaceParentSlots = kGlintSurfaceParentSlotsPerAxis *
                                               kGlintSurfaceParentSlotsPerAxis;
inline constexpr u32 kGlintSurfaceDefaultAtlasPages = 16; // 16 x 16 pages = 2048 x 2048
inline constexpr u32 kGlintSurfaceMinAtlasPages = 8;
inline constexpr u32 kGlintSurfaceMaxAtlasPages = 32;
inline constexpr u32 kGlintSurfaceMaxCards = 4096;
inline constexpr u32 kGlintSurfaceDefaultCaptureBudget = 64;
// The GPU parameter block carries at most this many capture-list entries
// (`GlintGpuSurfaceParams::capture`). A larger configured budget must still upload in chunks: only
// the cards actually submitted may be marked captured, or the rest would never be captured at all.
inline constexpr u32 kGlintSurfaceCaptureListCapacity = 64;
inline constexpr u32 kGlintSurfaceDefaultProbeSpacing = 8;
inline constexpr u32 kGlintSurfaceProbesPerPage = kGlintSurfacePageSize /
                                                  kGlintSurfaceDefaultProbeSpacing;
inline constexpr u32 kGlintSurfaceProbeRays = 16;
inline constexpr u32 kGlintSurfaceIndirectSize = kGlintSurfacePageSize / 4;
inline constexpr u32 kGlintSurfaceTexelWords = 5;
inline constexpr u32 kGlintSurfaceTexelBytes = kGlintSurfaceTexelWords * 4;
inline constexpr u32 kGlintSurfaceIndirectWords = 2;
inline constexpr u32 kGlintSurfaceProbeWords = 8; // four L1 RGB coefficients, half pairs
inline constexpr u32 kGlintSurfaceInvalidPage = 0xFFFFFFFFu;
inline constexpr f32 kGlintSurfaceRadiosityAlpha = 0.25f;
inline constexpr f32 kGlintSurfaceDepthBias = 0.01f;
inline constexpr f32 kGlintSurfaceFullRoughness = 0.55f;
// P1 denoise. `kGlintSurfaceDefaultHistory` is the retained fraction of the previous radiosity
// estimate; `--glint-history` moves it in [0, kGlintSurfaceMaxHistory]. The spatial filter uses a
// 3 x 3 kernel on confident texels and a 5 x 5 kernel while the history is young (disoccluded).
inline constexpr f32 kGlintSurfaceDefaultHistory = 0.6f;
inline constexpr f32 kGlintSurfaceMaxHistory = 0.95f;
inline constexpr u32 kGlintSurfaceDenoiseHistoryCap = 64u;
inline constexpr f32 kGlintSurfaceDenoiseDepthScale = 0.05f; // metres
inline constexpr f32 kGlintSurfaceDenoiseNormalDot = 0.9f;
// L2 diffuse injection. The radiosity atlas is converted from E to E/pi and replaces the sky IBL
// diffuse term by `weight * confidence`; the default weight consumes the cache at full confidence.
inline constexpr f32 kGlintDiffuseDefaultWeight = 1.0f;
// A parent-slot fallback is a 32 x 32 capture of the card instead of 128 x 128. Its radiosity is
// still a valid estimate, just coarser, so it contributes at half confidence.
inline constexpr f32 kGlintDiffuseParentConfidence = 0.5f;
// Second-bounce radiosity. The second light generation is a second solve of the same one-bounce
// system using the first generation's result as its incoming radiance. A gain below 1 keeps the
// geometric series sum_{k>=1} gain^k bounded; 0.5 is used because a second bounce in a typical
// room carries roughly half the first, and it leaves headroom before the firefly clamp.
inline constexpr f32 kGlintBounce2DefaultGain = 0.5f;
// The gain is clamped here so a caller cannot pass a value that makes the series diverge.
inline constexpr f32 kGlintBounce2MaxGain = 1.0f;

enum class GlintSurfaceDebugView : u32 {
    Off = 0,
    Cards = 1,
    Pages = 2,
    Radiosity = 3,
    Reflections = 4,
    Denoise = 5,
};

[[nodiscard]] const char* glint_surface_debug_name(GlintSurfaceDebugView view);
[[nodiscard]] bool parse_glint_surface_debug(const char* text, GlintSurfaceDebugView& view);

struct GlintSurfaceConfig {
    u32 atlas_pages = kGlintSurfaceDefaultAtlasPages;
    u32 capture_budget = kGlintSurfaceDefaultCaptureBudget;
    // Cards whose radiosity probes are re-traced per frame, round-robin. The indirect atlas is
    // integrated for every resident card; only the probe trace is budgeted.
    u32 radiosity_budget = 4;
    u32 probe_spacing = kGlintSurfaceDefaultProbeSpacing;
    u32 probe_rays = kGlintSurfaceProbeRays;
    f32 radiosity_alpha = kGlintSurfaceRadiosityAlpha;
    f32 max_ray_radiance = kGlintMaxRayRadiance;
    f32 reflection_max_roughness = 0.9f;
    f32 reflection_intensity = 1.0f;
    bool reflections = false;
    // L2 diffuse injection (`--glint-diffuse`). Off keeps the deferred ambient on the L1/IBL
    // path; on replaces the sky IBL diffuse term with the card radiosity by `diffuse_weight`
    // times the per-sample confidence.
    bool diffuse = false;
    f32 diffuse_weight = kGlintDiffuseDefaultWeight;
    // P1 quality lane. Off keeps the L2 path unchanged; on adds the temporal + bilateral radiosity
    // denoise and the HZB reflection traversal.
    bool denoise = false;
    // Retained radiosity history fraction, in [0, kGlintSurfaceMaxHistory]. The denoiser also
    // resets the history when a card is recaptured or a sample changes abruptly.
    f32 history = kGlintSurfaceDefaultHistory;
    // Relative luminance jump that resets a probe/texel history. 0 disables the jump reset.
    f32 history_reset = 0.6f;
    // 0 selects the kernel automatically (3 x 3 when confident, 5 x 5 when young); 1 or 2 forces
    // that radius in texels.
    u32 denoise_radius = 0;
    bool hzb = false;
    u32 quality = 0;
    // Second-bounce radiosity (--glint-bounce2). When on, a second light generation is traced
    // from the first generation's probe SH and added to the indirect atlas by `bounce2_gain`. Off
    // keeps the single-generation path byte-identical (the extra buffer is not created).
    bool bounce2 = false;
    // Fraction of the second generation added to the first, in [0, 1]. A value of 0 makes the
    // flag a no-op; 1 adds the full second bounce. The energy is clamped to
    // kGlintMaxRayRadiance after the sum, so no value can drive the cache unbounded.
    f32 bounce2_gain = kGlintBounce2DefaultGain;
    // Near-field gather (lane B stage 2). When on, the second-bounce producer replaces part of the
    // probe irradiance with a card-space gather of the neighbouring surface-atlas texels' direct
    // radiance, so a lamp close to a wall lights that wall locally instead of being smeared over
    // the whole card. Off leaves `secondary[2]` at zero, which is the pre-stage-2 shader path.
    bool near_field = false;
    // Radius of the gather in metres, clamped by glint_clamp_near_field_radius.
    f32 near_field_radius = kGlintNearFieldDefaultRadius;
    // How much of the probe irradiance the gather may take over, in [0, 1]. The gather replaces,
    // it never adds, so this is the share of the estimator handed to the screen.
    f32 near_field_strength = kGlintNearFieldDefaultStrength;
    // Depth-aware tap rejection (lane B stage 3). When on (and near_field on), a gather tap is
    // dropped when its card-space surface depth disagrees with the centre texel's by more than
    // kGlintNearFieldDepthTolerance - the same test glint_sample_surface runs per tap. Rejected
    // taps lower the coverage instead of the radiance, so the blend falls back toward the probe
    // field. Off keeps every documented near-field frame hash reproducible.
    bool near_field_depth = false;
    GlintSurfaceDebugView debug = GlintSurfaceDebugView::Off;

    [[nodiscard]] bool valid() const;
    [[nodiscard]] u32 atlas_size() const { return atlas_pages * kGlintSurfacePageSize; }
    [[nodiscard]] u32 hi_page_count() const { return atlas_pages * atlas_pages; }
    [[nodiscard]] u32 parent_page_count(u32 card_count) const;
    [[nodiscard]] u32 total_page_count(u32 card_count) const {
        return hi_page_count() + parent_page_count(card_count);
    }
    [[nodiscard]] u64 surface_bytes(u32 card_count) const;
    [[nodiscard]] u64 indirect_bytes() const;
    [[nodiscard]] u64 probe_bytes(u32 card_count) const;
    [[nodiscard]] u64 table_bytes(u32 card_count) const;
    [[nodiscard]] u64 total_bytes(u32 card_count = 256) const;
};

// ---------------------------------------------------------------------------------------------
// Cards and page addressing
// ---------------------------------------------------------------------------------------------

// Runtime card placement. This is the same geometry as asset::GlintCard, flattened for the GPU
// record; the runtime keeps it separate so the asset layer never depends on the renderer.
struct GlintSurfaceCard {
    u32 facing = 0;
    u32 instance_count = 1;
    Vec3 center{};
    f32 depth = 0.0f;
    Vec3 axis_u{};
    f32 extent_u = 0.0f;
    Vec3 axis_v{};
    f32 extent_v = 0.0f;
    Vec3 bounds_min{};
    Vec3 bounds_max{};
    f32 area = 0.0f;
};

[[nodiscard]] GlintSurfaceCard glint_card_from_asset(const asset::GlintCard& card);
[[nodiscard]] std::vector<GlintSurfaceCard> glint_cards_from_boxes(
    std::span<const GlintBox> boxes, f32 min_face_area = asset::kGlintCardsMinFaceArea);
[[nodiscard]] Vec3 glint_card_normal(const GlintSurfaceCard& card);
// World position for a card UV in [0,1]^2 and a normalised depth in [0,1]. The card plane is at
// depth 0; depth grows into the captured box.
[[nodiscard]] Vec3 glint_card_position(const GlintSurfaceCard& card, Vec2 uv, f32 depth = 0.0f);
// Inverse of glint_card_position. Returns false when the point is outside the card rectangle.
[[nodiscard]] bool glint_card_uv(const GlintSurfaceCard& card, const Vec3& world, Vec2& out_uv,
                                 f32& out_depth);
// Cards whose box-proxy capture can see `box`: the conservative test is an AABB overlap between the
// card's bounds and the box (a card's bounds are its source box's extents, so this is
// box-versus-box, boundary inclusive). Used by GlintSurfaceCachePass::update_boxes to scope a
// content edit's re-capture to the cards the edited box can have contributed to; a card merely
// resting against the edited box overlaps its bounds too and re-captures unchanged content, which
// is a deterministic no-op for it. Device-free so the unit tests can exercise it without Vulkan.
[[nodiscard]] std::vector<u32> glint_surface_cards_overlapping(
    std::span<const GlintSurfaceCard> cards, const GlintBox& box);
// Page texel addressing. The virtual page is `page_size` texels; there is no border because the
// whole page belongs to one card and sampling clamps to [0.5, size - 0.5].
[[nodiscard]] Vec2 glint_surface_texel_uv(Vec2 uv, u32 texels);
[[nodiscard]] u32 glint_surface_page_index(u32 x, u32 y, u32 pages_per_axis);
[[nodiscard]] bool glint_surface_page_coord(u32 index, u32 pages_per_axis, u32& x, u32& y);
[[nodiscard]] Vec2 glint_surface_parent_slot_uv(u32 card_index);

struct GlintSurfacePage {
    u32 card = 0;
    u32 physical_page = kGlintSurfaceInvalidPage;
    u32 physical_x = 0;
    u32 physical_y = 0;
    u32 parent_page = 0;
    u32 parent_x = 0;
    u32 parent_y = 0;
    u32 parent_slot = 0;
    u32 level = 1; // 0 = hi-res page resident, 1 = parent fallback
    u32 last_used_frame = 0;
    u32 flags = 0; // bit 0 valid, bit 1 parent fallback
};

[[nodiscard]] GlintSurfacePage glint_make_page(const GlintSurfaceConfig& config, u32 card_index,
                                               u32 physical_page, u32 frame_index);
// Builds the page table for a residency mask (`physical_pages[card]` is kInvalid when evicted).
[[nodiscard]] std::vector<GlintSurfacePage> glint_build_page_table(
    const GlintSurfaceConfig& config, std::span<const u32> physical_pages, u32 frame_index);
// Returns the sampled atlas coordinates and texel size for a page: hi-res when resident, coarse
// parent otherwise. This is the only function the shader needs to decode a page record.
struct GlintSurfaceSampleAddress {
    u32 page = 0;
    u32 x = 0;
    u32 y = 0;
    u32 texels = 0;
    u32 card = 0;
    bool parent = false;
};
[[nodiscard]] GlintSurfaceSampleAddress glint_page_address(const GlintSurfacePage& page);

// ---------------------------------------------------------------------------------------------
// Allocation, residency and feedback
// ---------------------------------------------------------------------------------------------

// Deterministic whole-page allocator over a pages_per_axis x pages_per_axis hi-res atlas.
class GlintSurfaceAllocator {
public:
    explicit GlintSurfaceAllocator(u32 pages_per_axis = kGlintSurfaceDefaultAtlasPages);

    void reset(u32 pages_per_axis);
    [[nodiscard]] u32 allocate();
    void free(u32 page);
    [[nodiscard]] bool used(u32 page) const;
    [[nodiscard]] u32 used_count() const;
    [[nodiscard]] u32 capacity() const { return pages_per_axis_ * pages_per_axis_; }
    [[nodiscard]] u32 pages_per_axis() const { return pages_per_axis_; }
    [[nodiscard]] const std::vector<u8>& bitmap() const { return used_; }

private:
    u32 pages_per_axis_ = 0;
    u32 cursor_ = 0;
    u32 used_count_ = 0;
    std::vector<u8> used_;
};

struct GlintSurfaceFeedback {
    u32 tile_x = 0;
    u32 tile_y = 0;
    u32 card = 0;
    u32 level = 1;
    u32 hits = 0;
};

// Compacts a readback into a deterministic unique request list: one record per card, highest hit
// count wins, ties break on card index, at most `max_unique` entries.
[[nodiscard]] std::vector<GlintSurfaceFeedback> glint_compact_feedback(
    std::span<const GlintSurfaceFeedback> records, u32 max_unique = 1024,
    u32 minimum_hits = 16);

struct GlintSurfaceResidencyPlan {
    std::vector<u32> capture_cards;
    std::vector<u32> evicted_cards;
    std::vector<u32> resident_cards;
    std::vector<GlintSurfacePage> pages;
    u32 allocations = 0;
    u32 frees = 0;
};

// CPU residency manager. Cards are prioritized by camera distance; the optional feedback list
// promotes cards that a trace pass actually sampled. Pages are otherwise evicted LRU.
class GlintSurfaceResidency {
public:
    void configure(const GlintSurfaceConfig& config);
    [[nodiscard]] GlintSurfaceResidencyPlan update(std::span<const GlintSurfaceCard> cards,
                                                   const Vec3& camera_position, u32 frame_index,
                                                   std::span<const GlintSurfaceFeedback> feedback);
    // Records that the capture dispatch for `cards` actually recorded at `frame_index`.
    // update() only schedules captures; until this is called a card stays eligible, so a capture
    // pass that the graph culls or that fails to record is retried on the next update.
    void mark_captured(std::span<const u32> cards, u32 frame_index);
    void mark_captured(u32 card, u32 frame_index);
    // Marks one card as needing re-capture on the next update(), without touching its page
    // allocation: the card keeps its residency, and the next update() schedules it exactly like a
    // never-captured card (nearest-first, within the capture budget). This is the hook content
    // edits after configure() use - an animated emissive marks the cards an edited box can have
    // contributed to instead of invalidating the whole cache.
    void invalidate_capture(u32 card);
    [[nodiscard]] bool capture_pending(u32 card) const;
    [[nodiscard]] const GlintSurfaceAllocator& allocator() const { return allocator_; }
    [[nodiscard]] const std::vector<u32>& physical_pages() const { return physical_pages_; }
    [[nodiscard]] std::vector<u32>& physical_pages() { return physical_pages_; }
    // Clears the per-card capture bookkeeping. The residency plan built during configure only
    // allocates pages; the first update_frame must still capture them because no capture pass has
    // executed yet. Without this the app's first render-frame plan sees every card as already
    // captured and the surface atlas stays zero.
    void invalidate_captures();
    void reset();

private:
    GlintSurfaceConfig config_{};
    GlintSurfaceAllocator allocator_{};
    std::vector<u32> physical_pages_;
    std::vector<u32> last_used_;
    std::vector<u32> captured_frame_;
    u32 frame_ = 0;
};

// ---------------------------------------------------------------------------------------------
// CPU capture, direct lighting and radiosity
// ---------------------------------------------------------------------------------------------

struct GlintSurfaceTexel {
    Vec3 albedo{};
    Vec3 normal{};
    Vec3 emissive{};
    f32 depth = 1.0f; // normalised along the card axis; 1 = invalid
    Vec3 direct{};    // sun irradiance E (not divided by pi)
    Vec3 indirect{};  // irradiance E from the radiosity pass
    bool valid = false;
};

struct GlintSurfaceCpuPage {
    u32 card = 0;
    u32 size = kGlintSurfacePageSize;
    std::vector<GlintSurfaceTexel> texels;
    std::vector<Vec3> indirect_quarter; // 32 x 32
    std::vector<std::array<Vec3, 4>> probes; // L1 RGB coefficients
};

// Orthographic capture of one card from the same box proxies the L1 probe tracer uses. The ray
// starts just outside the card plane and travels inward; the nearest box surface wins. This is a
// structured capture atlas (albedo, normal, depth, emissive) without a transient raster target.
[[nodiscard]] GlintSurfaceCpuPage glint_capture_card_cpu(
    const GlintSurfaceCard& card, std::span<const GlintBox> boxes);
// Direct sun term + shadow test. Leaves the indirect term untouched.
void glint_light_card_cpu(const GlintSurfaceCard& card, std::span<const GlintBox> boxes,
                          const GlintSun& sun, GlintSurfaceCpuPage& page);

// Radiance field fallback. When the probe spans are empty or the volume is invalid, `ambient` is
// returned. `sample` returns E/pi, the same units as the L1 probe atlas.
struct GlintSurfaceRadianceField {
    GlintVolume volume{};
    std::span<const Vec3> irradiance{};
    std::span<const Vec2> moments{};
    std::span<const Vec3> offsets{};
    std::span<const u8> validity{};
    // Per-probe 0/1 flags where nonzero means the tile still holds the evicted cell's data.
    // Mirrors the deferred/GPU resident-tag check so the CPU fallback does not light a surface
    // with a stale probe either.
    std::span<const u8> stale{};
    Vec3 ambient{};
    // v2 opt-in (stochastic trilinear interpolation): when `stochastic
    // is true, `sample()` fetches ONE trilinear corner chosen by the CDF of
    // `random` instead of all eight. The caller supplies a per-pixel
    // deterministic random in [0,1); false keeps the v1 eight-corner path.
    bool stochastic = false;
    f32 random = 0.0f;

    [[nodiscard]] Vec3 sample(const Vec3& position, const Vec3& normal) const;
};

// Mirrors `glint_cell_tag()` in shaders/glsl/include/glint.glsl exactly: a
// 24-bit hash of the absolute world cell, stored in
// `GlintGpuProbeState::normal[3]` in world mode. The CPU fallback uses the same
// tag so it rejects the same reused tiles as the deferred sampler.
[[nodiscard]] f32 glint_cell_tag_cpu(u32 x, u32 y, u32 z);

// Fills one stale byte per probe from the resident cell tags the deferred
// sampler reads. For each local cell the current tag is compared with the tag
// stored in the atlas tile that cell currently occupies (slot = (local +
// rotation) % dims); a mismatch marks the tile stale so `sample()` skips it and
// falls back to ambient. `anchors` is the world-grid camera anchor triple.
// Fixed mode (`volume.world == false`) marks every probe fresh. Returns false
// on a size mismatch, leaving `out_stale` untouched.
[[nodiscard]] bool glint_surface_stale_from_probe_state(
    const GlintVolume& volume, const u32 anchors[3],
    std::span<const GlintGpuProbeState> states, std::span<u8> out_stale);

// Production constructor for the CPU fallback: derives `stale` from the probe
// state above and returns a field referencing the caller's spans (all of which
// must outlive it). On a size mismatch the returned field is empty, so
// `sample()` reports ambient instead of lit energy.
[[nodiscard]] GlintSurfaceRadianceField glint_surface_radiance_field_from_state(
    const GlintVolume& volume, const u32 anchors[3], std::span<const Vec3> irradiance,
    std::span<const Vec2> moments, std::span<const Vec3> offsets,
    std::span<const u8> validity, std::span<const GlintGpuProbeState> states,
    std::span<u8> stale_storage, Vec3 ambient);

// One-bounce card-space radiosity. Probes are spaced `probe_spacing` texels apart (16 x 16 for
// 8-texel spacing), each tracing a 4 x 4 uniform hemisphere. Radiance is projected to four L1 SH
// coefficients and integrated bilinearly into a quarter-resolution irradiance atlas. Passing the
// previous quarter atlas applies the temporal blend; an empty previous span replaces the history.
// Uniform sampling (not cosine) is required because the SH projection uses a 2*pi/N weight;
// cosine-weighted samples would double-count the cosine inside the SH convolution.
struct GlintSurfaceRadiosity {
    std::vector<std::array<Vec3, 4>> probes;
    std::vector<Vec3> indirect_quarter;
    Vec3 average_irradiance{};
};

[[nodiscard]] GlintSurfaceRadiosity glint_radiosity_card_cpu(
    const GlintSurfaceCard& card, std::span<const GlintBox> boxes, const GlintSun& sun,
    const GlintSurfaceRadianceField& field, std::span<const Vec3> previous_indirect,
    u32 frame_index, const GlintSurfaceConfig& config,
    std::span<const std::array<Vec3, 4>> previous_probes = {}, bool card_captured = false);
// Brute-force reference used by the accuracy test: `rays` cosine-weighted rays per probe, no SH
// projection (direct average irradiance). It shares the ray/radiance model with the shipping path.
[[nodiscard]] std::vector<Vec3> glint_radiosity_bruteforce_cpu(
    const GlintSurfaceCard& card, std::span<const GlintBox> boxes, const GlintSun& sun,
    const GlintSurfaceRadianceField& field, u32 rays);
// Evaluates the four L1 coefficients along a normal in the card basis. Per channel: the bounce
// keeps its hue instead of collapsing to a channel-average luminance (the achromatic limitation
// this removes is recorded in docs/glint-diffuse.md section 9).
[[nodiscard]] Vec3 glint_sh_irradiance(std::array<Vec3, 4> coefficients, const Vec3& normal,
                                       const Vec3& axis_u, const Vec3& axis_v);

// Second-bounce radiosity (--glint-bounce2). This is the CPU reference for the bounce-2 generation
// the GPU builds in glint_surface_bounce2.comp, and the energy gate the unit tests use.
//
// The first generation's indirect atlas is the irradiance E the one-bounce solve produced. A
// second bounce estimates the light that the first bounce puts *back onto the surfaces*, so it is
// the same linear transport applied once more. Because the cache stores irradiance rather than
// radiance, the second generation at a texel is the first generation scaled by the surface's
// diffuse albedo and the two-sided transport factor, i.e. the extra energy the surface would have
// received had the first-bounce response been available while the probes were traced.
//
// Scalar reference form, per texel and per channel:
//
//   E2 = clamp(gain * albedo * E1, 0, max_radiance)
//
// The clamp is the firefly guard: it makes the injected total `E1 + E2` bounded by
// `E1 * (1 + gain)` for a white surface and by `max_radiance` after clamping, so no gain in
// [0, kGlintBounce2MaxGain] can make the series diverge. `albedo` is the texel albedo; passing a
// white furnace albedo of 1 is the worst case the energy test checks.
[[nodiscard]] Vec3 glint_bounce2_irradiance(const Vec3& first_generation_e, const Vec3& albedo,
                                            f32 gain, f32 max_radiance);

// Total indirect the cache reports to consumers: the first generation plus the gained second.
// A disabled bounce2 (gain 0 or an empty second-generation span) returns `first_generation_e`
// unchanged, which is what keeps the flag-off path byte-identical. The sum is clamped to
// `max_radiance` per channel.
[[nodiscard]] Vec3 glint_indirect_total(const Vec3& first_generation_e,
                                        const Vec3& second_generation_e, f32 gain,
                                        f32 max_radiance);

// Clamps a caller-supplied bounce-2 gain to [0, kGlintBounce2MaxGain]; NaN maps to the default.
[[nodiscard]] f32 glint_clamp_bounce2_gain(f32 gain);
// Final radiance from one texel.
[[nodiscard]] Vec3 glint_surface_texel_radiance(const GlintSurfaceTexel& texel);
// Selects the card whose face most directly faces `normal` and covers `world`. Mirrors the
// shader's glint_find_card; returns false when no card covers the point.
[[nodiscard]] bool glint_find_card_cpu(std::span<const GlintSurfaceCard> cards, const Vec3& world,
                                       const Vec3& normal, u32& out_card, Vec2& out_uv,
                                       f32& out_depth);
// Two-sided variant used by the P1 reflection fallback: when the front card does not cover the
// point, retry with the flipped normal so thin/back-facing trim still resolves through the cache.
[[nodiscard]] bool glint_find_card_two_sided_cpu(std::span<const GlintSurfaceCard> cards,
                                                 const Vec3& world, const Vec3& normal,
                                                 u32& out_card, Vec2& out_uv, f32& out_depth);
// Two-sided box test. Returns the exit face when the ray starts inside a thin box; the normal
// always faces the ray.
[[nodiscard]] bool glint_box_intersect_two_sided(const GlintBox& box, const Vec3& origin,
                                                 const Vec3& direction, f32 max_distance,
                                                 f32& out_distance, Vec3& out_normal);
// Temporal blend used by the reflection denoiser: a static input converges to `current` without
// overshoot. Exposed so the stability test does not need a device.
[[nodiscard]] Vec3 glint_denoise_reflection_cpu(const Vec3& history, const Vec3& current,
                                                f32 alpha = 0.12f);
// P1 radiosity denoise. `current` is the raw SH integration for one card's quarter-resolution
// atlas; the filter applies a 3 x 3 card-plane bilateral pass, then a clamped temporal blend with
// `history`. Non-finite inputs and outputs fall back to history and are clamped to [0, 64].
[[nodiscard]] std::vector<Vec3> glint_denoise_radiosity_cpu(
    std::span<const Vec3> current, std::span<const Vec3> history, u32 width, u32 height,
    f32 alpha, f32 variance_scale = 1.5f);

// ---------------------------------------------------------------------------------------------
// P1 denoise: edge-aware spatial filter and bounded temporal accumulation
// ---------------------------------------------------------------------------------------------

// Card-space surface sample used for the denoiser's depth/normal weights. `depth` is in metres
// along the card normal so the weight is resolution independent.
struct GlintSurfaceEdgeSample {
    Vec3 normal{0.0f, 0.0f, 1.0f};
    f32 depth = 0.0f;
};

struct GlintRadiosityDenoiseParams {
    f32 variance_scale = 1.5f;
    f32 history_weight = kGlintSurfaceDefaultHistory;
    // Depth/range and normal tolerances. Taps beyond these thresholds contribute almost nothing.
    f32 depth_scale = kGlintSurfaceDenoiseDepthScale;
    f32 normal_dot = kGlintSurfaceDenoiseNormalDot;
    // 0 = automatic (3 x 3 when the history is confident, 5 x 5 when young), 1 = 3 x 3, 2 = 5 x 5.
    u32 radius = 0;
    u32 history_cap = kGlintSurfaceDenoiseHistoryCap;
    // v2 opt-in. 0 keeps the v1
    // confidence<0.5 auto-radius rule. When > 0, the spatial filter is boosted
    // while the history is young using disocclusion factor:
    //   1 - saturate(NumFramesAccumulated / SpatialFilterMaxDisocclusionFrames)
    f32 spatial_filter_max_disocclusion_frames = 0.0f;
    // v2 opt-in. 0 keeps
    // `history_cap` unchanged. When > 0, the cap is scaled by
    // 1/sqrt(clamp(speed, 0.5, 8)) and halved while editing.
    f32 lighting_update_speed = 0.0f;
    bool editing = false;
};

struct GlintRadiosityDenoiseResult {
    std::vector<Vec3> values;
    // Frames of history represented by each value after this step. 0 means the history was reset.
    std::vector<u32> history_lengths;
};

// History confidence: 0 for a fresh sample, rising towards 1 as frames accumulate.
[[nodiscard]] f32 glint_history_confidence(u32 history_length);
// Bounded New-data weight: `max(1 - history_weight, 1 / (history_length + 1))`, clamped to
// [0.02, 1]. A confident history leans on the previous value; a reset history takes the new one.
[[nodiscard]] f32 glint_denoise_alpha(f32 history_weight, u32 history_length);

// spatial-denoise helpers:
//  - disocclusion = 1 - saturate(NumFramesAccumulated / MaxDisocclusionFrames).
//    A young history boosts the spatial filter; a converged one relies on variance.
//    `max_frames <= 0` disables the boost (returns 0).
//  - sample count = lerp(Base, 2 * Base, disocclusion) + 0.5, truncated to u32,
//    i.e. the kernel doubles its sampling while disoccluded.
//  - frame count packs into a UNorm as X / 32 and unpacks as X * 32.
[[nodiscard]] f32 glint_denoise_disocclusion_factor(u32 history_length,
                                                    f32 max_disocclusion_frames) noexcept;
[[nodiscard]] u32 glint_denoise_sample_count(u32 base_samples, f32 disocclusion_factor) noexcept;
[[nodiscard]] f32 glint_pack_num_frames(f32 frames) noexcept;
[[nodiscard]] f32 glint_unpack_num_frames(f32 packed) noexcept;
// Edge-aware spatial filter (depth/normal/luminance weights) plus bounded temporal accumulation.
// `surface` is one sample per indirect texel at `width x height`; an empty span disables the
// depth/normal weights, which reproduces the flat 3 x 3 filter. A luminance jump above
// `history_reset` or a zero history length resets the accumulation.
[[nodiscard]] GlintRadiosityDenoiseResult glint_denoise_radiosity_edges_cpu(
    std::span<const Vec3> current, std::span<const Vec3> history,
    std::span<const u32> history_lengths, std::span<const GlintSurfaceEdgeSample> surface,
    u32 width, u32 height, const GlintRadiosityDenoiseParams& params, f32 history_reset = 0.6f);

// Temporal accumulation of one card-space probe's four L1 coefficients. `previous` is the value
// already in the probe buffer, `current` the freshly traced SH. The new-data weight is
// `1 - config.history`; a recaptured card or a luminance jump above `config.history_reset`
// discards the history. This mirrors glint_surface_probe.comp.
[[nodiscard]] std::array<Vec3, 4> glint_blend_probe_radiosity_cpu(
    const std::array<Vec3, 4>& previous, const std::array<Vec3, 4>& current,
    const GlintSurfaceConfig& config, bool card_captured);

// ---------------------------------------------------------------------------------------------
// L2 diffuse injection
// ---------------------------------------------------------------------------------------------
//
// The card radiosity atlas stores irradiance E (the same units as the direct sun term). The IBL
// irradiance cube stores E/pi, so the injection converts by 1/pi and then applies the same
// `albedo * kD * E/pi * ao` weight the sky term uses. The two terms estimate the same integral:
// the L2 term REPLACES the sky term by `coverage`, never adds to it.

// `--glint-diffuse-weight` parser/validator: NaN maps to the default, otherwise clamped to [0, 1].
[[nodiscard]] f32 glint_clamp_diffuse_weight(f32 weight);

// Confidence before the user weight. `valid` is the surface texel validity, `page_level` 0 for a
// resident hi-res page and 1 for the parent-slot fallback. With the denoise bit the indirect
// history counter supplies temporal confidence (a fresh texel is 0 and falls back to the sky);
// without denoise the sample is treated as confident.
[[nodiscard]] f32 glint_diffuse_confidence(bool valid, u32 page_level, bool denoise,
                                           u32 history_length,
                                           f32 parent_confidence = kGlintDiffuseParentConfidence);

// Converts stored irradiance E to E/pi, clamping negatives, non-finite values and the firefly
// bound. A non-finite input returns zero so the caller's coverage test falls back to the sky.
[[nodiscard]] Vec3 glint_diffuse_irradiance(const Vec3& indirect_e, f32 max_radiance);

struct GlintDiffuseInjection {
    Vec3 diffuse;   // final diffuse ambient
    f32 coverage = 0.0f; // applied weight * confidence, in [0, 1]
    Vec3 irradiance; // injected E/pi after the weight (debug view)
};

// Blends the L2 bounce term into the diffuse ambient. `l2_indirect_e` is the card radiosity atlas
// value E, `sky_e_over_pi` is the IBL cube value, `kd` is the diffuse energy fraction from
// ibl_split_terms (zero for a metal). Disabled, zero coverage, a miss or a non-finite/negative
// sample returns `albedo * kd * sky * ao` unchanged.
[[nodiscard]] GlintDiffuseInjection glint_inject_diffuse(
    bool enabled, f32 weight, const Vec3& l2_indirect_e, f32 confidence,
    const Vec3& sky_e_over_pi, const Vec3& albedo, f32 kd, f32 ao,
    f32 max_radiance = kGlintMaxRayRadiance);

// ---------------------------------------------------------------------------------------------
// GPU records (std140/std430-compatible)
// ---------------------------------------------------------------------------------------------

struct GlintGpuSurfaceCard {
    f32 center[4]{}; // xyz centre, w facing
    f32 axis_u[4]{}; // xyz unit axis, w extent_u
    f32 axis_v[4]{}; // xyz unit axis, w extent_v
    f32 extents[4]{}; // depth, area, instance_count, page_size
};
static_assert(sizeof(GlintGpuSurfaceCard) == 64, "GlintGpuSurfaceCard must be 64 bytes");

struct GlintGpuSurfacePage {
    u32 physical = kGlintSurfaceInvalidPage;
    u32 physical_xy = 0; // x | y << 16
    u32 parent = 0;
    u32 parent_xy = 0; // x | y << 16
    u32 meta = 0;      // slot | level << 8 | flags << 16
    u32 card = 0;
    u32 last_used = 0;
    u32 reserved = 0;
};
static_assert(sizeof(GlintGpuSurfacePage) == 32, "GlintGpuSurfacePage must be 32 bytes");

// L2 diffuse injection block. The deferred pass uses set 6 binding 8 so the L1 probe block stays
// untouched; a zeroed block means disabled and the shader returns the sky term.
struct GlintGpuDiffuseParams {
    f32 params[4]{}; // x weight, y max radiance, z parent confidence, w reserved
    u32 config[4]{}; // x card count, y indirect size, z page size, w flags (bit 0 denoise)
};
static_assert(sizeof(GlintGpuDiffuseParams) == 32, "GlintGpuDiffuseParams must be 32 bytes");

// Per-frame block shared by the cache, radiosity and reflection shaders. The layout is part of
// the shader contract in glint_surface.glsl; keep the offsets in sync with the static_asserts.
struct GlintGpuSurfaceParams {
    f32 camera_position[4]{}; // xyz, frame
    f32 view[16]{};            // column-major
    f32 projection[16]{};      // column-major
    f32 inverse_projection[16]{}; // column-major
    f32 inverse_view_projection[16]{}; // column-major; same matrix as the deferred view UBO
    f32 previous_view_projection[16]{}; // column-major
    f32 sun_direction[4]{};    // xyz, max_ray_radiance
    f32 sun_color[4]{};        // rgb, unused
    f32 ambient[4]{};          // rgb, max_distance
    u32 atlas[4]{};            // pages per axis, page size, parent slot size, parent slots
    u32 counts[4]{};           // card count, capture count, debug view, flags
    u32 tracing[4]{};          // probe spacing, probes per axis, indirect size, hi page count
    f32 misc[4]{};             // radiosity alpha, reflection intensity, max roughness, exposure
    u32 viewport[4]{};         // full width, full height, half width, half height
    u32 radiosity[4]{};        // first card, card count this frame, reserved, reserved
    // Second-bounce radiosity controls (glint-bounce2). `gain` is the fraction of the second light
    // generation added to the first; `max` is the firefly ceiling shared with sun_direction.w. The
    // remaining two words are reserved so a future stage can extend the lane without moving the
    // capture list.
    f32 secondary[4]{};        // gain, max radiance, reserved, reserved
    // Card indices captured this frame, filled by the CPU residency manager. The shader reads at
    // most `counts.y` of them; the residency planner must never submit more than the array size.
    u32 capture[kGlintSurfaceCaptureListCapacity]{};
};
static_assert(sizeof(GlintGpuSurfaceParams) == 752, "GlintGpuSurfaceParams layout changed");
static_assert(offsetof(GlintGpuSurfaceParams, view) == 16, "view offset");
static_assert(offsetof(GlintGpuSurfaceParams, projection) == 80, "projection offset");
static_assert(offsetof(GlintGpuSurfaceParams, inverse_projection) == 144, "inverse offset");
static_assert(offsetof(GlintGpuSurfaceParams, inverse_view_projection) == 208,
              "inverse VP offset");
static_assert(offsetof(GlintGpuSurfaceParams, previous_view_projection) == 272,
              "previous VP offset");
static_assert(offsetof(GlintGpuSurfaceParams, sun_direction) == 336, "sun direction offset");
static_assert(offsetof(GlintGpuSurfaceParams, sun_color) == 352, "sun color offset");
static_assert(offsetof(GlintGpuSurfaceParams, ambient) == 368, "ambient offset");
static_assert(offsetof(GlintGpuSurfaceParams, atlas) == 384, "atlas offset");
static_assert(offsetof(GlintGpuSurfaceParams, counts) == 400, "counts offset");
static_assert(offsetof(GlintGpuSurfaceParams, tracing) == 416, "tracing offset");
static_assert(offsetof(GlintGpuSurfaceParams, misc) == 432, "misc offset");
static_assert(offsetof(GlintGpuSurfaceParams, viewport) == 448, "viewport offset");
static_assert(offsetof(GlintGpuSurfaceParams, radiosity) == 464, "radiosity offset");
static_assert(offsetof(GlintGpuSurfaceParams, secondary) == 480, "secondary offset");
static_assert(offsetof(GlintGpuSurfaceParams, capture) == 496, "capture list offset");

// ---------------------------------------------------------------------------------------------
// Retired-resource ring
// ---------------------------------------------------------------------------------------------

// One replacement generation of GPU objects. `rhi::Buffer` destroys its Vulkan handle in the
// destructor, so a batch may only be dropped after every submission that recorded with it has
// retired. `recorded_frame` is the newest frame index that could still read the batch.
struct GlintRetiredBatch {
    u64 recorded_frame = 0;
    u64 bytes = 0;    // resident bytes held by `buffers`, for diagnostics
    u64 sequence = 0; // assigned by GlintSurfaceRetireRing; stable ordering for tests/reporting
    std::vector<std::unique_ptr<rhi::Buffer>> buffers;
    std::vector<std::unique_ptr<rhi::DescriptorSet>> sets;

    [[nodiscard]] bool empty() const { return buffers.empty() && sets.empty(); }
};

struct GlintSurfaceRetireStats {
    u64 retired_batches = 0; // batches handed to the ring
    u64 destroyed_batches = 0;
    u64 retired_bytes = 0;
    u64 destroyed_bytes = 0;
};

// Slot-keyed retirement ring for GPU objects replaced when the cache is reconfigured or its
// bindings change.
//
// Batches live in the bucket of the frame slot that last recorded with them. `collect()` takes a
// completion predicate (Device::frame_completed in production, a simulated fence timeline in the
// unit tests) and destroys a batch only when that slot's submission has retired. No wait and no
// vkDeviceWaitIdle is issued, so a replacement costs one poll per pending bucket rather than a
// pipeline stall. `clear()` is the only unconditional path and is reserved for teardown after
// Device::wait_idle() or a device-loss reset.
class GlintSurfaceRetireRing {
public:
    void reset(u32 slot_count);
    [[nodiscard]] u32 slot_count() const { return static_cast<u32>(slots_.size()); }

    // Moves `batch` into the bucket of the slot that recorded `recorded_frame`.
    void retire(u64 recorded_frame, GlintRetiredBatch batch);

    // Destroys every batch whose last recording submission has retired. Returns the batch count.
    template <typename FrameCompleted>
    usize collect(FrameCompleted&& completed) {
        usize destroyed = 0;
        for (Slot& slot : slots_) {
            for (auto it = slot.batches.begin(); it != slot.batches.end();) {
                if (!completed(it->recorded_frame)) {
                    ++it;
                    continue;
                }
                GlintRetiredBatch& batch = *it;
                if (destroy_observer_) {
                    destroy_observer_(batch);
                }
                stats_.destroyed_batches += 1;
                stats_.destroyed_bytes += batch.bytes;
                last_destroyed_frame_ = batch.recorded_frame;
                ++destroyed;
                it = slot.batches.erase(it);
            }
        }
        return destroyed;
    }

    // Destroys every pending batch immediately. Only call when the device is idle.
    void clear();

    [[nodiscard]] usize pending_batches() const;
    [[nodiscard]] u64 pending_bytes() const;
    [[nodiscard]] const GlintSurfaceRetireStats& stats() const { return stats_; }
    [[nodiscard]] u64 last_destroyed_frame() const { return last_destroyed_frame_; }

    // Test hook: invoked with each batch immediately before its objects are destroyed. Production
    // leaves this empty; `stats()` is enough for logging there.
    void set_destroy_observer(std::function<void(const GlintRetiredBatch&)> observer) {
        destroy_observer_ = std::move(observer);
    }

private:
    struct Slot {
        std::vector<GlintRetiredBatch> batches;
    };

    std::vector<Slot> slots_;
    GlintSurfaceRetireStats stats_{};
    u64 next_sequence_ = 0;
    u64 last_destroyed_frame_ = 0;
    std::function<void(const GlintRetiredBatch&)> destroy_observer_;
};

// ---------------------------------------------------------------------------------------------
// GPU cache build pass
// ---------------------------------------------------------------------------------------------

class GlintSurfaceCachePass {
public:
    static constexpr u32 kCaptureSet = 0;
    static constexpr u32 kLightSet = 0;
    static constexpr u32 kProbeSet = 0;

    GlintSurfaceCachePass();
    ~GlintSurfaceCachePass();
    GlintSurfaceCachePass(const GlintSurfaceCachePass&) = delete;
    GlintSurfaceCachePass& operator=(const GlintSurfaceCachePass&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& capture_shader,
                              const std::filesystem::path& mip_shader,
                              const std::filesystem::path& light_shader,
                              const std::filesystem::path& probe_shader,
                              const std::filesystem::path& integrate_shader,
                              const std::filesystem::path& denoise_shader = {},
                              // Optional second-bounce shader. Empty leaves the lane compiled out
                              // even when --glint-bounce2 is requested, matching how an empty
                              // denoise path disables the denoiser.
                              const std::filesystem::path& bounce2_shader = {});
    void destroy();
    [[nodiscard]] bool valid() const;

    // Replaces the box proxy list after configure(). Content edits only: the card set is not
    // rebuilt, so a box that moves or resizes invalidates nothing (its cards keep capturing the old
    // faces) - reconfigure for geometry changes, and the box count must stay the same. Every card
    // whose capture can see a box with a changed albedo or emissive is marked for re-capture on the
    // next update_frame(), which is how an animated emissive (the --lava pulse) reaches the surface
    // atlas one frame after the edit. The box buffer is host-visible storage written in place,
    // mirroring the local-light block's once-per-frame upload.
    [[nodiscard]] bool update_boxes(std::span<const GlintBox> boxes);

    // Builds card/page buffers and allocates the atlas. Safe to call when the scene changes;
    // repeated calls with the same inputs are cheap and keep residency state.
    [[nodiscard]] bool configure(const GlintSurfaceConfig& config,
                                 std::span<const GlintSurfaceCard> cards,
                                 std::span<const GlintBox> boxes, const GlintVolume& volume,
                                 const GlintSun& sun);
    void update_frame(const GlintSurfaceConfig& config, const Vec3& camera_position,
                      const Mat4& view, const Mat4& projection, u64 frame_index,
                      const rhi::Buffer* probe_volume_block,
                      std::span<const GlintSurfaceFeedback> feedback = {});
    // Replaces the page table. Call before recording the frame with the new table: the CPU table
    // is staged for the current slot and the recorded copy runs at the start of the frame. No
    // native buffer, atlas or descriptor set is replaced here; those are retired through the ring
    // only when configure() or set_probe_resources() rebuilds them.
    void set_residency(GlintSurfaceResidencyPlan plan);
    // Binds the L1 probe resources used as fallback radiance. Safe before or after configure.
    void set_probe_resources(const rhi::Texture* irradiance, const rhi::Texture* depth,
                             const rhi::Buffer* state);

    // Adds capture, parent mip, lighting, probe trace and integration passes. Returns the
    // imported surface/probe/indirect buffers as graph-visible handles (storage buffers are
    // external to the graph, so these are side-effect only).
    // `probe_irradiance`/`probe_depth` are the L1 atlases read as fallback radiance. They are
    // declared as reads so the graph inserts General -> ShaderRead before the build passes.
    // The near-field gather (lane B stage 2) reads the card's own surface atlas, so it needs no extra
    // graph resource: enabling it only changes the parameters the second-bounce pass reads.
    [[nodiscard]] bool add_to_graph(FrameGraph& graph,
                                    TextureHandle probe_irradiance = FrameGraph::kInvalid,
                                    TextureHandle probe_depth = FrameGraph::kInvalid);

    // Viewport the surface cache reports in `GlintGpuSurfaceParams::viewport`. No surface-cache
    // shader reads it today; the field is filled with the real frame size so the shared push
    // constant block stays truthful for every pass family that includes glint_surface.glsl
    // (GlintReflections reads the same block and needs the real sizes). The near-field gather works
    // in card space and needs no screen size.
    void set_viewport(u32 width, u32 height) {
        viewport_width_ = width;
        viewport_height_ = height;
    }

    // Uploads the packed local lights the radiosity solve adds on top of the sun (GIP-5). Call it
    // once per frame before the graph records the surface-cache passes; `count` 0 is the lane-off
    // state and leaves every consumer byte-identical.
    [[nodiscard]] bool write_local_lights(const GlintLocalLightsGpu& lights);

    [[nodiscard]] const rhi::Buffer* cards_buffer() const { return cards_.get(); }
    [[nodiscard]] const rhi::Buffer* pages_buffer() const { return pages_.get(); }
    [[nodiscard]] const rhi::Buffer* boxes_buffer() const { return boxes_.get(); }
    [[nodiscard]] const rhi::Buffer* surface_buffer() const { return surface_.get(); }
    [[nodiscard]] const rhi::Buffer* indirect_buffer() const { return indirect_.get(); }
    // Second-generation indirect texels (the glint-bounce2 lane). Null while the lane is off, in
    // which case a consumer must fall back to the first generation - which is also exactly what a
    // zero gain in the params produces, so the two are interchangeable.
    [[nodiscard]] const rhi::Buffer* bounce2_buffer() const { return indirect_bounce2_.get(); }
    // The packed local-light block (GIP-5). Null until the frame resources exist. Consumers that
    // include glint_surface.glsl need it bound at set 0 binding 18 even when the lane is off, because
    // the block is declared unconditionally.
    [[nodiscard]] const rhi::Buffer* local_lights_buffer() const { return local_lights_.get(); }
    [[nodiscard]] const rhi::Buffer* probe_buffer() const { return probes_.get(); }
    [[nodiscard]] const rhi::Texture* probe_irradiance() const { return probe_irradiance_; }
    [[nodiscard]] const rhi::Texture* probe_depth() const { return probe_depth_; }
    [[nodiscard]] const rhi::Buffer* probe_state_buffer() const { return probe_state_; }
    [[nodiscard]] const GlintSurfaceConfig& config() const { return config_; }
    [[nodiscard]] const std::vector<GlintSurfaceCard>& cards() const { return cards_cpu_; }
    [[nodiscard]] u32 box_count() const { return static_cast<u32>(boxes_cpu_.size()); }
    [[nodiscard]] const std::vector<GlintSurfacePage>& pages() const { return pages_cpu_; }
    [[nodiscard]] const GlintSurfaceResidencyPlan& plan() const { return plan_; }
    // Cards scheduled for capture by the most recent update_frame(). A card leaves this list only
    // after record_capture() dispatches it; a culled capture pass leaves the list intact for the
    // next frame. Exposed for deterministic retry/no-double-capture tests.
    [[nodiscard]] const std::vector<u32>& capture_cards() const { return capture_list_; }
    // Retirement diagnostics. `pending_*` counts substituted GPU objects waiting for their
    // recording slot's fence; the pass destroys them in a later update_frame() without waiting.
    [[nodiscard]] const GlintSurfaceRetireStats& retire_stats() const { return retire_.stats(); }
    [[nodiscard]] usize pending_retirements() const { return retire_.pending_batches(); }
    [[nodiscard]] u64 pending_retired_bytes() const { return retire_.pending_bytes(); }
    // Number of recorded page-table copies. A residency change bumps this once; no native buffer
    // or descriptor set is replaced by the change.
    [[nodiscard]] u64 page_table_uploads() const { return page_table_uploads_; }
    [[nodiscard]] u64 memory_bytes() const {
        return config_.total_bytes(static_cast<u32>(cards_cpu_.size()));
    }
    [[nodiscard]] bool enabled() const { return enabled_; }

    // Test hook: records the build passes directly, bypassing the graph.
    void record_build_passes(rhi::CommandList& commands);
    // Test hook: records the second-bounce dispatch alone. Runs after integration and before
    // denoise, so the denoise pass and every consumer see a complete pair of generations for the
    // same frame. A no-op when the lane is off, which keeps the flag-off frame identical. The
    // device gates use it to drive bounce 2 against a controlled atlas without re-running capture.
    void record_bounce2(rhi::CommandList& commands);

private:
    struct FrameSlot {
        std::unique_ptr<rhi::Buffer> params;
        // Host-visible snapshot of the page table for this slot. The shared device-local table is
        // refreshed from it at the start of the slot's recorded commands, so the previous
        // submission never observes a host write to the same buffer.
        std::unique_ptr<rhi::Buffer> page_staging;
        u64 page_table_staged_version = 0;
        bool page_upload_pending = false;
        std::unique_ptr<rhi::DescriptorSet> set;
        // Integration writes the raw E into the scratch atlas when denoise is on, so the filter
        // pass can read a complete frame while the history atlas is only read for temporal.
        std::unique_ptr<rhi::DescriptorSet> integrate;
    };

    [[nodiscard]] bool create_pipelines(const std::filesystem::path& capture,
                                        const std::filesystem::path& mip,
                                        const std::filesystem::path& light,
                                        const std::filesystem::path& probe,
                                        const std::filesystem::path& integrate,
                                        const std::filesystem::path& denoise,
                                        const std::filesystem::path& bounce2);
    // Full table/atlas rebuild for configure(). Residency changes never reach this path: the
    // page table is a stable buffer updated by a recorded copy.
    [[nodiscard]] bool create_buffers();
    [[nodiscard]] bool create_slots();
    // Marks the CPU page table dirty and stages it into the current frame slot's host-visible
    // buffer. The copy into the shared device-local table is recorded in the frame's commands, so
    // every submission sees the table it was recorded with without a queue wait.
    void mark_page_table_changed();
    void stage_page_table();
    void record_page_table_upload(rhi::CommandList& commands);
    // Moves replaced GPU objects into the retirement ring. `all_buffers` takes the card/box
    // tables and all atlases (reconfigure); `take_sets` moves every per-slot descriptor set.
    // Nothing is destroyed here.
    void retire_gpu_resources(u64 recorded_frame, bool all_buffers, bool take_sets);
    void collect_retired_resources();
    void upload_capture_list();
    void record_capture(rhi::CommandList& commands);
    void record_mip(rhi::CommandList& commands);
    void record_light(rhi::CommandList& commands);
    void record_probe(rhi::CommandList& commands);
    void record_integrate(rhi::CommandList& commands);
    void record_denoise(rhi::CommandList& commands);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Pipeline> capture_pipeline_;
    std::unique_ptr<rhi::Pipeline> mip_pipeline_;
    std::unique_ptr<rhi::Pipeline> light_pipeline_;
    std::unique_ptr<rhi::Pipeline> probe_pipeline_;
    std::unique_ptr<rhi::Pipeline> integrate_pipeline_;
    std::unique_ptr<rhi::Pipeline> denoise_pipeline_;
    // Second-bounce pipeline. Null when the lane is off or the shader is missing; record_bounce2
    // and the binding pass then leave the bounce2 buffer at its zeroed state.
    std::unique_ptr<rhi::Pipeline> bounce2_pipeline_;
    std::unique_ptr<rhi::Sampler> point_sampler_;
    std::unique_ptr<rhi::Sampler> linear_sampler_;
    // 1x1 marker imported into the FrameGraph so the storage-buffer build passes stay live.
    std::unique_ptr<rhi::Texture> marker_;
    std::unique_ptr<rhi::Texture> empty_probe_texture_;
    u32 viewport_width_ = 0;
    u32 viewport_height_ = 0;
    std::unique_ptr<rhi::Buffer> empty_probe_volume_;
    std::unique_ptr<rhi::Buffer> empty_probe_state_;

    std::unique_ptr<rhi::Buffer> cards_;
    std::unique_ptr<rhi::Buffer> pages_;
    std::unique_ptr<rhi::Buffer> boxes_;
    std::unique_ptr<rhi::Buffer> surface_;
    std::unique_ptr<rhi::Buffer> indirect_;
    std::unique_ptr<rhi::Buffer> indirect_scratch_;
    // Second-generation indirect atlas. Always allocated and bound so the descriptor set layout is
    // stable, so only the writer is gated on the lane being on.
    std::unique_ptr<rhi::Buffer> indirect_bounce2_;
    std::unique_ptr<rhi::Buffer> local_lights_;
    std::unique_ptr<rhi::Buffer> probes_;
    std::vector<FrameSlot> slots_;
    GlintSurfaceRetireRing retire_;

    const rhi::Texture* probe_irradiance_ = nullptr;
    const rhi::Texture* probe_depth_ = nullptr;
    const rhi::Buffer* probe_volume_ = nullptr;
    const rhi::Buffer* probe_state_ = nullptr;

    GlintSurfaceConfig config_{};
    GlintVolume volume_{};
    GlintSun sun_{};
    std::vector<GlintSurfaceCard> cards_cpu_;
    std::vector<GlintBox> boxes_cpu_;
    std::vector<GlintSurfacePage> pages_cpu_;
    GlintSurfaceResidency residency_{};
    GlintSurfaceResidencyPlan plan_{};
    std::vector<u32> capture_list_;
    std::vector<u32> sorted_cards_;
    u64 page_table_version_ = 0;
    u64 page_table_uploads_ = 0;
    Vec3 camera_{};
    Mat4 view_ = Mat4::identity();
    Mat4 projection_ = Mat4::identity();
    Mat4 previous_view_projection_ = Mat4::identity();
    u64 frame_index_ = 0;
    bool enabled_ = false;
};

} // namespace whale::renderer





