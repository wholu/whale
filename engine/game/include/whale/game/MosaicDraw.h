#pragma once

#include "whale/asset/Hash.h"
#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/mosaic/Mosaic.h"

namespace whale::rhi {
class Device;
}

#if defined(WHALE_GAME_GPU_MERGE)
#include "whale/renderer/HlodGpuMerge.h"
using MosaicGpuMergePtr = std::unique_ptr<whale::renderer::HlodGpuMerge>;
#else
// Headless configurations have no renderer device target; the GPU path is
// disabled there and the stub keeps the member's type stable.
struct MosaicGpuMergeUnavailable {};
using MosaicGpuMergePtr = std::unique_ptr<MosaicGpuMergeUnavailable>;
#endif

#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale {
class Scene;
namespace asset {
struct CookedMesh;
}
} // namespace whale

namespace whale::game {

// Render-facing projection of the streamed Mosaic cells. The builder is
// graphics-independent: it reads the partition's residency, per-cell LOD tier
// and HLOD handoff plus the streamed ECS scene, then emits a flat list of
// instances grouped into material buckets. The renderer uploads one instance
// buffer per bucket and issues one instanced draw per bucket, so the streamed
// world costs a handful of draw calls no matter how many actors are resident.
//
// Tier precedence (one rule, highest first):
//   1. A resident (loaded) cell always draws Detail. Residency wins over every
//      distance/handoff state, so a loaded cell can never lose its geometry.
//   2. With StreamingConfig::hlod.enabled == false there is no coarse
//      representation: a non-resident cell is culled.
//   3. Otherwise `Mosaic::lod_level(cell)` owns the tier:
//        Full   -> Coarse (a full-but-not-yet-resident cell draws its proxy
//                  for the one update before the commit; resident already won)
//        Coarse -> one per-cell proxy instance
//        Group  -> one proxy instance per `group_cells x group_cells` block
//        None   -> fall back to `HlodHandoff::representation(cell)`, which
//                  keeps the historical proxy behaviour when the LOD fallback
//                  (`lod_fallback_for_missing`) is disabled.
// The handoff remains the fade authority for the coarse tier, but it cannot
// promote a non-resident cell past the census tier or keep a proxy alive when
// streaming HLOD is disabled.
//
// Detail instances use the actor's cooked mesh when the authored actor record
// names one; a missing or unreadable mesh falls back to the unit box. Coarse
// proxy instances use a per-cell cooked HLOD mesh when `<content_root>/hlod/
// cell_<x>_<z>.kmesh` exists, else the cached-footprint box.
//
// Group-tier blocks use a deterministic cooked merge of the block's retained
// resident meshes (snapshots taken while the cell was committed) or its
// per-cell coarse products. The merge is world-space, one material per group,
// and content-addressed as `<content_root>/hlod/groups/group_<hash>.kmesh`.
// A block with no resident source, or one whose build was deferred by the
// per-frame budget, falls back to the old shared `<content_root>/hlod/
// proxy.kmesh` (or the cached-footprint box when that product is absent).
// One bucket is one (material layer, mesh, cooked material, primitive) tuple,
// so a bucket always maps to exactly one instanced draw.
//
// An instance is a unit box (1 m edge, centred on the origin) for the fallback
// path, or the authored mesh's local space for the mesh path. Both are
// transformed into world space by the instance matrix.

enum class MosaicDrawTier : u8 {
    Detail = 0,
    Proxy = 1,
    // Per-cell ground slab: not an actor and not an HLOD block.
    Ground = 2,
};

struct MosaicDrawInstance {
    // Instance key for stable per-frame addressing: cell + slot ordinal (or the proxy cell), never
    // the recycled entity handle. It is deliberately not used for the content-addressed group
    // source identity, where the slot would churn when siblings change.
    u64 key = 0;
    CellCoord cell{};
    MosaicDrawTier tier = MosaicDrawTier::Detail;
    // Mesh local space (unit box or the authored cooked mesh) to world. Static
    // streamed actors use their scene world matrix on the mesh path and
    // translate * scale on the box path.
    Mat4 transform = Mat4::identity();
    AABB bounds{};
    u32 bucket = 0;
    bool cast_shadow = true;
    // True for a Group-tier far proxy that represents a block of cells. `cell`
    // is then the block's minimum cell coordinate, not an individual member.
    bool grouped = false;
};

// One cooked, content-addressed group product. `mesh` is relative to
// MosaicDrawPlan::content_root and `bounds` is the exact world AABB of the
// merged vertices, not the union of the source cell boxes.
struct MosaicGroupProduct {
    asset::Hash128 hash{};
    std::string hash_hex;
    std::string mesh;
    // Cooked material product name (without .ktex) bound by the HLOD bucket.
    std::string material;
    AABB bounds{};
    u32 vertices = 0;
    u32 indices = 0;
    u32 sources = 0;
};

// Per-build group merge census. The first four fields describe the current
// build; the totals accumulate across the builder's lifetime so a traversal can
// prove the cache is doing work instead of rebuilding every frame.
struct MosaicDrawStats {
    u32 group_products_built = 0;
    u32 group_cache_hits = 0;
    u32 group_skipped = 0;
    u32 group_empty_fallbacks = 0;
    u32 cached_group_products = 0;
    usize cached_group_bytes = 0;
    u64 total_group_builds = 0;
    u64 total_group_cache_hits = 0;
    u64 total_group_skips = 0;
};

// ---: opt-in group rebuild decision guard (default OFF) ---
// Whale has no HLOD rebuild policy and no build-report channel, so the bounded
// reason below is a static diagnostic only: it records WHY an anchor's group
// source key changed, never how a build report would have reacted to it.
struct MosaicGroupRebuildDiff {
    std::string field;
    std::string old_value;
    std::string new_value;
};

struct MosaicGroupRebuildReason {
    std::string old_key_hex;
    std::string new_key_hex;
    // Bounded: at most 8 entries; everything beyond is counted in omitted_diffs.
    std::vector<MosaicGroupRebuildDiff> diffs;
    u32 omitted_diffs = 0;
};

struct MosaicGroupRebuildStats {
    u64 hits = 0;
    u64 rebuilds = 0;
    u64 reason_entries = 0;
    // Extra diagnostic for the eviction rule: stale decoded-product entries
    // dropped when a generated product file is removed.
    u64 product_cache_invalidations = 0;
    MosaicGroupRebuildReason reason{};
};

// Process-wide switch. OFF keeps the v1 source key and every generated product
// path byte-identical. ON extends the key with length-framed atlas/merge inputs
// and applies the changed-key rebuild decision with a bounded reason.
void set_mosaic_group_rebuild_guard_enabled(bool enabled) noexcept;
[[nodiscard]] bool mosaic_group_rebuild_guard_enabled() noexcept;
[[nodiscard]] MosaicGroupRebuildStats mosaic_group_rebuild_stats();
void reset_mosaic_group_rebuild_stats();

// Diagnostic input hook for per-source atlas textures. Keyed by the stable
// CellMeshSource identity (e.g. "cell:1,1|name:actor_1_1"). Whale's ActorRecord
// carries no per-actor texture list, so this hook supplies the source-side
// textures that the atlas builder already consumes when present. The default
// map is empty, so an untouched process stays byte-identical; the hook is NOT
// itself gated, which lets a gate-off builder prove its v1 key is stale.
void set_mosaic_group_source_textures(std::string_view identity, std::vector<std::string> textures);
void clear_mosaic_group_source_textures();
[[nodiscard]] std::vector<std::string> mosaic_group_source_textures(std::string_view identity);

// One material bucket: a named data layer for detail instances, or "HLOD" for
// coarse cell proxies. Every bucket owns one instance buffer in the renderer.
struct MosaicDrawBucket {
    std::string name;
    // Cooked mesh product path relative to MosaicDrawPlan::content_root. Empty
    // selects the renderer's built-in unit box.
    std::string mesh;
    // Cooked material product name (resolved to <content_root>/materials/
    // <material>.ktex). Empty keeps the layer tint.
    std::string material;
    // Submesh range drawn by this bucket. Cooked actor meshes with several
    // primitives produce one bucket per primitive.
    u32 primitive = 0;
    Vec4 base_color{0.62f, 0.60f, 0.56f, 1.0f};
    f32 roughness = 0.78f;
    f32 metallic = 0.0f;
    AABB bounds{};
    // Indices into MosaicDrawPlan::instances, in instance order.
    std::vector<u32> instances;
    // True when at least one instance in this bucket casts a shadow. The
    // renderer draws the whole bucket once, so shadow casting is per bucket.
    bool cast_shadow = false;

    [[nodiscard]] u32 instance_count() const { return static_cast<u32>(instances.size()); }
    [[nodiscard]] bool casts_shadow() const { return cast_shadow; }
    [[nodiscard]] bool has_mesh() const { return !mesh.empty(); }
};

struct MosaicDrawPlan {
    std::vector<MosaicDrawInstance> instances;
    std::vector<MosaicDrawBucket> buckets;
    Vec3 camera{};
    // Content root that bucket mesh/material paths are relative to. Empty means
    // every bucket draws the built-in box with its layer tint.
    std::string content_root;

    u32 detail_instances = 0;
    // Per-cell coarse proxies + emitted group proxies.
    u32 proxy_instances = 0;
    u32 ground_instances = 0;
    u32 loaded_cells = 0;
    // Cells represented by a coarse tier (coarse_proxy_cells + group_proxy_cells).
    u32 proxy_cells = 0;
    // CellLod::Coarse cells drawn as one instance each.
    u32 coarse_proxy_cells = 0;
    // CellLod::Group cells merged into far-group blocks.
    u32 group_proxy_cells = 0;
    // Emitted group instances (always <= group_proxy_cells).
    u32 group_proxy_instances = 0;
    u32 shadow_instances = 0;
    u32 cells_considered = 0;
    // Instances drawn with an authored cooked mesh. `mesh_buckets` counts the
    // buckets that resolved a mesh; `missing_meshes` counts references that
    // fell back to the unit box because the product was absent or invalid.
    u32 detail_mesh_instances = 0;
    u32 proxy_mesh_instances = 0;
    u32 mesh_buckets = 0;
    u32 missing_meshes = 0;
    MosaicDrawStats group_stats{};

    void clear();

    [[nodiscard]] bool empty() const noexcept { return instances.empty(); }
    [[nodiscard]] u32 instance_count() const noexcept { return static_cast<u32>(instances.size()); }
    [[nodiscard]] u32 bucket_count() const noexcept { return static_cast<u32>(buckets.size()); }
    [[nodiscard]] const MosaicDrawBucket* find_bucket(std::string_view name) const;
    [[nodiscard]] u32 bucket_instance_count(std::string_view name) const;
    [[nodiscard]] bool has_instance_for(const CellCoord& cell, MosaicDrawTier tier) const;
};

struct MosaicDrawConfig {
    bool enabled = true;
    // Ring around the viewer cell that may contribute instances. 0 uses the
    // partition's HLOD radius (the widest ring streaming keeps proxies for).
    i32 cell_radius = 0;
    // Minimum edge length of a detail proxy box. Demo actors are 1 m cubes; a
    // small floor keeps streamed cells readable at world scale.
    f32 detail_size_m = 6.0f;
    // Minimum edge length of an HLOD cell proxy block.
    f32 proxy_size_m = 24.0f;
    // Out-of-grid or missing content resolves to a block of this height.
    f32 proxy_base_height_m = 8.0f;
    // Group-tier cells are merged into blocks of this many cells per axis.
    // Matches MosaicHlod's default far_group_cells so the draw plan and the
    // handoff describe the same parent block. Clamped to >= 1.
    u32 group_cells = 4;
    // v2 opt-in: collapse fully identical vertices when cooking a group product.
    // Off by default so existing content addresses and mesh bytes stay unchanged.
    bool weld_group_vertices = false;
    // New group products a single build() may cook. A group over budget keeps
    // its old shared-proxy fallback for that frame and is retried next frame.
    u32 group_build_budget = 2;
    // Upper bound on cached distinct group products. The least recently used
    // product is evicted first, so a long traversal cannot grow the cache.
    u32 group_cache_cap = 16;
    // Upper bound on the vertex/index bytes retained by cached group products.
    // A single product larger than the budget is still used for the current
    // frame but is not retained when another product needs the slot.
    usize group_cache_bytes = 16u * 1024u * 1024u;
    // Content-addressed group product directory relative to content_root.
    std::string group_mesh_directory = "hlod/groups";
    // v2 opt-in: prefer an authored proxy at
    // <content_root>/<authored_group_directory>/group_<x>_<z>.kmesh over the
    // deterministic merged product. Foreign authored files are never deleted.
    bool authored_group_hlod = false;
    std::string authored_group_directory = "hlod/groups/authored";
    // v2 opt-in: pack source textures into one atlas product and bind it as the
    // group bucket's material. UV rects are remapped into the merged mesh.
    // v2 opt-in: transform group vertex positions on the GPU. The caller must
    // enable it with `enable_gpu_merge()` (device + compiled shader + capacities).
    bool gpu_merge_hlod = false;
    bool atlas_group_material = false;
    std::string atlas_material_name = "hlod_atlas";
    // Applied to every group source that did not name its own textures. Useful
    // for an authored group where all actors share one material set.
    std::vector<std::string> atlas_source_textures;
    // One thin instanced slab per considered cell. It makes the streamed extent
    // legible and gives the detail/proxy boxes a shadow receiver.
    bool ground_slab = true;
    f32 ground_slab_thickness_m = 1.0f;
    bool shadows = true;

    // Cooked content root. Detail meshes and materials are resolved relative to
    // it from the authored actor record. Empty disables the mesh path and keeps
    // every actor on the unit box.
    std::filesystem::path content_root;
    // Per-cell HLOD product convention: <content_root>/<hlod_mesh_directory>/
    // cell_<x>_<z>.kmesh. Empty or a missing file falls back to the box.
    std::string hlod_mesh_directory = "hlod";
    // Cooked material used by every HLOD mesh bucket; empty keeps the layer tint.
    std::string hlod_material;
    bool hlod_meshes = true;
};

// Stateful builder. It caches each cell's content footprint while the cell is
// resident so the proxy that replaces the detail geometry keeps the same
// centre and extent (a stable transform across the handoff and across frames).
class MosaicDrawBuilder {
public:
    MosaicDrawBuilder() = default;
    explicit MosaicDrawBuilder(MosaicDrawConfig config) : config_(config) {}
    ~MosaicDrawBuilder();

    // Enables the GPU position-transform path for group products. Off until
    // called; a missing or over-capacity request falls back to the CPU path.
    [[nodiscard]] bool enable_gpu_merge(whale::rhi::Device& device, std::span<const u8> spirv, u32 max_vertices,
                                        u32 max_sources, std::string* error = nullptr);

    void set_config(const MosaicDrawConfig& config);
    [[nodiscard]] const MosaicDrawConfig& config() const noexcept { return config_; }

    void reset();

    // Rebuilds `out` from the partition's resident cells and HLOD handoff.
    // `dt` is accepted for callers that advance time-based debug state; the
    // projection itself is a pure function of the current residency.
    void build(const Mosaic& partition, const Scene& scene, const Vec3& camera, MosaicDrawPlan& out,
               f32 dt = 0.0f);

    // Last content footprint observed while the cell was resident, or null.
    [[nodiscard]] const AABB* cached_content(const CellCoord& cell) const;

    // Cache occupancy, exposed so a traversal test can prove the per-cell maps
    // are ring-bounded rather than growing with every visited cell.
    [[nodiscard]] usize cached_content_count() const noexcept { return content_.size(); }
    [[nodiscard]] usize cached_hlod_mesh_count() const noexcept { return hlod_meshes_.size(); }
    [[nodiscard]] usize cached_mesh_bounds_count() const noexcept { return mesh_bounds_.size(); }
    [[nodiscard]] usize cached_group_product_count() const noexcept { return group_products_.size(); }
    [[nodiscard]] usize cached_group_product_bytes() const noexcept { return cached_group_bytes_; }
    // Last cooked product for a group anchor, or null when the block is on the
    // shared-proxy fallback. Used by tests and diagnostics.
    [[nodiscard]] const MosaicGroupProduct* cached_group_product(const CellCoord& anchor) const;
    [[nodiscard]] const MosaicDrawStats& stats() const noexcept { return last_stats_; }
    // Diagnostics for the item-3 eviction rule: true when either decoded-product
    // cache still holds an entry for this generated product path.
    [[nodiscard]] bool cached_product_decoded(std::string_view product) const noexcept;

private:
    using GroupKeyFieldList = std::vector<std::pair<std::string, std::string>>;

    struct CachedMeshBounds {
        AABB bounds{};
        bool valid = false;
    };

    // One retained source of a resident cell. The transform is already the
    // scene world matrix (parent transforms included); `unit_box` marks an
    // actor that used the fallback box rather than a cooked mesh.
    struct CellMeshSource {
        std::string identity;
        std::string mesh;
        std::string material;
        // v2: cooked texture products (relative to the content root) packed into
        // the group atlas when atlas_group_material is enabled.
        std::vector<std::string> textures;
        Mat4 transform = Mat4::identity();
        bool unit_box = false;
    };

    struct CachedGroupProduct {
        MosaicGroupProduct info{};
        asset::Hash128 source_key{};
        // Populated only while the rebuild guard is on: the canonical field
        // snapshot used to build a bounded reason for the NEXT key change.
        GroupKeyFieldList guard_fields{};
        u64 last_used_frame = 0;
    };

    // The decision is anchored, not product-wide: one content-addressed product
    // may serve several anchors with different source keys.
    struct GroupAnchorKey {
        asset::Hash128 source_key{};
        GroupKeyFieldList guard_fields{};
    };

    // Resolves a cooked mesh product to its local-space bounds. The result is
    // cached per product path so a resident cell never decodes a mesh twice.
    [[nodiscard]] const CachedMeshBounds* mesh_bounds(std::string_view product);
    // Full cooked mesh for a merge source, cached by product path. Bounded by
    // the number of distinct source products, not by cells or frames.
    [[nodiscard]] const asset::CookedMesh* cooked_mesh(std::string_view product);
    // Per-cell HLOD product key, or an empty string when the cell has no
    // cooked per-cell proxy. Cached while the cell is inside the represented
    // ring and pruned by build(), so the map is bounded by the ring size.
    [[nodiscard]] const std::string& per_cell_hlod_mesh(const CellCoord& cell);
    // Per-cell product when present, else the shared `<hlod>/proxy.kmesh`.
    [[nodiscard]] const std::string& hlod_mesh_for(const CellCoord& cell);
    // Shared `<hlod>/proxy.kmesh`, or empty. Resolved once per content root and
    // used by the Group-tier fallback; per-cell products stay a cell concern.
    [[nodiscard]] const std::string& shared_hlod_mesh();
    // Builds or reuses one group product. Returns null when the block has no
    // sources, the content root is unwritable, or the build budget is spent.
    [[nodiscard]] const MosaicGroupProduct*
    group_product(const CellCoord& anchor, std::vector<CellMeshSource>& sources, MosaicDrawPlan& out);
    // v1 descriptor hash first, then (under the guard) a seeded extension keyed
    // by length-framed atlas/merge inputs. `guard_fields` is the canonical
    // snapshot of those inputs and stays empty when the guard is off.
    [[nodiscard]] asset::Hash128 group_source_key(const std::vector<CellMeshSource>& sources,
                                                  GroupKeyFieldList& guard_fields) const;
    // Stores one bounded reason plus the process-wide hit/rebuild counters.
    void record_group_rebuild(const asset::Hash128& old_key, const GroupKeyFieldList& old_fields,
                              const asset::Hash128& new_key, const GroupKeyFieldList& new_fields);
    // Drops decoded bytes/bounds for a product file that is about to vanish so
    // the next use re-reads the freshly written file instead of stale bytes.
    void invalidate_product_cache(std::string_view product);
    void prune_group_products(const std::map<CellCoord, AABB>& live_groups);
    // Evicts least-recently-used products down to the configured caps without
    // deleting their files: the current build's plan may still reference them.
    void enforce_group_cache_caps();
    // Deletes a product file this builder wrote. Files that existed before the builder ran (or
    // belong to another content root) are never touched.
    void remove_group_file(std::string_view product);
    // Eviction only queues a file: the plan that referenced it this build is
    // collected before the next build starts.
    void defer_group_file_removal(std::string_view product);
    void flush_group_file_deletions();

    MosaicDrawConfig config_{};
    [[maybe_unused]] whale::rhi::Device* gpu_device_ = nullptr;
    MosaicGpuMergePtr gpu_merger_;
    std::map<CellCoord, AABB> content_;
    // Keyed by cooked product path, not by cell: bounded by the number of
    // distinct products, never by traversal length.
    std::map<std::string, CachedMeshBounds> mesh_bounds_;
    std::map<std::string, std::shared_ptr<const asset::CookedMesh>> cooked_meshes_;
    std::map<CellCoord, std::string> hlod_meshes_;
    // Retained geometry descriptors for cells that were resident. Pruned with
    // the draw ring together with content_.
    std::map<CellCoord, std::vector<CellMeshSource>> cell_sources_;
    // Content-addressed products, keyed by the hash hex so identical groups
    // share one entry. Anchors map into this table and are pruned per ring.
    std::map<std::string, CachedGroupProduct> group_products_;
    std::map<CellCoord, std::string> group_product_by_anchor_;
    std::map<CellCoord, GroupAnchorKey> group_anchor_keys_;
    // Product paths this builder cooked. Only these are deleted on eviction; a pre-existing or
    // foreign content-addressed file is left alone.
    std::set<std::string> generated_group_files_;
    // Every hash the current build() has emitted. A product in this set must
    // survive in-build eviction so the plan it belongs to still has a file.
    std::set<std::string> build_group_hashes_;
    // Files evicted from the cache but possibly still referenced by the plan
    // built this frame. They are removed at the start of the next build.
    std::set<std::string> pending_group_file_deletions_;
    usize cached_group_bytes_ = 0;
    MosaicDrawStats last_stats_{};
    std::string shared_hlod_mesh_;
    bool shared_hlod_resolved_ = false;
    // Reused per cell so a cached cell does not allocate a fresh entity list.
    std::vector<Entity> entity_scratch_;
    u64 frame_ = 0;
};

// Deterministic bucket assignment for a data-layer name. "Default" and "HLOD"
// are pinned; other layers hash into a small palette so two runs of the same
// world always produce the same colours in the same bucket order.
[[nodiscard]] Vec4 mosaic_bucket_color(std::string_view name);

[[nodiscard]] u64 mosaic_instance_key(const CellCoord& cell, u32 slot, MosaicDrawTier tier);

} // namespace whale::game
