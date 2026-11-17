#pragma once

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Frustum.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/rhi/Device.h"

#include <array>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace whale::renderer {

// Decals. The contract is the same deferred DBuffer that the deferred spec defines:
//
// decal.project raster pass, one instanced box draw per decal, reads GBuffer depth
// attachment 0 albedo Rgba8Unorm rgb = decal albedo (linear), a = coverage
// attachment 1 normal Rgba8Unorm rg = octahedral world normal, b = roughness,
// a = coverage
// attachment 2 material Rgba8Unorm r = metallic, a = coverage
//
// DeferredLightingPass blends the DBuffer over the GBuffer attributes before lighting, so
// albedo, normal and roughness all affect the final shade. Decals run after the GBuffer pass and
// before deferred lighting; the forward/toon path is intentionally unchanged (it has no GBuffer
// depth to project onto and keeps the R0 golden bit-identical).
enum class DecalVolume : u32 {
    Box = 0,
 // Sphere volumes use the same transform; a non-uniform size becomes an ellipsoid.
    Sphere = 1,
};

struct DecalFormats {
    static constexpr u32 kTargetCount = 3;
    static constexpr rhi::TextureFormat kAlbedo = rhi::TextureFormat::Rgba8Unorm;
    static constexpr rhi::TextureFormat kNormal = rhi::TextureFormat::Rgba8Unorm;
    static constexpr rhi::TextureFormat kMaterial = rhi::TextureFormat::Rgba8Unorm;
};

// Largest number of decals that may be visible in one frame. The GPU block is sized for this
// count; collection truncates deterministically instead of overflowing.
inline constexpr u32 kMaxDecals = 64;

// Authored decal description. `transform` places the decal's local frame (no scale); `size` is
// the full box extent in metres along the local axes. The local Z axis is the projection axis:
// a flat floor decal is rotated -90 degrees about X so local Z points up.
struct DecalDesc {
    Mat4 transform = Mat4::identity();
    Vec3 size{1.0f, 1.0f, 1.0f};
    DecalVolume volume = DecalVolume::Box;
 // UV rectangle in the atlas: xy = offset, zw = scale.
    Vec4 atlas_rect{0.0f, 0.0f, 1.0f, 1.0f};
 // rgb = linear tint, a = opacity.
    Vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    f32 roughness = 0.55f;
    f32 metallic = 0.0f;
    f32 normal_strength = 1.0f;
    f32 max_distance = 60.0f;
 // Coverage fades linearly over the last `fade_distance` metres before max_distance.
    f32 fade_distance = 12.0f;
    u32 sort_order = 0;
    bool visible = true;
};

// Local unit cube (-0.5..0.5) scaled by size, then placed by transform.
[[nodiscard]] Mat4 decal_to_world(const DecalDesc& decal);
[[nodiscard]] Mat4 decal_world_to_local(const DecalDesc& decal);
// Conservative world bounds of the oriented box (all eight corners).
[[nodiscard]] AABB decal_bounds(const DecalDesc& decal);
// Radius of the sphere that encloses the volume; used for the distance fade.
[[nodiscard]] f32 decal_radius(const DecalDesc& decal);

// Volume test and projection in decal-local space. local is expected in [-0.5, 0.5]^3 for a box;
// a sphere is the inscribed ellipsoid of the same box.
[[nodiscard]] bool decal_contains_local(const DecalDesc& decal, const Vec3& local);
// Maps a point already in local space to atlas-relative UV (0..1 across the decal face).
[[nodiscard]] Vec2 decal_local_uv(const Vec3& local);

// One collected draw. Sorting is by sort_order (ascending) then camera distance (descending) so
// overlapping decals blend far-to-near within a sort group.
struct DecalDraw {
    DecalDesc desc{};
    Mat4 decal_to_world = Mat4::identity();
    Mat4 world_to_decal = Mat4::identity();
    AABB bounds{};
    Vec3 center{};
    f32 distance = 0.0f;
    f32 fade = 1.0f;
};

// Culls by visibility, frustum and distance, sorts and truncates to out.size(). Returns the count
// written. out should be sized kMaxDecals by the caller.
[[nodiscard]] usize collect_decals(std::span<const DecalDesc> decals, const Vec3& camera_position,
                                   const Frustum& frustum, std::span<DecalDraw> out);

// --- atlas -------------------------------------------------------------------------------------

// Deterministic grid packing. Cells are laid out left-to-right, top-to-bottom. rect() insets by
// `inset_pixels` so bilinear taps cannot cross into a neighbouring cell.
struct DecalAtlasLayout {
    u32 cell_size = 0;
    u32 columns = 0;
    u32 rows = 0;
    f32 inset_pixels = 1.0f;

    [[nodiscard]] static DecalAtlasLayout grid(u32 cell_count, u32 cell_size,
                                               f32 inset_pixels = 1.0f);
    [[nodiscard]] u32 width() const { return columns * cell_size; }
    [[nodiscard]] u32 height() const { return rows * cell_size; }
 // xy = uv offset, zw = uv scale.
    [[nodiscard]] Vec4 rect(u32 index) const;
};

struct DecalAtlasSource {
 // Tightly packed RGBA8, width * height * 4 bytes. Null or empty fills transparent black.
    const u8* rgba = nullptr;
    u32 width = 0;
    u32 height = 0;
};

struct DecalAtlasImage {
    u32 width = 0;
    u32 height = 0;
    DecalAtlasLayout layout{};
    std::vector<u8> rgba;

    [[nodiscard]] bool valid() const { return width != 0 && height != 0 && !rgba.empty(); }
};

// Packs cells into one RGBA8 image. Cells smaller/larger than cell_size are resampled nearest.
// Edge texels are replicated into the atlas border so the inset rect never bleeds.
[[nodiscard]] DecalAtlasImage pack_decal_atlas(u32 cell_size,
                                               std::span<const DecalAtlasSource> cells);

// Converts a tightly packed RGBA8 height field (R = height) into a tangent-space RGBA8 normal
// map. The field is tileable: derivatives wrap at the edges.
[[nodiscard]] std::vector<u8> height_to_normal(u32 width, u32 height,
                                               std::span<const u8> height_rgba, f32 strength);

// Packs height cells and converts every cell to tangent-space normals.
[[nodiscard]] DecalAtlasImage pack_decal_normal_atlas(u32 cell_size,
                                                      std::span<const DecalAtlasSource> cells,
                                                      f32 strength);

// --- GPU ---------------------------------------------------------------------------------------

// std140 record for shaders/glsl/decal.vert and decal.frag. Keep every member 16-byte aligned.
struct DecalGpuRecord {
    alignas(16) Mat4 world_to_decal;
    alignas(16) Mat4 decal_to_world;
    alignas(16) Vec4 atlas_rect;
    alignas(16) Vec4 tint;
    alignas(16) Vec4 params;  // x roughness, y metallic, z normal_strength, w volume
    alignas(16) Vec4 params2; // x sort_order, y fade, zw reserved
};
static_assert(sizeof(DecalGpuRecord) == 192, "DecalGpuRecord must stay 192 bytes");
static_assert(offsetof(DecalGpuRecord, decal_to_world) == 64);
static_assert(offsetof(DecalGpuRecord, atlas_rect) == 128);
static_assert(offsetof(DecalGpuRecord, tint) == 144);
static_assert(offsetof(DecalGpuRecord, params) == 160);
static_assert(offsetof(DecalGpuRecord, params2) == 176);

struct DecalFrameUniforms {
    alignas(16) Vec4 info;     // x = count, y = 1 (reserved), zw = reserved
    alignas(16) Vec4 viewport; // xy = 1 / pixel size, zw = pixel size
    std::array<DecalGpuRecord, kMaxDecals> decals{};
};
static_assert(sizeof(DecalFrameUniforms) == 32 + 192 * kMaxDecals);
static_assert(offsetof(DecalFrameUniforms, decals) == 32);

// Per-frame camera state used by CPU culling. Updated by the caller before the graph executes.
struct DecalFrameState {
    Vec3 camera_position{};
    Frustum frustum{};
};

// --- scene-extension batching (opt-in CPU subset) ------------------------------------------------
//
// ("Decals: Make projected decals scene primitives with a decal
// scene extension") was read for the problem shape only. Everything below is independently

// GPUScene/primitive-id registration, shader-side instance data and draw/cull integration are out
// of scope. Nothing here is called by DecalPass; the default collect_decals path is untouched.
//
// The batch key is a 64-bit stable packing. Whale's OWN bit layout (not the reference's constants):
//
// bits 0..15 : effective material id, 16 bits (values above 65535 are clamped)
// bits 16..27 : group id, 12 bits (values above 4095 are clamped)
// bits 28..31 : sort order, 4 bits (values above 15 are clamped)
// bit 32 : draw in game
// bit 33 : draw in editor
// bit 34 : mirrored determinant (negative determinant of decal-to-world)
// bit 35 : non-batchable (forces a singleton group)
// bits 36..63 : reserved, always zero
//
// Owner-see / individually-addressed decals are deliberately NOT in the key: they are removed
// before grouping so they can never merge with a key-matched neighbour. Mirrored decals carry a
// distinct bit, so they never join an unmirrored batch (winding/culling is sign-sensitive).

struct DecalSceneDesc {
    DecalDesc desc{};
 // Persistent, pointer-free identity. When 0, a content hash of `desc` is used instead (see
 // decal_stable_id). Callers with true per-entity identities should set this explicitly.
    u64 stable_id = 0;
    u32 effective_material_id = 0;
    u32 group_id = 0;
    bool draw_in_game = true;
    bool draw_in_editor = true;
 // Individually-addressed / owner-see decals are singletons before grouping runs.
    bool owner_see = false;
    bool individually_addressed = false;
    bool non_batchable = false;
 // Fade/lifetime live on the record, never in the view-independent list membership.
    f32 remaining_lifetime = 0.0f;
};

struct DecalBatchKey {
    u64 value = 0;

    static constexpr u64 kMaterialMask = 0x0000'0000'0000'FFFFull; // bits  0..15
    static constexpr u64 kGroupMask    = 0x0000'0000'0FFF'0000ull; // bits 16..27
    static constexpr u64 kSortMask     = 0x0000'0000'F000'0000ull; // bits 28..31
    static constexpr u64 kDrawInGame   = 1ull << 32;
    static constexpr u64 kDrawInEditor = 1ull << 33;
    static constexpr u64 kMirrored     = 1ull << 34;
    static constexpr u64 kNonBatchable = 1ull << 35;

    static constexpr u32 kMaterialMax = 0xFFFFu;
    static constexpr u32 kGroupMax    = 0x0FFFu;
    static constexpr u32 kSortMax     = 0x000Fu;

    [[nodiscard]] u32 material_id() const { return static_cast<u32>(value & kMaterialMask); }
    [[nodiscard]] u32 group_id() const {
        return static_cast<u32>((value & kGroupMask) >> 16);
    }
    [[nodiscard]] u32 sort_order() const {
        return static_cast<u32>((value & kSortMask) >> 28);
    }
    [[nodiscard]] bool draw_in_game() const { return (value & kDrawInGame) != 0; }
    [[nodiscard]] bool draw_in_editor() const { return (value & kDrawInEditor) != 0; }
    [[nodiscard]] bool mirrored() const { return (value & kMirrored) != 0; }
    [[nodiscard]] bool non_batchable() const { return (value & kNonBatchable) != 0; }

    [[nodiscard]] bool operator==(const DecalBatchKey& other) const { return value == other.value; }
    [[nodiscard]] bool operator!=(const DecalBatchKey& other) const { return value != other.value; }
};

// One decal inside a batch. Never stores a source array index or pointer: identity and ordering
// come only from `stable_id`, so permuting the input cannot change observable output.
struct DecalBatchRecord {
    u64 stable_id = 0;
    DecalSceneDesc scene{};
    bool mirrored = false;
    bool singleton = false;
};

struct DecalBatch {
    DecalBatchKey key{};
    std::vector<DecalBatchRecord> records{};

    [[nodiscard]] bool singleton() const {
        return records.size() == 1 && records.front().singleton;
    }
};

struct DecalBatchResult {
    std::vector<DecalBatch> batches{};
    usize singleton_count = 0; // owner-see / individually-addressed / non-batchable decals
    usize decal_count = 0;     // decals that passed the visibility/size filter
    usize mirrored_count = 0;  // subset of decal_count with a negative determinant
    u64 stable_id_min = 0;     // inclusive; 0 when empty
    u64 stable_id_max = 0;     // inclusive; 0 when empty

    [[nodiscard]] usize batch_count() const { return batches.size(); }
    [[nodiscard]] bool empty() const { return batches.empty(); }
};

// View-independent list. Membership ignores camera position and frustum entirely; fade, lifetime
// and max-distance stay on the record for a later per-view evaluation.
struct DecalViewRecord {
    u64 stable_id = 0;
    f32 max_distance = 0.0f;
    f32 fade_distance = 0.0f;
    f32 remaining_lifetime = 0.0f;
    bool mirrored = false;
};

struct DecalViewList {
    std::vector<DecalViewRecord> records{};

    [[nodiscard]] usize size() const { return records.size(); }
    [[nodiscard]] bool empty() const { return records.empty(); }
 // Stable ids in canonical (id-sorted) order, independent of input permutation and camera.
    [[nodiscard]] std::vector<u64> decal_ids() const;
};

// Splits a mirrored world transform into an unmirrored (positive-determinant) primitive transform
// and the reflection carried by the instance record. reconstruct() equals the original matrix,
// including its negative determinant, so rasteriser winding / face culling does not change.
struct DecalMirrorCorrection {
    Mat4 unmirrored_primitive = Mat4::identity();
    Mat4 instance_correction = Mat4::identity();

    [[nodiscard]] Mat4 reconstruct() const { return unmirrored_primitive * instance_correction; }
};

// Complementary packing for a shared mirrored primitive: the mirror lives in the primitive and the
// per-decal instance record stays unmirrored (positive determinant). Both forms reconstruct the
// original matrix exactly; the choice only affects which half of the batch data is shared.
struct DecalMirroredPrimitiveResult {
    Mat4 mirrored_primitive = Mat4::identity();
    Mat4 unmirrored_instance = Mat4::identity();

    [[nodiscard]] Mat4 reconstruct() const { return mirrored_primitive * unmirrored_instance; }
};

// Determinant of the affine linear part of decal_to_world(); negative means mirrored.
[[nodiscard]] f32 decal_transform_determinant(const DecalDesc& decal);
[[nodiscard]] bool decal_is_mirrored(const DecalDesc& decal);
// Pointer-free, content-derived identity. FNV-1a over the scalar fields in little-endian order.
[[nodiscard]] u64 decal_stable_id(const DecalDesc& decal);

[[nodiscard]] DecalBatchKey make_decal_batch_key(const DecalSceneDesc& scene);

// `scene` is an optional parallel array supplying per-decal material/group/flags/stable id. When
// omitted (or shorter than `decals`), defaults are used and the geometry always comes from
// `decals[i]`. Batch order is first-seen in a canonical (key, stable-id) stream, never raw input
// order; singleton exclusion happens before grouping.
[[nodiscard]] DecalBatchResult build_decal_batches(std::span<const DecalDesc> decals,
                                                   std::span<const DecalSceneDesc> scene = {});

// `view` is accepted for API symmetry and deliberately ignored: two cameras with disjoint
// frustums receive the same ids. Visibility and positive size are the only membership tests.
[[nodiscard]] DecalViewList build_view_independent_decal_list(
    std::span<const DecalDesc> decals,
    std::span<const DecalSceneDesc> scene = {},
    const DecalFrameState* view = nullptr);

// Returns false when `world` is not mirrored (or is degenerate); leaves `out` untouched then.
[[nodiscard]] bool decal_unmirror_transform(const Mat4& world, DecalMirrorCorrection& out);
// Mirrored-primitive / unmirrored-instance variant of the same exact round trip.
[[nodiscard]] bool decal_mirrored_primitive_with_unmirrored_instance(
    const Mat4& world, DecalMirroredPrimitiveResult& out);

struct DecalTargets {
    TextureHandle albedo = FrameGraph::kInvalid;
    TextureHandle normal = FrameGraph::kInvalid;
    TextureHandle material = FrameGraph::kInvalid;
    u32 width = 0;
    u32 height = 0;

    [[nodiscard]] bool valid() const {
        return albedo != FrameGraph::kInvalid && normal != FrameGraph::kInvalid &&
               material != FrameGraph::kInvalid;
    }
};

[[nodiscard]] DecalTargets add_decal_targets(FrameGraph& graph, u32 width, u32 height);

// Deferred DBuffer projection. One instanced draw covers every visible decal; write_blending is
// enabled on all three targets so overlapping decals composite by coverage in the order the
// collector produced. Requires a device with the GBuffer depth already written.
class DecalPass {
public:
    DecalPass();
    ~DecalPass();

    DecalPass(const DecalPass&) = delete;
    DecalPass& operator=(const DecalPass&) = delete;
    DecalPass(DecalPass&&) = delete;
    DecalPass& operator=(DecalPass&&) = delete;

 // frame_layout is the per-frame set (camera/lights/view) shared with the GBuffer passes.
 // The atlas textures are persistent and sampled with the supplied sampler settings.
    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                              const std::filesystem::path& fragment_shader,
                              const rhi::DescriptorSetLayout* frame_layout,
                              const rhi::Texture* atlas_albedo, const rhi::Texture* atlas_normal);
    void destroy();
    [[nodiscard]] bool valid() const;

 // Adds decal.project. `decals` and `state` must stay valid until the graph is rebuilt.
 // frame_sets is indexed by device frame slot (one camera set per frame in flight).
    void add_to_graph(FrameGraph& graph, const DecalTargets& targets, TextureHandle depth,
                      std::span<const DecalDesc> decals,
                      std::span<const rhi::DescriptorSet*> frame_sets,
                      const DecalFrameState* state);

    [[nodiscard]] u32 last_visible_count() const { return last_visible_count_; }

private:
 // Per-slot frame uniform ring. Sized for the maximum RHI frames in flight (3); the active
 // prefix is frame_sets_.size(), which the sample sets from Device::frames_in_flight().
    static constexpr u32 kRing = 3;

    void record(rhi::CommandList& commands, u32 width, u32 height);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Sampler> atlas_sampler_;
    std::unique_ptr<rhi::Sampler> depth_sampler_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    const rhi::Texture* atlas_albedo_ = nullptr;
    const rhi::Texture* atlas_normal_ = nullptr;
    std::array<std::shared_ptr<rhi::Buffer>, kRing> uniforms_{};
    std::array<std::shared_ptr<rhi::DescriptorSet>, kRing> sets_{};

    std::vector<DecalDraw> draws_;
    std::span<const DecalDesc> decals_{};
    std::span<const rhi::DescriptorSet*> frame_sets_{};
    const DecalFrameState* state_ = nullptr;
    u32 last_visible_count_ = 0;
};

} // namespace whale::renderer
