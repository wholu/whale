#include "whale/game/MosaicDraw.h"

#include "whale/asset/CookedMesh.h"
#include "whale/asset/MeshMerge.h"
#include "whale/asset/TextureAtlas.h"
#include "whale/core/AtomicFile.h"
#include "whale/core/Log.h"
#include "whale/mosaic/WorldAsset.h"
#if defined(WHALE_GAME_GPU_MERGE)
#include "whale/renderer/HlodGpuMerge.h"
#define WHALE_MOSAIC_HAS_GPU_MERGE 1
#endif
#include "whale/scene/Scene.h"

// Morph-affected material fallback.
// Included by relative path on purpose: whale_game_core does not link
// whale_visage, but the state machine's draw-side seam (resolve + enable flag)
// is header-only inline, so this adds no new link dependency. With the opt-in
// flag off the material bucket path below is byte-for-byte unchanged.
#include "../../visage/include/whale/visage/Morph.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <span>
#include <system_error>
#include <utility>

namespace whale::game {
namespace {

constexpr f32 kDefaultDetailSize = 6.0f;
constexpr f32 kDefaultProxySize = 24.0f;
// Upper bound for an explicit draw ring. A larger value would make cells_in_radius enumerate the
// whole grid every frame; the streaming HLOD radius is already much smaller in practice.
constexpr i32 kMaxDrawCellRadius = 32;

[[nodiscard]] u64 fnv1a(std::string_view text) {
    u64 hash = 1469598103934665603ull;
    for (const char character : text) {
        hash ^= static_cast<u64>(static_cast<u8>(character));
        hash *= 1099511628211ull;
    }
    return hash;
}

[[nodiscard]] u64 mix(u64 hash, u64 value) {
    hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
    return hash;
}

// Actor identity for the instance key. The name is stable across a cell
// unload/reload, the slot ordinal is stable while the cell stays committed.
[[nodiscard]] u64 actor_key(const Scene& scene, const CellCoord& cell, Entity entity, u32 slot) {
    u64 hash = mosaic_instance_key(cell, slot, MosaicDrawTier::Detail);
    const NameComponent* name = scene.registry().try_get<NameComponent>(entity);
    if (name != nullptr) {
        hash = mix(hash, fnv1a(name->name));
    }
    return hash;
}

// World-space bounds of the unit box after `transform` (conservative for
// rotation because it sums the absolute axis contributions).
[[nodiscard]] AABB unit_box_at(const Mat4& transform) {
    const Vec3 center = transform.transform_point(Vec3::zero());
    const Vec3 axis_x = transform.transform_direction(Vec3{1.0f, 0.0f, 0.0f});
    const Vec3 axis_y = transform.transform_direction(Vec3{0.0f, 1.0f, 0.0f});
    const Vec3 axis_z = transform.transform_direction(Vec3{0.0f, 0.0f, 1.0f});
    const Vec3 extents{0.5f * (std::fabs(axis_x.x) + std::fabs(axis_y.x) + std::fabs(axis_z.x)),
                       0.5f * (std::fabs(axis_x.y) + std::fabs(axis_y.y) + std::fabs(axis_z.y)),
                       0.5f * (std::fabs(axis_x.z) + std::fabs(axis_y.z) + std::fabs(axis_z.z))};
    if (!(extents.x > 0.0f) || !(extents.y > 0.0f) || !(extents.z > 0.0f)) {
        return AABB::from_center_extents(center, Vec3{0.5f, 0.5f, 0.5f});
    }
    return AABB::from_center_extents(center, extents);
}

// Exact AABB of a local box after an affine transform. Eight corners are enough
// and keep rotated authored meshes from under-culling.
[[nodiscard]] AABB transform_bounds(const AABB& local, const Mat4& transform) {
    if (!local.is_valid()) {
        return AABB{};
    }
    AABB result;
    for (u32 corner = 0; corner < 8; ++corner) {
        const Vec3 point{(corner & 1u) != 0 ? local.max.x : local.min.x,
                         (corner & 2u) != 0 ? local.max.y : local.min.y,
                         (corner & 4u) != 0 ? local.max.z : local.min.z};
        result.expand(transform.transform_point(point));
    }
    return result;
}

[[nodiscard]] AABB expand_to_min_edge(const AABB& bounds, f32 min_edge) {
    if (!bounds.is_valid()) {
        return bounds;
    }
    const Vec3 center = bounds.center();
    const Vec3 extents = bounds.extents();
    const f32 half = std::max(min_edge, 0.0f) * 0.5f;
    return AABB::from_center_extents(
        center, Vec3{std::max(extents.x, half), std::max(extents.y, half), std::max(extents.z, half)});
}

[[nodiscard]] Mat4 box_transform(const AABB& bounds) {
    const Vec3 center = bounds.center();
    Vec3 size = bounds.size();
    size.x = std::max(size.x, 1.0e-3f);
    size.y = std::max(size.y, 1.0e-3f);
    size.z = std::max(size.z, 1.0e-3f);
    return Mat4::translation(center) * Mat4::scale(size);
}

[[nodiscard]] std::string with_trailing_slash(std::string directory) {
    if (!directory.empty() && directory.back() != '/' && directory.back() != '\\') {
        directory += '/';
    }
    return directory;
}

[[nodiscard]] bool write_product_atomic(const std::filesystem::path& path, const std::vector<u8>& bytes) {
    if (bytes.empty()) {
        return false;
    }
    std::error_code error;
    if (std::filesystem::is_regular_file(path, error)) {
        return true;
    }
 // The helper creates the directory, writes and flushes a process-unique sibling, then
 // replaces the product in one primitive. Two builders racing on the same content address
 // cannot leave a half-written mesh.
    return whale::core::write_file_atomic(path, bytes, nullptr);
}

void hash_matrix(asset::Hasher& hasher, const Mat4& matrix) {
    hasher.update(std::span<const u8>(reinterpret_cast<const u8*>(matrix.m), sizeof(matrix.m)));
}

[[nodiscard]] usize group_product_bytes(const MosaicGroupProduct& info) {
    return info.vertices * sizeof(asset::MeshVertex) + info.indices * sizeof(u32);
}

void subtract_group_bytes(usize& cached, const MosaicGroupProduct& info) {
    const usize bytes = group_product_bytes(info);
    cached = cached > bytes ? cached - bytes : 0;
}

[[nodiscard]] u32 bucket_index(MosaicDrawPlan& plan, std::string_view name, std::string_view mesh = {},
                               std::string_view material = {}, u32 primitive = 0) {
 // Opt-in only: with the flag off `effective_material` is exactly `material`
 // and every line below is the original bucket path. When enabled, the first
 // touch of a morph-reached material that lacks morph usage resolves to the
 // configured default; the state machine caches that decision so later
 // buckets/frames do not re-check it.
 //
 // Scope: the process-wide state in whale::anim is expected to be configured
 // and fed per build by the morph layer; bucket_index only consults it (it
 // never seeds morph data here). No new link dependency: the consulted seam
 // (resolve + enable flag) is header-only inline in Morph.h.
    std::string_view effective_material = material;
    if (whale::anim::is_morph_material_fallback_enabled()) {
        effective_material = whale::anim::morph_material_fallback_state().resolve(material);
    }
    for (u32 index = 0; index < plan.bucket_count(); ++index) {
        const MosaicDrawBucket& candidate = plan.buckets[index];
        if (candidate.name == name && candidate.mesh == mesh && candidate.material == effective_material &&
            candidate.primitive == primitive) {
            return index;
        }
    }
    MosaicDrawBucket bucket;
    bucket.name = std::string(name);
    bucket.mesh = std::string(mesh);
    bucket.material = std::string(effective_material);
    bucket.primitive = primitive;
    bucket.base_color = mosaic_bucket_color(name);
    if (name == "HLOD") {
        bucket.roughness = 0.92f;
        bucket.metallic = 0.02f;
    } else if (name == "CellGround" || name == "CellGroundAlt") {
        bucket.roughness = 0.96f;
        bucket.metallic = 0.0f;
    }
    const bool uses_mesh = !bucket.mesh.empty();
    plan.buckets.push_back(std::move(bucket));
    if (uses_mesh) {
        ++plan.mesh_buckets;
    }
    return plan.bucket_count() - 1u;
}

enum class DrawClass : u8 { Cull = 0, Detail, Coarse, Group };

// Slot ordinal reserved for a group proxy so its key cannot collide with the
// per-cell proxy of the same anchor cell (slot 0) or its ground slab
// (0x7fffffff).
constexpr u32 kGroupProxySlot = 0x7ffffffeu;

// Floor division by the group size, so a negative authored coordinate still
// lands in the same block as the non-negative case.
[[nodiscard]] i32 group_axis(i32 value, i32 size) {
    i32 quotient = value / size;
    if (value < 0 && value % size != 0) {
        --quotient;
    }
    return quotient * size;
}

[[nodiscard]] DrawClass classify_cell(const Mosaic& partition, const CellCoord& cell) {
 // Residency is absolute: a loaded cell never hands off its detail.
    if (partition.is_loaded(cell)) {
        return DrawClass::Detail;
    }
 // Streaming HLOD disabled means there is no coarse representation at all.
    if (!partition.config().hlod.enabled) {
        return DrawClass::Cull;
    }
    switch (partition.lod_level(cell)) {
    case CellLod::Full:
 // Residency state can lag a commit by one scan; keep the cell
 // represented instead of leaving a one-frame hole.
        return DrawClass::Coarse;
    case CellLod::Coarse:
        return DrawClass::Coarse;
    case CellLod::Group:
        return DrawClass::Group;
    case CellLod::None:
        break;
    }
 // The census does not cover a ring wider than the streaming HLOD radius,
 // and lod_fallback_for_missing can be disabled. Keep the historical
 // handoff-driven proxy as the last fallback.
    return partition.hlod().representation(cell) == CellRepresentation::None ? DrawClass::Cull
                                                                             : DrawClass::Coarse;
}

void push_instance(MosaicDrawPlan& plan, u32 bucket, MosaicDrawInstance instance) {
    instance.bucket = bucket;
    MosaicDrawBucket& target = plan.buckets[bucket];
    target.bounds.expand(instance.bounds);
    target.cast_shadow = target.cast_shadow || instance.cast_shadow;
    target.instances.push_back(static_cast<u32>(plan.instances.size()));
    if (instance.tier == MosaicDrawTier::Proxy) {
        ++plan.proxy_instances;
        if (target.has_mesh()) {
            ++plan.proxy_mesh_instances;
        }
    } else if (instance.tier == MosaicDrawTier::Detail) {
        ++plan.detail_instances;
        if (target.has_mesh()) {
            ++plan.detail_mesh_instances;
        }
    }
    if (instance.cast_shadow) {
        ++plan.shadow_instances;
    }
    plan.instances.push_back(std::move(instance));
}


// HLOD "don't rebuild when nothing changed", a deterministic seeded key, and a
// bounded rebuild reason. Whale has no HLOD rebuild policy or build report, so
// the reason is a static diagnostic behind a process-wide default-off switch.
// Enabling the guard changes generated product FILENAMES only when atlas/merge
// options are non-default: the seeded key changes the cache decision, while the
// product path still comes from the unchanged merge content hash. Default OFF
// preserves the v1 source keys and every v1 product filename byte-for-byte.
std::atomic_bool g_group_rebuild_guard{false};
std::atomic<u64> g_group_rebuild_hits{0};
std::atomic<u64> g_group_rebuilds{0};
std::atomic<u64> g_group_rebuild_reason_entries{0};
std::atomic<u64> g_group_rebuild_invalidations{0};
std::mutex g_group_rebuild_reason_mutex;
MosaicGroupRebuildReason g_group_rebuild_reason{};
std::mutex g_group_source_textures_mutex;
std::map<std::string, std::vector<std::string>> g_group_source_textures;

constexpr usize kMaxRebuildReasonDiffs = 8u;

[[nodiscard]] std::string texture_list_text(const std::vector<std::string>& textures) {
    std::string text = std::to_string(textures.size());
    for (const std::string& texture : textures) {
        text.push_back('|');
        text += texture;
    }
    return text;
}

} // namespace

void set_mosaic_group_rebuild_guard_enabled(bool enabled) noexcept {
    g_group_rebuild_guard.store(enabled, std::memory_order_relaxed);
}

bool mosaic_group_rebuild_guard_enabled() noexcept {
    return g_group_rebuild_guard.load(std::memory_order_relaxed);
}

MosaicGroupRebuildStats mosaic_group_rebuild_stats() {
    MosaicGroupRebuildStats stats;
    stats.hits = g_group_rebuild_hits.load(std::memory_order_relaxed);
    stats.rebuilds = g_group_rebuilds.load(std::memory_order_relaxed);
    stats.reason_entries = g_group_rebuild_reason_entries.load(std::memory_order_relaxed);
    stats.product_cache_invalidations = g_group_rebuild_invalidations.load(std::memory_order_relaxed);
    {
        std::lock_guard lock(g_group_rebuild_reason_mutex);
        stats.reason = g_group_rebuild_reason;
    }
    return stats;
}

void reset_mosaic_group_rebuild_stats() {
    g_group_rebuild_hits.store(0, std::memory_order_relaxed);
    g_group_rebuilds.store(0, std::memory_order_relaxed);
    g_group_rebuild_reason_entries.store(0, std::memory_order_relaxed);
    g_group_rebuild_invalidations.store(0, std::memory_order_relaxed);
    std::lock_guard lock(g_group_rebuild_reason_mutex);
    g_group_rebuild_reason = MosaicGroupRebuildReason{};
}

void set_mosaic_group_source_textures(std::string_view identity, std::vector<std::string> textures) {
    std::lock_guard lock(g_group_source_textures_mutex);
    if (textures.empty()) {
        g_group_source_textures.erase(std::string(identity));
    } else {
        g_group_source_textures[std::string(identity)] = std::move(textures);
    }
}

void clear_mosaic_group_source_textures() {
    std::lock_guard lock(g_group_source_textures_mutex);
    g_group_source_textures.clear();
}

std::vector<std::string> mosaic_group_source_textures(std::string_view identity) {
    std::lock_guard lock(g_group_source_textures_mutex);
    const auto found = g_group_source_textures.find(std::string(identity));
    return found == g_group_source_textures.end() ? std::vector<std::string>{} : found->second;
}

Vec4 mosaic_bucket_color(std::string_view name) {
    if (name == "Default") {
        return Vec4{0.58f, 0.56f, 0.52f, 1.0f};
    }
    if (name == "HLOD") {
        return Vec4{0.30f, 0.36f, 0.44f, 1.0f};
    }
    if (name == "CellGround") {
        return Vec4{0.20f, 0.21f, 0.20f, 1.0f};
    }
    if (name == "CellGroundAlt") {
        return Vec4{0.25f, 0.255f, 0.24f, 1.0f};
    }
    static constexpr std::array<Vec4, 6> kPalette = {
        Vec4{0.72f, 0.52f, 0.24f, 1.0f}, // amber: gameplay
        Vec4{0.24f, 0.52f, 0.66f, 1.0f}, // teal: audio
        Vec4{0.48f, 0.60f, 0.32f, 1.0f}, // moss
        Vec4{0.62f, 0.34f, 0.40f, 1.0f}, // clay
        Vec4{0.44f, 0.44f, 0.64f, 1.0f}, // slate violet
        Vec4{0.66f, 0.62f, 0.36f, 1.0f}, // sand
    };
    const u64 hash = fnv1a(name);
    return kPalette[static_cast<usize>(hash % kPalette.size())];
}

u64 mosaic_instance_key(const CellCoord& cell, u32 slot, MosaicDrawTier tier) {
    u64 hash = mix(1469598103934665603ull, static_cast<u64>(static_cast<u32>(cell.x)));
    hash = mix(hash, static_cast<u64>(static_cast<u32>(cell.z)));
    hash = mix(hash, static_cast<u64>(slot));
    const u64 tier_bits = tier == MosaicDrawTier::Proxy    ? 0x9e3779b9ull
                          : tier == MosaicDrawTier::Ground ? 0x27d4eb2full
                                                           : 0x85ebca6bull;
    hash = mix(hash, tier_bits);
    return hash;
}

void MosaicDrawPlan::clear() {
    instances.clear();
    buckets.clear();
    camera = Vec3::zero();
    content_root.clear();
    detail_instances = 0;
    proxy_instances = 0;
    ground_instances = 0;
    loaded_cells = 0;
    proxy_cells = 0;
    coarse_proxy_cells = 0;
    group_proxy_cells = 0;
    group_proxy_instances = 0;
    shadow_instances = 0;
    cells_considered = 0;
    detail_mesh_instances = 0;
    proxy_mesh_instances = 0;
    mesh_buckets = 0;
    missing_meshes = 0;
    group_stats = {};
}

const MosaicDrawBucket* MosaicDrawPlan::find_bucket(std::string_view name) const {
    for (const MosaicDrawBucket& bucket : buckets) {
        if (bucket.name == name) {
            return &bucket;
        }
    }
    return nullptr;
}

u32 MosaicDrawPlan::bucket_instance_count(std::string_view name) const {
    const MosaicDrawBucket* bucket = find_bucket(name);
    return bucket != nullptr ? bucket->instance_count() : 0;
}

bool MosaicDrawPlan::has_instance_for(const CellCoord& cell, MosaicDrawTier tier) const {
    return std::any_of(instances.begin(), instances.end(), [&](const MosaicDrawInstance& instance) {
        return instance.cell == cell && instance.tier == tier;
    });
}

MosaicDrawBuilder::~MosaicDrawBuilder() = default;

bool MosaicDrawBuilder::enable_gpu_merge(rhi::Device& device, std::span<const u8> spirv, u32 max_vertices,
                                         u32 max_sources, std::string* error) {
#if defined(WHALE_MOSAIC_HAS_GPU_MERGE)
    auto merger = std::make_unique<renderer::HlodGpuMerge>();
    if (!merger->create(device, spirv, max_vertices, max_sources, error)) {
        return false;
    }
    gpu_merger_ = std::move(merger);
    gpu_device_ = &device;
    return true;
#else
    (void)device;
    (void)spirv;
    (void)max_vertices;
    (void)max_sources;
    if (error != nullptr) {
        error->assign("GPU merge is not available in this build configuration");
    }
    return false;
#endif
}

void MosaicDrawBuilder::set_config(const MosaicDrawConfig& config) {
    if (config_.content_root != config.content_root ||
        config_.hlod_mesh_directory != config.hlod_mesh_directory ||
        config_.group_mesh_directory != config.group_mesh_directory ||
        config_.authored_group_directory != config.authored_group_directory ||
        config_.authored_group_hlod != config.authored_group_hlod ||
        config_.atlas_group_material != config.atlas_group_material ||
        config_.atlas_material_name != config.atlas_material_name ||
        config_.atlas_source_textures != config.atlas_source_textures) {
        mesh_bounds_.clear();
        cooked_meshes_.clear();
        hlod_meshes_.clear();
 // Pending paths are relative to the outgoing content root.
        flush_group_file_deletions();
        for (const auto& [hash, product] : group_products_) {
            (void)hash;
            remove_group_file(product.info.mesh);
        }
        group_products_.clear();
        group_product_by_anchor_.clear();
        group_anchor_keys_.clear();
        generated_group_files_.clear();
        build_group_hashes_.clear();
        pending_group_file_deletions_.clear();
        cached_group_bytes_ = 0;
        shared_hlod_mesh_.clear();
        shared_hlod_resolved_ = false;
    }
    config_ = config;
}

void MosaicDrawBuilder::reset() {
    content_.clear();
    mesh_bounds_.clear();
    cooked_meshes_.clear();
    hlod_meshes_.clear();
    cell_sources_.clear();
    flush_group_file_deletions();
    for (const auto& [hash, product] : group_products_) {
        (void)hash;
        remove_group_file(product.info.mesh);
    }
    group_products_.clear();
    group_product_by_anchor_.clear();
    group_anchor_keys_.clear();
    generated_group_files_.clear();
    build_group_hashes_.clear();
    pending_group_file_deletions_.clear();
    cached_group_bytes_ = 0;
    last_stats_ = {};
    shared_hlod_mesh_.clear();
    shared_hlod_resolved_ = false;
    frame_ = 0;
}

const AABB* MosaicDrawBuilder::cached_content(const CellCoord& cell) const {
    const auto found = content_.find(cell);
    return found == content_.end() ? nullptr : &found->second;
}

const MosaicGroupProduct* MosaicDrawBuilder::cached_group_product(const CellCoord& anchor) const {
    const auto anchor_found = group_product_by_anchor_.find(anchor);
    if (anchor_found == group_product_by_anchor_.end()) {
        return nullptr;
    }
    const auto product = group_products_.find(anchor_found->second);
    return product == group_products_.end() ? nullptr : &product->second.info;
}

bool MosaicDrawBuilder::cached_product_decoded(std::string_view product) const noexcept {
    if (product.empty()) {
        return false;
    }
    const std::string key(product);
    return cooked_meshes_.contains(key) || mesh_bounds_.contains(key);
}

const MosaicDrawBuilder::CachedMeshBounds* MosaicDrawBuilder::mesh_bounds(std::string_view product) {
    if (product.empty() || config_.content_root.empty()) {
        return nullptr;
    }
    const std::string key(product);
    if (const auto found = mesh_bounds_.find(key); found != mesh_bounds_.end()) {
        return found->second.valid ? &found->second : nullptr;
    }

    CachedMeshBounds cached;
    asset::CookedMesh mesh;
    std::string error;
    const std::filesystem::path path = config_.content_root / key;
    if (asset::load_cooked_mesh(path, mesh, &error)) {
        const AABB bounds = AABB::from_min_max(Vec3{mesh.bounds_min.x, mesh.bounds_min.y, mesh.bounds_min.z},
                                               Vec3{mesh.bounds_max.x, mesh.bounds_max.y, mesh.bounds_max.z});
        if (bounds.is_valid()) {
            cached.bounds = bounds;
            cached.valid = true;
        } else {
            WHALE_LOG_WARN("game.mosaic", "cooked mesh '{}' has invalid bounds", key);
        }
    } else {
        WHALE_LOG_WARN("game.mosaic", "cooked mesh '{}' unavailable: {}", key, error);
    }
    const auto [position, inserted] = mesh_bounds_.emplace(key, cached);
    (void)inserted;
    return position->second.valid ? &position->second : nullptr;
}

const std::string& MosaicDrawBuilder::shared_hlod_mesh() {
    if (!shared_hlod_resolved_) {
        shared_hlod_resolved_ = true;
        shared_hlod_mesh_.clear();
        if (config_.hlod_meshes && !config_.content_root.empty() && !config_.hlod_mesh_directory.empty()) {
            const std::string shared = with_trailing_slash(config_.hlod_mesh_directory) + "proxy.kmesh";
            std::error_code error;
            if (std::filesystem::is_regular_file(config_.content_root / shared, error)) {
                shared_hlod_mesh_ = shared;
            }
        }
    }
    return shared_hlod_mesh_;
}

const asset::CookedMesh* MosaicDrawBuilder::cooked_mesh(std::string_view product) {
    if (product.empty() || config_.content_root.empty()) {
        return nullptr;
    }
    const std::string key(product);
    if (const auto found = cooked_meshes_.find(key); found != cooked_meshes_.end()) {
        return found->second.get();
    }
    auto mesh = std::make_shared<asset::CookedMesh>();
    std::string error;
    if (!asset::load_cooked_mesh(config_.content_root / key, *mesh, &error)) {
        WHALE_LOG_WARN("game.mosaic", "group merge source '{}' unavailable: {}", key, error);
        cooked_meshes_.emplace(key, nullptr);
        return nullptr;
    }
    const auto [position, inserted] = cooked_meshes_.emplace(key, std::move(mesh));
    (void)inserted;
    return position->second.get();
}

const std::string& MosaicDrawBuilder::per_cell_hlod_mesh(const CellCoord& cell) {
    static const std::string empty;
    if (!config_.hlod_meshes || config_.content_root.empty() || config_.hlod_mesh_directory.empty()) {
        return empty;
    }
    if (const auto found = hlod_meshes_.find(cell); found != hlod_meshes_.end()) {
        return found->second;
    }

    const std::string directory = with_trailing_slash(config_.hlod_mesh_directory);
    std::string key = directory + "cell_" + std::to_string(cell.x) + "_" + std::to_string(cell.z) + ".kmesh";
    std::error_code error;
    if (!std::filesystem::is_regular_file(config_.content_root / key, error)) {
        key.clear();
    }
    return hlod_meshes_.emplace(cell, std::move(key)).first->second;
}

const std::string& MosaicDrawBuilder::hlod_mesh_for(const CellCoord& cell) {
 // A world may ship one shared coarse proxy for every cell; the per-cell
 // footprint transform still places it. Per-cell products win so a cell can
 // carry a distinct merged mesh.
    const std::string& product = per_cell_hlod_mesh(cell);
    return product.empty() ? shared_hlod_mesh() : product;
}

void MosaicDrawBuilder::remove_group_file(std::string_view product) {
    if (product.empty() || generated_group_files_.count(std::string(product)) == 0u) {
        return;
    }
    std::error_code error;
    std::filesystem::remove(config_.content_root / std::string(product), error);
    generated_group_files_.erase(std::string(product));
 // (opt-in): a deleted product must not leave decoded
 // bytes/bounds behind; the next use reloads from the newly written file.
    invalidate_product_cache(product);
}

void MosaicDrawBuilder::defer_group_file_removal(std::string_view product) {
    if (!product.empty() && generated_group_files_.count(std::string(product)) != 0u) {
        pending_group_file_deletions_.insert(std::string(product));
    }
}

void MosaicDrawBuilder::flush_group_file_deletions() {
    for (const std::string& product : pending_group_file_deletions_) {
 // A file that became cached again before the flush is still in use.
        const bool referenced =
            std::any_of(group_products_.begin(), group_products_.end(),
                        [&product](const auto& entry) { return entry.second.info.mesh == product; });
        if (referenced) {
            continue;
        }
        if (generated_group_files_.count(product) == 0u) {
            continue;
        }
        std::error_code error;
        std::filesystem::remove(config_.content_root / product, error);
        generated_group_files_.erase(product);
 // Deferred removal is still the only file-deletion timing change: this
 // only drops stale decoded bytes/bounds at the same moment.
        invalidate_product_cache(product);
    }
    pending_group_file_deletions_.clear();
}

void MosaicDrawBuilder::prune_group_products(const std::map<CellCoord, AABB>& live_groups) {
    for (auto it = group_product_by_anchor_.begin(); it != group_product_by_anchor_.end();) {
        if (live_groups.contains(it->first)) {
            ++it;
        } else {
            group_anchor_keys_.erase(it->first);
            it = group_product_by_anchor_.erase(it);
        }
    }
 // Products are content-addressed, so several anchors may share one entry.
 // Drop every product no live anchor references; this is what keeps a long
 // traversal from accumulating every block it has ever visited.
    for (auto it = group_products_.begin(); it != group_products_.end();) {
        bool referenced = false;
        for (const auto& [anchor, hash] : group_product_by_anchor_) {
            (void)anchor;
            if (hash == it->first) {
                referenced = true;
                break;
            }
        }
        if (referenced) {
            ++it;
        } else {
            subtract_group_bytes(cached_group_bytes_, it->second.info);
            remove_group_file(it->second.info.mesh);
            it = group_products_.erase(it);
        }
    }
}

void MosaicDrawBuilder::enforce_group_cache_caps() {
 // This runs after the plan is fully assembled. Products evicted here may
 // still be referenced by that plan, so only the cache entry is dropped;
 // the file stays until the next build() has replaced the plan.
    const u32 cap = std::max<u32>(config_.group_cache_cap, 1u);
    const auto evict_lru = [this]() {
        auto victim = group_products_.end();
        for (auto candidate = group_products_.begin(); candidate != group_products_.end(); ++candidate) {
            if (victim == group_products_.end() ||
                candidate->second.last_used_frame < victim->second.last_used_frame ||
                (candidate->second.last_used_frame == victim->second.last_used_frame &&
                 candidate->first < victim->first)) {
                victim = candidate;
            }
        }
        if (victim == group_products_.end()) {
            return false;
        }
        subtract_group_bytes(cached_group_bytes_, victim->second.info);
        for (auto it = group_product_by_anchor_.begin(); it != group_product_by_anchor_.end();) {
            if (it->second == victim->first) {
                group_anchor_keys_.erase(it->first);
                it = group_product_by_anchor_.erase(it);
            } else {
                ++it;
            }
        }
        defer_group_file_removal(victim->second.info.mesh);
        group_products_.erase(victim);
        return true;
    };

    while (group_products_.size() > cap) {
        if (!evict_lru()) {
            break;
        }
    }
    while (cached_group_bytes_ > config_.group_cache_bytes && group_products_.size() > 1) {
        if (!evict_lru()) {
            break;
        }
    }
}

asset::Hash128 MosaicDrawBuilder::group_source_key(const std::vector<CellMeshSource>& sources,
                                                   GroupKeyFieldList& guard_fields) const {
 // v1 descriptor hash: byte-identical while the guard is off. Sources are
 // sorted by the caller before this call, so the seed is order-independent.
    asset::Hasher source_hasher;
    source_hasher.update(std::string_view{"whale.mosaic.group-source.v1"});
    for (const CellMeshSource& source : sources) {
 // Frame the strings; without a length prefix two different field splits can hash the
 // same bytes.
        source_hasher.update_u64(static_cast<u64>(source.identity.size()));
        source_hasher.update(source.identity);
        source_hasher.update_u64(static_cast<u64>(source.mesh.size()));
        source_hasher.update(source.mesh);
        source_hasher.update_u64(static_cast<u64>(source.material.size()));
        source_hasher.update(source.material);
        hash_matrix(source_hasher, source.transform);
    }
    const asset::Hash128 original_key = source_hasher.finish();
    if (!mosaic_group_rebuild_guard_enabled()) {
        return original_key;
    }

 // Guard extension: seed from the ORIGINAL descriptor hash, then add every
 // length-framed atlas/merge input. Two builders fed the same sources in a
 // different insertion order reach the same sorted source list and therefore
 // the same key and the same merged bytes.
    guard_fields.reserve(sources.size() + 5u);
    guard_fields.emplace_back("source_descriptor", original_key.hex());
    asset::Hasher guard_hasher;
    guard_hasher.update(std::string_view{"whale.mosaic.group-rebuild-guard.v1"});
    guard_hasher.update_u64(original_key.hi);
    guard_hasher.update_u64(original_key.lo);
    const auto add_field = [&guard_hasher, &guard_fields](std::string name, std::string value) {
        guard_hasher.update_u64(static_cast<u64>(name.size()));
        guard_hasher.update(name);
        guard_hasher.update_u64(static_cast<u64>(value.size()));
        guard_hasher.update(value);
        guard_fields.emplace_back(std::move(name), std::move(value));
    };
    for (usize index = 0; index < sources.size(); ++index) {
        add_field("source[" + std::to_string(index) + "].textures",
                  texture_list_text(sources[index].textures));
    }
    add_field("config.atlas_source_textures", texture_list_text(config_.atlas_source_textures));
    add_field("config.atlas_group_material", config_.atlas_group_material ? "true" : "false");
    add_field("config.weld_group_vertices", config_.weld_group_vertices ? "true" : "false");
    add_field("config.gpu_merge_hlod", config_.gpu_merge_hlod ? "true" : "false");
    return guard_hasher.finish();
}

void MosaicDrawBuilder::record_group_rebuild(const asset::Hash128& old_key,
                                             const GroupKeyFieldList& old_fields,
                                             const asset::Hash128& new_key,
                                             const GroupKeyFieldList& new_fields) {
    MosaicGroupRebuildReason reason;
    reason.old_key_hex = old_key.hex();
    reason.new_key_hex = new_key.hex();
    std::map<std::string, std::string> old_map;
    std::map<std::string, std::string> new_map;
    for (const auto& [name, value] : old_fields) {
        old_map[name] = value;
    }
    for (const auto& [name, value] : new_fields) {
        new_map[name] = value;
    }
    std::set<std::string> names;
    for (const auto& [name, value] : old_map) {
        (void)value;
        names.insert(name);
    }
    for (const auto& [name, value] : new_map) {
        (void)value;
        names.insert(name);
    }
    for (const std::string& name : names) {
        const std::string before = old_map.contains(name) ? old_map.at(name) : std::string{"<absent>"};
        const std::string after = new_map.contains(name) ? new_map.at(name) : std::string{"<absent>"};
        if (before == after) {
            continue;
        }
        if (reason.diffs.size() < kMaxRebuildReasonDiffs) {
            reason.diffs.push_back(MosaicGroupRebuildDiff{name, before, after});
        } else {
            ++reason.omitted_diffs;
        }
    }
    {
        std::lock_guard lock(g_group_rebuild_reason_mutex);
        g_group_rebuild_reason = std::move(reason);
    }
    g_group_rebuilds.fetch_add(1, std::memory_order_relaxed);
    g_group_rebuild_reason_entries.fetch_add(1, std::memory_order_relaxed);
}

void MosaicDrawBuilder::invalidate_product_cache(std::string_view product) {
    if (!mosaic_group_rebuild_guard_enabled() || product.empty()) {
        return;
    }
    const std::string key(product);
    const bool had_bytes = cooked_meshes_.erase(key) != 0u;
    const bool had_bounds = mesh_bounds_.erase(key) != 0u;
    if (had_bytes || had_bounds) {
        g_group_rebuild_invalidations.fetch_add(1, std::memory_order_relaxed);
    }
}

const MosaicGroupProduct* MosaicDrawBuilder::group_product(const CellCoord& anchor,
                                                           std::vector<CellMeshSource>& sources,
                                                           MosaicDrawPlan& out) {
    if (sources.empty()) {
        ++out.group_stats.group_empty_fallbacks;
        return nullptr;
    }
    std::sort(sources.begin(), sources.end(), [](const CellMeshSource& a, const CellMeshSource& b) {
        if (a.identity != b.identity) {
            return a.identity < b.identity;
        }
        if (a.mesh != b.mesh) {
            return a.mesh < b.mesh;
        }
        if (a.material != b.material) {
            return a.material < b.material;
        }
 // Final tie-break: two sources with equal identity/mesh/material must still
 // have a total order, or `std::sort` (unstable) can reorder them between runs
 // and change the merged bytes for the same block.
        return std::lexicographical_compare(std::begin(a.transform.m), std::end(a.transform.m),
                                            std::begin(b.transform.m), std::end(b.transform.m));
    });

    GroupKeyFieldList guard_fields;
    const asset::Hash128 source_key = group_source_key(sources, guard_fields);

    if (config_.authored_group_hlod && !config_.content_root.empty() &&
        !config_.authored_group_directory.empty()) {
        const std::string authored_path = with_trailing_slash(config_.authored_group_directory) + "group_" +
                                          std::to_string(anchor.x) + "_" + std::to_string(anchor.z) +
                                          ".kmesh";
        std::error_code authored_error;
        if (std::filesystem::is_regular_file(config_.content_root / authored_path, authored_error)) {
            const asset::CookedMesh* authored_mesh = cooked_mesh(authored_path);
            const CachedMeshBounds* authored_bounds = mesh_bounds(authored_path);
            if (authored_mesh != nullptr && authored_bounds != nullptr && authored_bounds->valid) {
                asset::Hasher authored_hasher;
                authored_hasher.update(std::string_view{"whale.mosaic.authored-group.v1"});
                authored_hasher.update(authored_path);
                authored_hasher.update_u64(source_key.hi);
                authored_hasher.update_u64(source_key.lo);
                const std::string authored_hex = authored_hasher.finish().hex();
                auto [authored_position, authored_inserted] = group_products_.try_emplace(authored_hex);
                if (authored_inserted) {
                    authored_position->second.info.hash = authored_hasher.finish();
                    authored_position->second.info.hash_hex = authored_hex;
                    authored_position->second.info.mesh = authored_path;
                    authored_position->second.info.bounds = authored_bounds->bounds;
                    authored_position->second.info.vertices =
                        static_cast<u32>(authored_mesh->vertices.size());
                    authored_position->second.info.indices = static_cast<u32>(authored_mesh->indices.size());
                    authored_position->second.info.sources = static_cast<u32>(sources.size());
                    authored_position->second.source_key = source_key;
                    authored_position->second.guard_fields = guard_fields;
                }
 // Under the guard, prime the decoded-product caches for this path
 // so eviction invalidation is observable and a later rebuild
 // re-reads the freshly written product file instead of stale bytes.
                if (mosaic_group_rebuild_guard_enabled()) {
                    (void)cooked_mesh(authored_path);
                    (void)mesh_bounds(authored_path);
                }
                authored_position->second.last_used_frame = frame_;
                group_product_by_anchor_[anchor] = authored_hex;
                group_anchor_keys_[anchor] = GroupAnchorKey{source_key, guard_fields};
                build_group_hashes_.insert(authored_hex);
                return &authored_position->second.info;
            }
        }
    }

    const auto anchor_found = group_product_by_anchor_.find(anchor);
    if (anchor_found != group_product_by_anchor_.end()) {
        if (const auto product = group_products_.find(anchor_found->second);
            product != group_products_.end()) {
            product->second.last_used_frame = frame_;
            build_group_hashes_.insert(anchor_found->second);
 // Gate OFF keeps the v1 product-level comparison byte-for-byte;
 // gate ON compares the anchor's own key so one content-addressed
 // product shared by several anchors cannot mask a real change.
            const bool guarded = mosaic_group_rebuild_guard_enabled();
            const auto key_found = group_anchor_keys_.find(anchor);
            const bool use_anchor_key = guarded && key_found != group_anchor_keys_.end();
            const asset::Hash128& previous_key =
                use_anchor_key ? key_found->second.source_key : product->second.source_key;
            if (previous_key == source_key) {
 // the reference's equal-hash reject: unchanged sources are a cache hit,
 // zero rebuilds, and no reason at all.
                ++out.group_stats.group_cache_hits;
                if (guarded) {
                    g_group_rebuild_hits.fetch_add(1, std::memory_order_relaxed);
                }
                return &product->second.info;
            }
 // The block content changed. Keep the old content-addressed entry
 // until it is evicted, but rebuild for this anchor. Under the guard
 // record a bounded reason (old/new key + at most 8 field diffs).
            if (use_anchor_key) {
                record_group_rebuild(key_found->second.source_key, key_found->second.guard_fields, source_key,
                                     guard_fields);
            }
            group_anchor_keys_.erase(anchor);
            group_product_by_anchor_.erase(anchor_found);
        } else {
            group_anchor_keys_.erase(anchor);
            group_product_by_anchor_.erase(anchor_found);
        }
    }

    if (out.group_stats.group_products_built >= config_.group_build_budget || config_.content_root.empty() ||
        config_.group_mesh_directory.empty()) {
        ++out.group_stats.group_skipped;
        return nullptr;
    }

    std::vector<asset::MeshMergeItem> items;
    items.reserve(sources.size());
    for (const CellMeshSource& source : sources) {
        asset::MeshMergeItem item;
        item.identity = source.identity;
        item.material = source.material;
        item.transform = source.transform;
        if (source.unit_box) {
            item.mesh = &asset::unit_box_mesh();
        } else {
            item.mesh = cooked_mesh(source.mesh);
        }
        if (item.mesh != nullptr) {
            items.push_back(std::move(item));
        }
    }
    if (items.empty()) {
        ++out.group_stats.group_skipped;
        return nullptr;
    }

    std::string atlas_material;
    if (config_.atlas_group_material) {
        std::deque<asset::CookedTexture> atlas_storage; // stable addresses for atlas items
        std::vector<asset::TextureAtlasItem> atlas_items;
        std::vector<std::string> atlas_owners;
        for (const CellMeshSource& source : sources) {
            const std::vector<std::string>& textures =
                source.textures.empty() ? config_.atlas_source_textures : source.textures;
            for (const std::string& texture : textures) {
                std::ifstream file(config_.content_root / texture, std::ios::binary);
                if (!file) {
                    continue;
                }
                const std::vector<u8> bytes((std::istreambuf_iterator<char>(file)),
                                            std::istreambuf_iterator<char>());
                asset::CookedTexture cooked;
                std::string parse_error;
                if (!asset::parse_cooked_texture(bytes, cooked, &parse_error)) {
                    continue;
                }
                atlas_storage.push_back(std::move(cooked));
                atlas_items.push_back(
                    asset::TextureAtlasItem{&atlas_storage.back(), source.identity + "|" + texture});
                atlas_owners.push_back(source.identity);
            }
        }
        if (!atlas_items.empty()) {
            asset::TextureAtlasResult atlas;
            std::string atlas_error;
            if (asset::build_texture_atlas(atlas_items, atlas, &atlas_error)) {
                const std::string material_path = "materials/" + config_.atlas_material_name + ".ktex";
                std::error_code atlas_file_error;
                const std::filesystem::path material_file = config_.content_root / material_path;
                if (!std::filesystem::is_regular_file(material_file, atlas_file_error)) {
                    std::filesystem::create_directories(material_file.parent_path(), atlas_file_error);
                    const std::vector<u8> encoded = asset::encode_cooked_texture(atlas.atlas);
                    std::ofstream material_stream(material_file, std::ios::binary | std::ios::trunc);
                    if (material_stream) {
                        material_stream.write(reinterpret_cast<const char*>(encoded.data()),
                                              static_cast<std::streamsize>(encoded.size()));
                    }
                }
                atlas_material = config_.atlas_material_name;
                for (usize index = 0; index < atlas_items.size(); ++index) {
                    for (asset::MeshMergeItem& item : items) {
                        if (item.identity == atlas_owners[index]) {
                            item.uv_rect = atlas.placements[index].uv_rect;
                        }
                    }
                }
            } else {
                WHALE_LOG_WARN("game.mosaic", "group atlas failed: {}", atlas_error);
            }
        }
    }

    asset::CookedMesh merged;
    asset::Hash128 content_hash;
    asset::MeshMergeStats merge_stats;
    std::string error;
    asset::MeshMergeOptions merge_options;
    merge_options.weld_vertices = config_.weld_group_vertices;
#if defined(WHALE_MOSAIC_HAS_GPU_MERGE)
    if (config_.gpu_merge_hlod && gpu_merger_ != nullptr && gpu_device_ != nullptr) {
        renderer::HlodGpuMerge* merger = gpu_merger_.get();
        rhi::Device* device = gpu_device_;
        merge_options.transform_positions = [merger, device](f32* positions, u32 vertex_count,
                                                             const u32* sources, const Mat4* transforms,
                                                             u32 transform_count) {
            if (vertex_count <= merger->max_vertices() && transform_count <= merger->max_sources()) {
                std::string gpu_error;
                if (merger->transform(*device,
                                      std::span<f32>(positions, static_cast<usize>(vertex_count) * 4u),
                                      std::span<const u32>(sources, vertex_count),
                                      std::span<const f32>(reinterpret_cast<const f32*>(transforms),
                                                           static_cast<usize>(transform_count) * 16u),
                                      &gpu_error)) {
                    return;
                }
                WHALE_LOG_WARN("game.mosaic", "GPU HLOD merge failed: {}", gpu_error);
            }
 // Fallback: same transform on the CPU so an over-capacity block never
 // produces a partial product.
            for (u32 index = 0; index < vertex_count; ++index) {
                const Vec3 local{positions[index * 4u], positions[index * 4u + 1u],
                                 positions[index * 4u + 2u]};
                const Vec3 world = transforms[sources[index]].transform_point(local);
                positions[index * 4u] = world.x;
                positions[index * 4u + 1u] = world.y;
                positions[index * 4u + 2u] = world.z;
            }
        };
    }
#endif
    if (!asset::merge_meshes(items, merged, content_hash, &merge_stats, &error, merge_options)) {
        WHALE_LOG_WARN("game.mosaic", "group merge at ({}, {}) failed: {}", anchor.x, anchor.z, error);
        ++out.group_stats.group_skipped;
        return nullptr;
    }

    const std::string hash_hex = content_hash.hex();
    const std::string product_path =
        with_trailing_slash(config_.group_mesh_directory) + "group_" + hash_hex + ".kmesh";
    std::error_code file_error;
    if (!std::filesystem::is_regular_file(config_.content_root / product_path, file_error)) {
        const std::vector<u8> bytes = asset::encode_cooked_mesh(merged);
        if (!write_product_atomic(config_.content_root / product_path, bytes)) {
            WHALE_LOG_WARN("game.mosaic", "group product '{}' could not be written", product_path);
            ++out.group_stats.group_skipped;
            return nullptr;
        }
        generated_group_files_.insert(product_path);
    }

    const usize product_bytes =
        merge_stats.vertices * sizeof(asset::MeshVertex) + merge_stats.indices * sizeof(u32);
    auto [position, inserted] = group_products_.try_emplace(hash_hex);
    if (inserted) {
        position->second.info.hash = content_hash;
        position->second.info.hash_hex = hash_hex;
        position->second.info.mesh = product_path;
        position->second.info.material = atlas_material;
        position->second.info.bounds =
            AABB::from_min_max(Vec3{merged.bounds_min.x, merged.bounds_min.y, merged.bounds_min.z},
                               Vec3{merged.bounds_max.x, merged.bounds_max.y, merged.bounds_max.z});
        position->second.info.vertices = static_cast<u32>(merge_stats.vertices);
        position->second.info.indices = static_cast<u32>(merge_stats.indices);
        position->second.info.sources = static_cast<u32>(merge_stats.source_count);
        position->second.source_key = source_key;
        position->second.guard_fields = guard_fields;
        cached_group_bytes_ += product_bytes;
 // Prime the decoded-product caches under the guard only. The cache is
 // bounded with the product itself and is invalidated on file removal.
        if (mosaic_group_rebuild_guard_enabled()) {
            (void)cooked_mesh(product_path);
            (void)mesh_bounds(product_path);
        }
    }
    position->second.last_used_frame = frame_;
    group_product_by_anchor_[anchor] = hash_hex;
    group_anchor_keys_[anchor] = GroupAnchorKey{source_key, guard_fields};
    ++out.group_stats.group_products_built;
    build_group_hashes_.insert(hash_hex);

 // Enforce the product-count cap first while this build is still running.
 // Every hash already emitted by build() is protected: an earlier block's
 // product is a legal cache victim only once its plan reference is gone.
 // The product just used this frame is retained even when a single merge
 // exceeds the byte budget; the next distinct product evicts it.
    const u32 cap = std::max<u32>(config_.group_cache_cap, 1u);
    while (group_products_.size() > cap) {
        auto victim = group_products_.end();
        for (auto candidate = group_products_.begin(); candidate != group_products_.end(); ++candidate) {
            if (build_group_hashes_.contains(candidate->first)) {
                continue;
            }
            if (victim == group_products_.end() ||
                candidate->second.last_used_frame < victim->second.last_used_frame ||
                (candidate->second.last_used_frame == victim->second.last_used_frame &&
                 candidate->first < victim->first)) {
                victim = candidate;
            }
        }
        if (victim == group_products_.end()) {
            break;
        }
        subtract_group_bytes(cached_group_bytes_, victim->second.info);
        for (auto it = group_product_by_anchor_.begin(); it != group_product_by_anchor_.end();) {
            if (it->second == victim->first) {
                group_anchor_keys_.erase(it->first);
                it = group_product_by_anchor_.erase(it);
            } else {
                ++it;
            }
        }
        defer_group_file_removal(victim->second.info.mesh);
        group_products_.erase(victim);
    }
    while (cached_group_bytes_ > config_.group_cache_bytes && group_products_.size() > 1) {
        auto victim = group_products_.end();
        for (auto candidate = group_products_.begin(); candidate != group_products_.end(); ++candidate) {
            if (build_group_hashes_.contains(candidate->first)) {
                continue;
            }
            if (victim == group_products_.end() ||
                candidate->second.last_used_frame < victim->second.last_used_frame ||
                (candidate->second.last_used_frame == victim->second.last_used_frame &&
                 candidate->first < victim->first)) {
                victim = candidate;
            }
        }
        if (victim == group_products_.end()) {
            break;
        }
        subtract_group_bytes(cached_group_bytes_, victim->second.info);
        for (auto it = group_product_by_anchor_.begin(); it != group_product_by_anchor_.end();) {
            if (it->second == victim->first) {
                group_anchor_keys_.erase(it->first);
                it = group_product_by_anchor_.erase(it);
            } else {
                ++it;
            }
        }
        defer_group_file_removal(victim->second.info.mesh);
        group_products_.erase(victim);
    }
    return &group_products_.find(hash_hex)->second.info;
}

void MosaicDrawBuilder::build(const Mosaic& partition, const Scene& scene, const Vec3& camera,
                              MosaicDrawPlan& out, f32 dt) {
    (void)dt;
    out.clear();
    out.camera = camera;
    if (!config_.content_root.empty()) {
        out.content_root = config_.content_root.string();
    }
    ++frame_;
 // The previous plan is no longer reachable (out was cleared above), so its
 // deferred evictions can be applied before this build cooks anything.
    flush_group_file_deletions();
    build_group_hashes_.clear();
    if (!config_.enabled) {
        content_.clear();
        hlod_meshes_.clear();
        cell_sources_.clear();
        for (const auto& [hash, product] : group_products_) {
            (void)hash;
            remove_group_file(product.info.mesh);
        }
        group_products_.clear();
        group_product_by_anchor_.clear();
        group_anchor_keys_.clear();
        generated_group_files_.clear();
        pending_group_file_deletions_.clear();
        cached_group_bytes_ = 0;
        last_stats_ = {};
        return;
    }

    const CellGrid& grid = partition.grid();
    const i32 radius = std::clamp(config_.cell_radius > 0 ? config_.cell_radius
                                                          : std::max<i32>(partition.config().hlod_radius, 0),
                                  0, kMaxDrawCellRadius);
    const CellCoord camera_cell = grid.cell_at(camera);
    const std::vector<CellCoord> cells = grid.cells_in_radius(camera_cell, radius);
    const f32 detail_size = config_.detail_size_m > 0.0f ? config_.detail_size_m : kDefaultDetailSize;
    const f32 proxy_size = config_.proxy_size_m > 0.0f ? config_.proxy_size_m : kDefaultProxySize;
    const WorldAsset* asset = partition.world_asset();

    const i32 group_cells = static_cast<i32>(std::max<u32>(config_.group_cells, 1u));
 // Group-tier cells merge into one far proxy per block. Accumulating the
 // footprints (not just the cell grid) keeps the fallback block centred on
 // the geometry it replaces and gives the merged product its source list.
    std::map<CellCoord, AABB> group_bounds;
    std::map<CellCoord, std::vector<CellCoord>> group_members;

    for (const CellCoord& cell : cells) {
        ++out.cells_considered;
        const DrawClass draw_class = classify_cell(partition, cell);
        if (draw_class == DrawClass::Cull) {
            content_.erase(cell);
            continue;
        }

 // Content footprint of the cell this frame: the union of its detail
 // instances while resident, or the cached footprint once it is a proxy.
        AABB cell_content;
        bool has_content = false;

        if (draw_class == DrawClass::Detail) {
            ++out.loaded_cells;
            const std::vector<Entity>& owned = partition.owned_entities(cell);
            entity_scratch_.assign(owned.begin(), owned.end());
            std::sort(entity_scratch_.begin(), entity_scratch_.end());
            std::vector<CellMeshSource> cell_sources;
            u32 slot = 0;
            for (const Entity entity : entity_scratch_) {
 // Inactive data layers hide the entity; it must not draw.
                if (scene.registry().has<HiddenTag>(entity)) {
                    continue;
                }
                const Mat4 world = scene.transforms().world_matrix(entity);
                const std::vector<std::string>& layers = partition.entity_layers_ref(entity);
                const std::string_view layer =
                    layers.empty() ? std::string_view{"Default"} : std::string_view(layers.front());

 // Authored actor record: the cooked mesh/material reference is
 // stable across unload/reload and lives in the world manifest.
                std::string_view mesh_product;
                std::string_view material_product;
                std::string actor_name;
                if (const NameComponent* name = scene.registry().try_get<NameComponent>(entity);
                    name != nullptr) {
                    actor_name = name->name;
                }
                if (asset != nullptr && !actor_name.empty()) {
                    if (const ActorRecord* record = asset->find_actor_by_name(actor_name);
                        record != nullptr) {
                        mesh_product = record->mesh;
                        material_product = record->material;
                    }
                }

                const CachedMeshBounds* mesh = mesh_bounds(mesh_product);
                MosaicDrawInstance instance;
                instance.key = actor_key(scene, cell, entity, slot);
                instance.cell = cell;
                instance.tier = MosaicDrawTier::Detail;
                instance.cast_shadow = config_.shadows;
                if (mesh != nullptr) {
                    instance.transform = world;
                    instance.bounds = transform_bounds(mesh->bounds, world);
                    instance.bounds = instance.bounds.is_valid() ? instance.bounds : unit_box_at(world);
                } else {
                    if (!mesh_product.empty()) {
                        ++out.missing_meshes;
                    }
                    AABB bounds = unit_box_at(world);
                    bounds = expand_to_min_edge(bounds, detail_size);
                    instance.bounds = bounds;
                    instance.transform = box_transform(bounds);
                }
                cell_content.expand(instance.bounds);

                CellMeshSource source;
 // The entity handle is recycled across a cell unload/reload and the slot ordinal
 // changes when any sibling is added or removed, so neither belongs in a content
 // address. A named actor uses its stable name; an unnamed actor (which draws the
 // shared unit box, so its mesh/material fields are empty) uses the resolved world
 // transform.
                std::string identity = "cell:" + std::to_string(cell.x) + "," + std::to_string(cell.z);
                if (!actor_name.empty()) {
                    identity += "|name:" + actor_name;
                } else {
                    identity += "|mesh:" + std::string(mesh_product);
                    identity += "|material:" + std::string(material_product);
                    asset::Hasher transform_hasher;
                    hash_matrix(transform_hasher, instance.transform);
                    identity += "|t:" + transform_hasher.finish().hex();
                }
                source.identity = std::move(identity);
                source.mesh = mesh != nullptr ? std::string(mesh_product) : std::string{};
                source.material = std::string(material_product);
                source.transform = instance.transform;
                source.unit_box = mesh == nullptr;
 // Diagnostic source-texture hook: empty by default, so v1
 // sources and merged bytes are untouched.
                source.textures = mosaic_group_source_textures(source.identity);
                cell_sources.push_back(std::move(source));

                push_instance(out,
                              bucket_index(out, layer, mesh != nullptr ? mesh_product : std::string_view{},
                                           mesh != nullptr ? material_product : std::string_view{}),
                              std::move(instance));
                ++slot;
            }
            if (cell_content.is_valid()) {
                has_content = true;
                content_[cell] = cell_content;
            } else {
                content_.erase(cell);
            }
            if (cell_sources.empty()) {
                cell_sources_.erase(cell);
            } else {
                std::sort(
                    cell_sources.begin(), cell_sources.end(),
                    [](const CellMeshSource& a, const CellMeshSource& b) { return a.identity < b.identity; });
                cell_sources_[cell] = std::move(cell_sources);
            }
        } else {
            if (const auto cached = content_.find(cell); cached != content_.end()) {
                cell_content = cached->second;
                has_content = true;
            }
            if (!has_content) {
                const Vec3 center = grid.cell_center(cell);
                const f32 height = std::max(config_.proxy_base_height_m, 1.0f);
                cell_content = AABB::from_min_max(
                    Vec3{center.x - proxy_size * 0.5f, -height, center.z - proxy_size * 0.5f},
                    Vec3{center.x + proxy_size * 0.5f, 0.0f, center.z + proxy_size * 0.5f});
                has_content = true;
            }
            const AABB proxy_bounds = expand_to_min_edge(cell_content, proxy_size);
            content_[cell] = cell_content;
            ++out.proxy_cells;

            if (draw_class == DrawClass::Coarse) {
                ++out.coarse_proxy_cells;
                const std::string& mesh_product = hlod_mesh_for(cell);
                const CachedMeshBounds* mesh = mesh_bounds(mesh_product);
                MosaicDrawInstance instance;
                instance.key = mosaic_instance_key(cell, 0, MosaicDrawTier::Proxy);
                instance.cell = cell;
                instance.tier = MosaicDrawTier::Proxy;
                instance.cast_shadow = config_.shadows;
                if (mesh != nullptr) {
 // The cooked proxy is authored as a unit box around the
 // origin; the instance matrix keeps the cached footprint
 // centre and extent, so the handoff does not move the cell.
                    instance.transform =
                        Mat4::translation(proxy_bounds.center()) * Mat4::scale(proxy_bounds.size());
                    instance.bounds = transform_bounds(mesh->bounds, instance.transform);
                    instance.bounds = instance.bounds.is_valid() ? instance.bounds : proxy_bounds;
                } else {
                    if (!mesh_product.empty()) {
                        ++out.missing_meshes;
                    }
                    instance.bounds = proxy_bounds;
                    instance.transform = box_transform(proxy_bounds);
                }
                const std::string_view hlod_mesh =
                    mesh != nullptr ? std::string_view(mesh_product) : std::string_view{};
                const std::string_view hlod_material =
                    mesh != nullptr ? std::string_view(config_.hlod_material) : std::string_view{};
                push_instance(out, bucket_index(out, "HLOD", hlod_mesh, hlod_material), std::move(instance));
            } else {
                ++out.group_proxy_cells;
                const CellCoord anchor{group_axis(cell.x, group_cells), group_axis(cell.z, group_cells)};
                group_bounds[anchor].expand(proxy_bounds);
                group_members[anchor].push_back(cell);
            }
        }

 // One thin slab per considered cell: the streamed extent is visible and
 // the detail/proxy boxes cast onto it. The slab top sits on the cell's
 // content floor (0 for an empty cell) so it never hides the props.
        if (config_.ground_slab) {
            const AABB cell_bounds = grid.cell_bounds(cell);
            const f32 thickness = std::max(config_.ground_slab_thickness_m, 0.05f);
            const f32 top = has_content ? cell_content.min.y : 0.0f;
            const AABB slab = AABB::from_min_max(Vec3{cell_bounds.min.x, top - thickness, cell_bounds.min.z},
                                                 Vec3{cell_bounds.max.x, top, cell_bounds.max.z});
            MosaicDrawInstance instance;
            instance.key = mosaic_instance_key(cell, 0x7fffffffu, MosaicDrawTier::Ground);
            instance.cell = cell;
            instance.tier = MosaicDrawTier::Ground;
            instance.bounds = slab;
            instance.transform = box_transform(slab);
            instance.cast_shadow = false;
            push_instance(out,
                          bucket_index(out, ((cell.x + cell.z) & 1) != 0 ? "CellGroundAlt" : "CellGround"),
                          std::move(instance));
            ++out.ground_instances;
        }
    }

 // Emit one far proxy per Group block. A block first tries its deterministic
 // cooked merge: retained resident mesh snapshots take precedence, then the
 // per-cell coarse products. A block with no resident source, or one whose
 // build was deferred by the budget, uses the old shared-proxy fallback.
    for (const auto& [anchor, group_cell_bounds] : group_bounds) {
        const AABB block_bounds = expand_to_min_edge(group_cell_bounds, proxy_size);
        std::vector<CellMeshSource> sources;
        for (const CellCoord& cell : group_members[anchor]) {
            if (const auto retained = cell_sources_.find(cell); retained != cell_sources_.end()) {
                if (mosaic_group_rebuild_guard_enabled()) {
 // Retained cell sources were captured before this build. The
 // diagnostic texture hook can change between frames, so
 // refresh it here to make the guarded source key live.
                    for (CellMeshSource& source : retained->second) {
                        source.textures = mosaic_group_source_textures(source.identity);
                    }
                }
                sources.insert(sources.end(), retained->second.begin(), retained->second.end());
                continue;
            }
            const std::string& coarse_product = per_cell_hlod_mesh(cell);
            if (coarse_product.empty()) {
                continue;
            }
            AABB proxy_bounds;
            if (const auto cached = content_.find(cell); cached != content_.end()) {
                proxy_bounds = expand_to_min_edge(cached->second, proxy_size);
            } else {
                const Vec3 center = grid.cell_center(cell);
                const f32 height = std::max(config_.proxy_base_height_m, 1.0f);
                proxy_bounds = AABB::from_min_max(
                    Vec3{center.x - proxy_size * 0.5f, -height, center.z - proxy_size * 0.5f},
                    Vec3{center.x + proxy_size * 0.5f, 0.0f, center.z + proxy_size * 0.5f});
            }
            CellMeshSource source;
            source.identity =
                "cell:" + std::to_string(cell.x) + "," + std::to_string(cell.z) + "|coarse:" + coarse_product;
            source.mesh = coarse_product;
            source.material = config_.hlod_material;
            source.transform = Mat4::translation(proxy_bounds.center()) * Mat4::scale(proxy_bounds.size());
            source.unit_box = false;
            source.textures = mosaic_group_source_textures(source.identity);
            sources.push_back(std::move(source));
        }

        const MosaicGroupProduct* product = group_product(anchor, sources, out);
        const std::string_view mesh_product =
            product != nullptr ? std::string_view(product->mesh) : std::string_view{};
        MosaicDrawInstance instance;
        instance.key = mosaic_instance_key(anchor, kGroupProxySlot, MosaicDrawTier::Proxy);
        instance.cell = anchor;
        instance.tier = MosaicDrawTier::Proxy;
        instance.grouped = true;
        instance.cast_shadow = config_.shadows;
        if (product != nullptr) {
 // The merged product is already in world space; its bounds are the
 // exact AABB of the merged vertices.
            instance.transform = Mat4::identity();
            instance.bounds = product->bounds;
        } else {
            const std::string& shared_product = shared_hlod_mesh();
            const CachedMeshBounds* mesh = mesh_bounds(shared_product);
            if (mesh != nullptr) {
                instance.transform =
                    Mat4::translation(block_bounds.center()) * Mat4::scale(block_bounds.size());
                instance.bounds = transform_bounds(mesh->bounds, instance.transform);
                instance.bounds = instance.bounds.is_valid() ? instance.bounds : block_bounds;
            } else {
                if (!shared_product.empty()) {
                    ++out.missing_meshes;
                }
                instance.bounds = block_bounds;
                instance.transform = box_transform(block_bounds);
            }
        }
        const std::string_view resolved_mesh =
            product != nullptr
                ? mesh_product
                : (mesh_bounds(shared_hlod_mesh()) != nullptr ? std::string_view(shared_hlod_mesh())
                                                              : std::string_view{});
        const std::string_view resolved_material =
            !resolved_mesh.empty()
                ? (product != nullptr && !product->material.empty() ? std::string_view(product->material)
                                                                    : std::string_view(config_.hlod_material))
                : std::string_view{};
        push_instance(out, bucket_index(out, "HLOD", resolved_mesh, resolved_material), std::move(instance));
        ++out.group_proxy_instances;
    }
    out.group_stats.cached_group_products = static_cast<u32>(group_products_.size());
    out.group_stats.cached_group_bytes = cached_group_bytes_;

 // Drop cached data that left the represented ring. Both maps are keyed by
 // cell, so without this prune a long traversal grows them once per visited
 // cell. In-ring cells reuse their existing node, so a cached cell does not
 // reallocate.
    const auto in_ring = [&cells](const CellCoord& cell) {
        return std::binary_search(cells.begin(), cells.end(), cell);
    };
    for (auto it = content_.begin(); it != content_.end();) {
        if (in_ring(it->first)) {
            ++it;
        } else {
            it = content_.erase(it);
        }
    }
    for (auto it = hlod_meshes_.begin(); it != hlod_meshes_.end();) {
        if (in_ring(it->first)) {
            ++it;
        } else {
            it = hlod_meshes_.erase(it);
        }
    }
    for (auto it = cell_sources_.begin(); it != cell_sources_.end();) {
        if (in_ring(it->first)) {
            ++it;
        } else {
            it = cell_sources_.erase(it);
        }
    }
    prune_group_products(group_bounds);
    enforce_group_cache_caps();

    out.group_stats.cached_group_products = static_cast<u32>(group_products_.size());
    out.group_stats.cached_group_bytes = cached_group_bytes_;
    out.group_stats.total_group_builds =
        last_stats_.total_group_builds + out.group_stats.group_products_built;
    out.group_stats.total_group_cache_hits =
        last_stats_.total_group_cache_hits + out.group_stats.group_cache_hits;
    out.group_stats.total_group_skips = last_stats_.total_group_skips + out.group_stats.group_skipped;
    last_stats_ = out.group_stats;
}

} // namespace whale::game
