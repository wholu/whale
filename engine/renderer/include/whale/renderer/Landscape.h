#pragma once

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Frustum.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/terrain/PageProvider.h"
#include "whale/terrain/PageStreamer.h"
#include "whale/terrain/PagedHeightfield.h"

#include <array>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace whale::renderer {

// Landscape/foliage constants shared by the CPU mesh builder, the material UBO contract and
// the GLSL shaders. The 64 m tile is the same granularity as the renderer2 specification
// (docs/design/renderer2-spec.md section 5) and matches the four-layer terrain material in
// resources/WickedEngine (MATERIAL_BASE/SLOPE/LOW_ALTITUDE/HIGH_ALTITUDE).
inline constexpr u32 kLandscapeLayerCount = 4;
inline constexpr f32 kLandscapeChunkSize = 64.0f;
inline constexpr u32 kLandscapeDefaultChunks = 16; // 16 * 64 m = 1 km
inline constexpr u32 kLandscapeDefaultQuads = 32;
inline constexpr f32 kLandscapeDefaultHeightScale = 14.0f;
inline constexpr u32 kLandscapeMaxLodStep = 8;

// One splat layer. Colours are linear tints multiplied with the layer texture; the shader
// keeps the texture alpha out of the lighting path so a missing texture degrades to a tint.
struct LandscapeLayer {
    Vec4 color{0.62f, 0.68f, 0.45f, 0.92f}; // rgb tint, a = roughness
    Vec2 uv_scale{1.0f, 1.0f};
    f32 metallic = 0.0f;
    f32 specular = 0.35f;
    f32 height_bias = 0.5f; // reserved for height-blended transitions
    f32 reserved = 0.0f;
};

struct LandscapeDesc {
    u32 chunks_x = kLandscapeDefaultChunks;
    u32 chunks_z = kLandscapeDefaultChunks;
    f32 chunk_size = kLandscapeChunkSize;
    u32 quads_per_chunk = kLandscapeDefaultQuads; // even; LOD steps divide it
    f32 height_scale = kLandscapeDefaultHeightScale;
    // Minimum corner of the landscape in world space. The default centres a 1 km terrain on
    // the origin so a camera at (0, y, 0) is at the middle of the heightfield.
    Vec3 origin{-512.0f, 0.0f, -512.0f};
    std::array<LandscapeLayer, kLandscapeLayerCount> layers{};
};

[[nodiscard]] LandscapeDesc default_landscape_desc();

// The renderer uses the same paged heightfield as collision and navigation. `Heightfield` is
// the existing component name kept as an alias so callers do not grow a second terrain type.
using Heightfield = terrain::PagedHeightfield;

struct LandscapePageStats {
    u32 stored_pages = 0;
    u32 resident_pages = 0;
    u32 page_requests = 0;
    u32 page_fallbacks = 0;
    u64 page_bytes = 0;
    u64 evictions = 0;
    // Asynchronous provider stream. These are cumulative for the streamer's lifetime so a
    // capture can report request/commit/fallback counts and the commit cost.
    bool async_enabled = false;
    u64 async_requests = 0;
    u64 async_commits = 0;
    u64 async_cancelled = 0;
    u64 async_failures = 0;
    u32 async_pending = 0;
    f64 async_last_commit_ms = 0.0;
    f64 async_total_commit_ms = 0.0;
    f64 async_max_decode_ms = 0.0;
};

// Four normalized weights per height sample, packed as RGBA8. Weight 0 is grass/base, 1 is
// rock/slope, 2 is low-altitude dirt, 3 is high-altitude snow (WickedEngine's terrain material
// order). Paint operations keep every texel normalized.
class SplatMap {
public:
    struct SnapshotData {
        u32 width = 0;
        u32 height = 0;
        std::vector<u8> weights;
    };

    void create(u32 width, u32 height);
    void clear(u32 default_layer = 0);
    [[nodiscard]] bool valid() const { return width_ != 0 && height_ != 0 && !weights_.empty(); }
    [[nodiscard]] u32 width() const { return width_; }
    [[nodiscard]] u32 height() const { return height_; }
    [[nodiscard]] std::span<const u8> data() const { return weights_; }
    [[nodiscard]] std::span<u8> data() { return weights_; }

    [[nodiscard]] Vec4 weights_at(u32 x, u32 z) const;
    void set_weights(u32 x, u32 z, const Vec4& weights);
    [[nodiscard]] Vec4 sample(f32 grid_x, f32 grid_z) const;

    // Slope/altitude classification used when a heightfield is generated. Flat ground becomes
    // grass, steep faces rock, low ground dirt and high peaks snow.
    void classify_from_heightfield(const Heightfield& heightfield);
    // Adds `strength` to `layer` inside a radial brush and removes the remainder from the other
    // layers proportionally. Returns true when anything changed.
    bool paint_weight(f32 grid_x, f32 grid_z, f32 radius, f32 strength, u32 layer);

private:
    void normalize_texel(u32 x, u32 z);

    u32 width_ = 0;
    u32 height_ = 0;
    std::vector<u8> weights_;
};

// Interleaved terrain vertex consumed by shaders/glsl/landscape.vert. The splat weight is
// per-vertex so the fragment shader needs one normalized vec4 lookup instead of a second
// texture fetch.
struct TerrainVertex {
    Vec3 position;
    Vec3 normal;
    Vec2 uv;
    Vec4 splat{0.0f, 0.0f, 0.0f, 0.0f};
};

static_assert(sizeof(TerrainVertex) == 48, "TerrainVertex must stay 48 bytes");
static_assert(offsetof(TerrainVertex, position) == 0);
static_assert(offsetof(TerrainVertex, normal) == 12);
static_assert(offsetof(TerrainVertex, uv) == 24);
static_assert(offsetof(TerrainVertex, splat) == 32);

struct TerrainMesh {
    std::vector<TerrainVertex> vertices;
    std::vector<u32> indices;
    u32 chunk_x = 0;
    u32 chunk_z = 0;
    u32 lod_step = 1;
    AABB bounds{};

    [[nodiscard]] u32 triangle_count() const { return static_cast<u32>(indices.size() / 3); }
};

struct ChunkDraw {
    u32 chunk_x = 0;
    u32 chunk_z = 0;
    u32 lod_step = 1;
    f32 distance = 0.0f;
};

// One quadtree node selected for a frame. `level` is the height-page mip level: level 0 is a
// single 64-quad page, level 1 covers 2 x 2 base pages, and so on. The node's mesh is built
// from the same paged samples that collision and navigation read.
struct LandscapeNode {
    u32 level = 0;
    u32 page_x = 0;
    u32 page_z = 0;
    f32 distance = 0.0f;
    f32 screen_error_px = 0.0f;
    bool page_resident = false;
    AABB bounds{};

    [[nodiscard]] terrain::PageKey page_key() const noexcept {
        return terrain::PageKey{level, static_cast<i32>(page_x), static_cast<i32>(page_z)};
    }
};

struct LandscapeLodSettings {
    // Quadtree refinement stops once the projected geometric error is below this many pixels.
    f32 max_screen_error_px = 2.0f;
    f32 vertical_fov_radians = 1.0471975512f; // 60 degrees
    u32 viewport_height = 720;
    // Per-frame budgets. Refinement stops (emitting the current coarser node) when either is
    // reached, so a frame can never request an unbounded number of pages or draws.
    u32 max_nodes = 256;
    u32 max_page_requests = 96;
    // Frame-budgeted async commit: pages installed into the resident set per selection. Zero
    // disables async commits for this call (requests are still issued when a streamer exists).
    u32 max_page_commits = 16;
    // Optional hard floor; nodes are never refined past this level even if the error is larger.
    u32 min_level = 0;
};

struct LandscapeLodResult {
    std::vector<LandscapeNode> nodes;
    u32 page_requests = 0;
    u32 page_fallbacks = 0;
};

// GPU-less landscape description. Chunk meshes are built on demand; the sample uploads the
// visible ones into rhi::Mesh instances. Keeping the CPU mesh builder independent of the RHI
// lets the headless tests verify geometry, seams, LOD and budgets without a Vulkan device.
class Landscape {
public:
    [[nodiscard]] bool create(const LandscapeDesc& desc);
    void generate_demo(u32 seed = 1337);
    void destroy();

    [[nodiscard]] bool valid() const { return desc_.chunks_x != 0 && heightfield_.valid(); }
    [[nodiscard]] const LandscapeDesc& desc() const { return desc_; }
    [[nodiscard]] const Heightfield& heightfield() const { return heightfield_; }
    [[nodiscard]] const SplatMap& splat() const { return splat_; }
    [[nodiscard]] Heightfield& heightfield() { return heightfield_; }
    [[nodiscard]] SplatMap& splat() { return splat_; }

    [[nodiscard]] u32 chunks_x() const { return desc_.chunks_x; }
    [[nodiscard]] u32 chunks_z() const { return desc_.chunks_z; }
    [[nodiscard]] u32 chunk_count() const { return desc_.chunks_x * desc_.chunks_z; }
    [[nodiscard]] f32 total_size_x() const { return static_cast<f32>(desc_.chunks_x) * desc_.chunk_size; }
    [[nodiscard]] f32 total_size_z() const { return static_cast<f32>(desc_.chunks_z) * desc_.chunk_size; }

    [[nodiscard]] Vec3 chunk_origin(u32 chunk_x, u32 chunk_z) const;
    [[nodiscard]] AABB chunk_bounds(u32 chunk_x, u32 chunk_z) const;
    [[nodiscard]] AABB world_bounds() const;
    // Single authoritative sampling path. Rendering, collision and navigation call these.
    [[nodiscard]] terrain::TerrainSample sample_terrain(f32 world_x, f32 world_z) const;
    [[nodiscard]] f32 height_at(f32 world_x, f32 world_z) const;
    [[nodiscard]] Vec3 normal_at(f32 world_x, f32 world_z) const;
    [[nodiscard]] Vec4 splat_at(f32 world_x, f32 world_z) const;
    // Returns false when the point is outside the landscape footprint.
    [[nodiscard]] bool contains(f32 world_x, f32 world_z) const;

    [[nodiscard]] TerrainMesh build_chunk_mesh(u32 chunk_x, u32 chunk_z, u32 lod_step = 1) const;
    // Quadtree node mesh. `level` selects the height-page mip, and the 64-quad page grid is
    // sampled through the paged field so neighbouring nodes share exact border heights.
    [[nodiscard]] TerrainMesh build_page_mesh(u32 level, u32 page_x, u32 page_z) const;

    // Screen-error quadtree over the page grid. Refines while the projected geometric error
    // exceeds `max_screen_error_px`, subject to the per-frame node/page budgets.
    [[nodiscard]] LandscapeLodResult select_lod_nodes(const Frustum& frustum, const Vec3& camera_position,
                                                      const LandscapeLodSettings& settings) const;

    // Legacy chunk interface, kept for the foliage/vegetation cell mapping. It is implemented
    // on top of the same paged sampling path.
    [[nodiscard]] u32 select_lod(u32 chunk_x, u32 chunk_z, const Vec3& camera_position,
                                 std::span<const f32> lod_distances = {}) const;
    void cull_chunks(const Frustum& frustum, const Vec3& camera_position, std::vector<ChunkDraw>& draws,
                     std::span<const f32> lod_distances = {}) const;

    [[nodiscard]] LandscapePageStats page_stats() const;

    // Async page provider. `authoritative` makes the provider the backing store for every page
    // that is not in the in-memory edited table. Quadtree selection requests missing pages
    // through a bounded worker queue and commits decoded pages at the start of the next
    // selection (or in pump_page_stream). Sampling before a commit falls back to the nearest
    // resident ancestor.
    [[nodiscard]] bool set_page_provider(std::shared_ptr<terrain::PageProvider> provider,
                                         bool authoritative = true,
                                         const terrain::PageStreamConfig& config = {});
    void clear_page_provider();
    [[nodiscard]] bool async_streaming() const noexcept { return streamer_ != nullptr; }
    // Installs up to `budget` decoded pages. Main thread only. Returns the number installed.
    u32 pump_page_stream(u32 budget);
    // True while the worker queue, in-flight reads or decoded results are non-empty.
    [[nodiscard]] bool stream_pending() const;

private:
    void refine_node(const Frustum& frustum, const Vec3& camera_position,
                     const LandscapeLodSettings& settings, u32 level, u32 page_x, u32 page_z,
                     LandscapeLodResult& result) const;
    // Shared by select_lod() and cull_chunks() so a chunk's bounds are computed once.
    [[nodiscard]] u32 select_lod_for_bounds(const AABB& bounds, const Vec3& camera_position,
                                            std::span<const f32> lod_distances) const;

    LandscapeDesc desc_{};
    mutable Heightfield heightfield_{};
    SplatMap splat_{};
    mutable u32 frame_page_requests_ = 0;
    mutable u32 frame_page_fallbacks_ = 0;
    // Declared after `heightfield_` so implicit destruction tears the workers down first.
    mutable std::unique_ptr<terrain::AsyncPageStreamer> streamer_;
    terrain::PageStreamConfig stream_config_{};
};

// std140 layout shared with shaders/glsl/landscape.frag. Four tinted layers and their PBR
// response; the splat weights arrive from the vertex stream.
struct LandscapeMaterialUniforms {
    alignas(16) Vec4 layer_color[kLandscapeLayerCount]{
        Vec4{0.62f, 0.68f, 0.45f, 0.92f}, Vec4{0.48f, 0.46f, 0.43f, 0.86f}, Vec4{0.45f, 0.35f, 0.24f, 0.94f},
        Vec4{0.88f, 0.90f, 0.94f, 0.72f}};
    alignas(16) Vec4 layer_params[kLandscapeLayerCount]{
        Vec4{1.00f, 0.0f, 0.35f, 0.50f}, Vec4{0.55f, 0.0f, 0.25f, 0.50f}, Vec4{1.35f, 0.0f, 0.30f, 0.50f},
        Vec4{0.40f, 0.0f, 0.15f, 0.50f}};
    alignas(16) Vec4 splat_params{static_cast<f32>(kLandscapeLayerCount), 0.18f, 0.65f, 0.0f};
    alignas(16) Vec4 terrain_params{kLandscapeChunkSize, kLandscapeDefaultHeightScale, 2.0f, 0.0f};
};

static_assert(sizeof(LandscapeMaterialUniforms) == 160,
              "LandscapeMaterialUniforms must match the 160-byte std140 block");
static_assert(offsetof(LandscapeMaterialUniforms, layer_color) == 0);
static_assert(offsetof(LandscapeMaterialUniforms, layer_params) == 64);
static_assert(offsetof(LandscapeMaterialUniforms, splat_params) == 128);
static_assert(offsetof(LandscapeMaterialUniforms, terrain_params) == 144);

[[nodiscard]] LandscapeMaterialUniforms make_landscape_material(const LandscapeDesc& desc);

// Editor paint stub. R7 ships the data path (sculpt + splat painting + undo); E6 wraps it in
// the brush UI, preview decal and per-stroke transactions. A stroke snapshots the complete
// heightfield and splat map; the stub keeps at most `max_undo` snapshots.
class LandscapeEditSession {
public:
    explicit LandscapeEditSession(Landscape& landscape, u32 max_undo = 8);

    void begin_stroke();
    bool sculpt(f32 world_x, f32 world_z, f32 radius, f32 strength, f32 delta_height);
    bool paint(f32 world_x, f32 world_z, f32 radius, f32 strength, u32 layer);
    void end_stroke();
    [[nodiscard]] bool undo();
    [[nodiscard]] bool can_undo() const { return !undo_.empty(); }
    [[nodiscard]] u32 undo_depth() const { return static_cast<u32>(undo_.size()); }
    [[nodiscard]] u32 stroke_count() const { return strokes_; }

private:
    struct Snapshot {
        // Encoded page blob. Keeping bytes rather than a copied PagedHeightfield avoids
        // copying the LRU iterator graph.
        std::vector<u8> heights;
        SplatMap::SnapshotData weights;
    };

    Landscape& landscape_;
    u32 max_undo_ = 8;
    u32 strokes_ = 0;
    bool stroke_open_ = false;
    bool stroke_dirty_ = false;
    std::vector<Snapshot> undo_;
};

// Combined frame budget used by tests and the sample. The 1 km/50k gate from the lane brief is
// expressed as data volume and draw-call limits; the M28 harness owns wall-clock measurements.
struct LandscapeBudget {
    u32 max_visible_chunks = 256;
    u32 max_draw_calls = 400;
    u32 max_terrain_triangles = 900000;
    u32 max_foliage_instances = 50000;
    f64 max_cull_ms = 16.0;
    // Paged terrain budgets. Zero disables the individual check.
    u32 max_page_requests = 96;
    u64 max_resident_page_bytes = 256ull * 1024ull * 1024ull;
    u32 max_resident_pages = 16384;
};

struct LandscapeFrameStats {
    u32 chunks_total = 0;
    u32 chunks_visible = 0;
    u32 terrain_triangles = 0;
    u32 foliage_instances = 0;
    u32 foliage_visible = 0;
    u32 draw_calls = 0;
    f64 cull_ms = 0.0;
    // Paged LOD evidence for the report and budget checks.
    u32 stored_pages = 0;
    u32 resident_pages = 0;
    u32 page_requests = 0;
    u32 page_fallbacks = 0;
    u32 max_lod_level = 0;
    u64 page_bytes = 0;
    u64 page_evictions = 0;
    // Async provider stream evidence for the report and capture log.
    bool async_enabled = false;
    u64 async_requests = 0;
    u64 async_commits = 0;
    u64 async_cancelled = 0;
    u64 async_failures = 0;
    u32 async_pending = 0;
    f64 async_last_commit_ms = 0.0;
    f64 async_total_commit_ms = 0.0;
    f64 async_max_decode_ms = 0.0;
};

[[nodiscard]] bool validate_landscape_budget(const LandscapeFrameStats& stats, const LandscapeBudget& budget,
                                             std::string* reason = nullptr);

} // namespace whale::renderer
