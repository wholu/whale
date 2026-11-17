#include "whale/game/CookedContent.h"

#include "whale/asset/PatchStore.h"
#include "whale/core/Log.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <utility>

namespace whale::game {
namespace {

constexpr usize kMaxFallbackReasons = 16;

[[nodiscard]] std::string normalize_path(std::string_view path) {
    std::string text(path);
    std::replace(text.begin(), text.end(), '\\', '/');
    while (text.size() >= 2 && text[0] == '.' && text[1] == '/') {
        text.erase(0, 2);
    }
    return text;
}

[[nodiscard]] std::string path_stem(std::string_view path) {
    const std::string text = normalize_path(path);
    const usize slash = text.find_last_of('/');
    const usize begin = slash == std::string::npos ? 0 : slash + 1;
    const usize dot = text.find_last_of('.');
    if (dot == std::string::npos || dot < begin) {
        return text.substr(begin);
    }
    return text.substr(begin, dot - begin);
}

[[nodiscard]] bool has_product_kind(const asset::ManifestAsset& entry, asset::ProductKind kind) {
    return std::any_of(entry.products.begin(), entry.products.end(),
                       [kind](const asset::ProductInfo& product) { return product.kind == kind; });
}

[[nodiscard]] const asset::ProductInfo* find_product_kind(const asset::ManifestAsset& entry,
                                                          asset::ProductKind kind) {
    for (const asset::ProductInfo& product : entry.products) {
        if (product.kind == kind) {
            return &product;
        }
    }
    return nullptr;
}

[[nodiscard]] const asset::ManifestAsset* find_mesh_asset(const asset::CookedManifest& manifest,
                                                          std::string_view mesh_path) {
    const std::string target = normalize_path(mesh_path);
    const std::string target_stem = path_stem(target);
    for (const asset::ManifestAsset& entry : manifest.assets) {
        if (!has_product_kind(entry, asset::ProductKind::Mesh)) {
            continue;
        }
        if (normalize_path(entry.source) == target) {
            return &entry;
        }
    }
    for (const asset::ManifestAsset& entry : manifest.assets) {
        if (!has_product_kind(entry, asset::ProductKind::Mesh)) {
            continue;
        }
        if (path_stem(entry.source) == target_stem || entry.name == target_stem) {
            return &entry;
        }
    }
    return nullptr;
}

[[nodiscard]] const asset::ManifestAsset* find_texture_asset(const asset::CookedManifest& manifest,
                                                             std::string_view material_name) {
    for (const asset::ManifestAsset& entry : manifest.assets) {
        if (!has_product_kind(entry, asset::ProductKind::Texture)) {
            continue;
        }
        if (entry.name == material_name || path_stem(entry.source) == material_name) {
            return &entry;
        }
    }
    return nullptr;
}

[[nodiscard]] std::string join_notes(const std::vector<std::string>& notes) {
    std::string text;
    for (const std::string& note : notes) {
        if (!text.empty()) {
            text += "; ";
        }
        text += note;
    }
    return text;
}

// Keeps the diagnostic list deterministic and bounded.
void add_reason(ContentDiagnostics& diagnostics, std::string reason, std::set<std::string>& seen) {
    if (reason.empty() || seen.contains(reason)) {
        return;
    }
    seen.insert(reason);
    if (diagnostics.fallback_reasons.size() < kMaxFallbackReasons) {
        diagnostics.fallback_reasons.push_back(std::move(reason));
    }
}

// Process-wide lifecycle state. The game opens one content facade at a time;
// the observer table is snapshotted per broadcast so reentrant listeners are
// safe without holding a lock across a callback.
struct LifecycleState {
    bool enabled = false;
    bool mounted = false;
    u64 generation = 0;
    u64 next_observer_id = 1;
    u32 broadcast_depth = 0;
    std::vector<std::pair<u64, CookedLifecycleObserver>> observers;
    CookedLifecycleStats stats;
};

LifecycleState& lifecycle_state() {
    static LifecycleState state;
    return state;
}

void broadcast_lifecycle(CookedLifecycleKind kind, u64 generation, usize mount_count) {
    LifecycleState& state = lifecycle_state();
    if (!state.enabled) {
        return;
    }
    if (state.broadcast_depth != 0) {
        // A listener that re-enters close()/open() must not deliver a second
        // event from inside the one already in flight.
        ++state.stats.reentrant_broadcasts_suppressed;
        return;
    }

    std::vector<CookedLifecycleObserver> listeners;
    listeners.reserve(state.observers.size());
    for (const auto& entry : state.observers) {
        if (entry.second) {
            listeners.push_back(entry.second);
        }
    }

    state.mounted = kind == CookedLifecycleKind::Mount;
    state.generation = generation;
    if (state.mounted) {
        ++state.stats.mounts;
    } else {
        ++state.stats.unmounts;
    }

    const CookedLifecycleEvent event{kind, generation, mount_count};
    ++state.broadcast_depth;
    struct DepthGuard {
        u32& depth;
        ~DepthGuard() { --depth; }
    } guard{state.broadcast_depth};
    for (CookedLifecycleObserver& listener : listeners) {
        listener(event);
    }
}

} // namespace

const char* content_mode_name(ContentMode mode) {
    return mode == ContentMode::Cooked ? "cooked" : "source";
}

std::vector<ContentMountRequest> cooked_mounts(const std::vector<std::string>& paths) {
    std::vector<ContentMountRequest> mounts;
    mounts.reserve(paths.size());
    int priority = 0;
    for (const std::string& path : paths) {
        ContentMountRequest request;
        request.path = path;
        priority += 10;
        request.priority = priority;
        std::error_code code;
        request.pak = std::filesystem::is_regular_file(request.path, code);
        request.watch = !request.pak && std::filesystem::is_directory(request.path, code);
        if (!request.pak &&
            std::filesystem::is_regular_file(
                request.path / asset::kPatchStateDir / asset::kPatchStateFile, code)) {
            request.patch_store = request.path;
            request.watch = false;
        }
        mounts.push_back(std::move(request));
    }
    return mounts;
}

std::string describe_mount(const ContentMountRequest& mount) {
    std::string text;
    if (!mount.patch_store.empty()) {
        text = "patch store '";
        text += mount.patch_store.string();
    } else {
        text = mount.pak ? "pak '" : "directory '";
        text += mount.path.string();
    }
    text += "' (priority " + std::to_string(mount.priority);
    if (mount.watch) {
        text += ", watching";
    }
    text += ")";
    return text;
}

std::string ContentDiagnostics::summary() const {
    std::string text = "content mode: ";
    text += content_mode_name(mode);
    text += " (generation " + std::to_string(generation) + ", ";
    text += std::to_string(mount_count) + " mount(s)";
    if (watched_mount_count != 0) {
        text += ", " + std::to_string(watched_mount_count) + " watched";
    }
    text += "; manifest " + std::to_string(manifest_assets) + " asset(s), ";
    text += std::to_string(mesh_products) + " mesh product(s), ";
    text += std::to_string(texture_products) + " texture product(s); ";
    text += std::to_string(cooked_entities) + " cooked entities, ";
    text += std::to_string(cooked_materials) + " cooked material(s), ";
    text += std::to_string(source_entities) + " source fallback(s))";
    return text;
}

const CookedMeshProduct* CookedScenePlan::mesh_for(usize entity) const {
    for (const CookedEntityDraw& draw : draws) {
        if (draw.entity == entity && draw.mesh < meshes.size()) {
            return &meshes[draw.mesh];
        }
    }
    return nullptr;
}

const CookedMaterial* CookedScenePlan::material_for(std::string_view name) const {
    for (const CookedMaterial& material : materials) {
        if (material.name == name) {
            return &material;
        }
    }
    return nullptr;
}

bool CookedScenePlan::covers(usize entity) const {
    return std::any_of(draws.begin(), draws.end(),
                       [entity](const CookedEntityDraw& draw) { return draw.entity == entity; });
}

CookedContent::CookedContent() = default;
CookedContent::~CookedContent() = default;

bool CookedContent::open(const std::vector<ContentMountRequest>& mounts, std::string* error) {
    close();
    mounts_ = mounts;
    if (mounts_.empty()) {
        if (error != nullptr) {
            *error = "no cooked mounts configured";
        }
        return false;
    }

    asset::ContentManagerConfig config;
    std::vector<std::string> notes;
    for (const ContentMountRequest& mount : mounts_) {
        std::error_code code;
        const std::filesystem::path& mount_root =
            mount.patch_store.empty() ? mount.path : mount.patch_store;
        if (!std::filesystem::exists(mount_root, code)) {
            notes.push_back("cooked mount '" + mount_root.string() + "' does not exist; ignored");
            continue;
        }
        asset::ContentMount content_mount;
        content_mount.path = mount.path;
        content_mount.priority = mount.priority;
        content_mount.watch = mount.watch;
        content_mount.manifest = mount.manifest;
        content_mount.patch_store = mount.patch_store;
        config.mounts.push_back(std::move(content_mount));
    }

    if (config.mounts.empty()) {
        if (error != nullptr) {
            *error = join_notes(notes);
        }
        return false;
    }

    std::string open_error;
    if (!content_.open(config, &open_error)) {
        if (error != nullptr) {
            *error = open_error;
        }
        return false;
    }

    manifest_ = content_.manifest();
    open_ = true;
    // The mount set and generation are valid here; notify before any consumer
    // can observe a newer generation. No-op when the opt-in gate is off.
    broadcast_lifecycle(CookedLifecycleKind::Mount, generation(), mounts_.size());
    if (!notes.empty()) {
        WHALE_LOG_WARN("game.content", "{}", join_notes(notes));
    }
    return true;
}

void CookedContent::close() {
    // Broadcast while the generation and mount set still describe the container
    // that is going away, and BEFORE content_.close() releases the backend so a
    // listener can retire GPU uploads against the still-live device. A second
    // close has no live generation and emits nothing.
    if (open_) {
        broadcast_lifecycle(CookedLifecycleKind::Unmount, generation(), mounts_.size());
    }
    content_.close();
    mounts_.clear();
    manifest_ = asset::CookedManifest{};
    open_ = false;
}

bool CookedContent::watching() const {
    return content_.watching();
}

u64 CookedContent::generation() const {
    return content_.generation();
}

std::vector<asset::AssetEvent> CookedContent::poll() {
    std::vector<asset::AssetEvent> events = content_.poll();
    manifest_ = content_.manifest();
    return events;
}

void CookedContent::retire() {
    content_.retire();
}

std::vector<std::string> CookedContent::mount_descriptions() const {
    std::vector<std::string> descriptions;
    descriptions.reserve(mounts_.size());
    for (const ContentMountRequest& mount : mounts_) {
        descriptions.push_back(describe_mount(mount));
    }
    return descriptions;
}

CookedScenePlan CookedContent::build_plan(const SceneDefinition& scene) const {
    CookedScenePlan plan;
    ContentDiagnostics& diagnostics = plan.diagnostics;
    diagnostics.generation = generation();
    diagnostics.mount_count = static_cast<u32>(mounts_.size());
    diagnostics.manifest_assets = static_cast<u32>(manifest_.assets.size());

    for (const asset::ManifestAsset& entry : manifest_.assets) {
        diagnostics.mesh_products += static_cast<u32>(std::count_if(
            entry.products.begin(), entry.products.end(),
            [](const asset::ProductInfo& product) { return product.kind == asset::ProductKind::Mesh; }));
        diagnostics.texture_products += static_cast<u32>(std::count_if(
            entry.products.begin(), entry.products.end(),
            [](const asset::ProductInfo& product) { return product.kind == asset::ProductKind::Texture; }));
    }

    std::set<std::string> seen_reasons;
    for (const ContentMountRequest& mount : mounts_) {
        if (mount.watch) {
            ++diagnostics.watched_mount_count;
        }
        std::error_code code;
        const std::filesystem::path& mount_root =
            mount.patch_store.empty() ? mount.path : mount.patch_store;
        if (!std::filesystem::exists(mount_root, code)) {
            add_reason(diagnostics, "cooked mount '" + mount_root.string() + "' does not exist",
                       seen_reasons);
        }
    }

    if (!open_) {
        add_reason(diagnostics, "no cooked content manager is open", seen_reasons);
    }
    if (manifest_.assets.empty()) {
        add_reason(diagnostics, "cooked mounts contain no manifest assets", seen_reasons);
    }

    // Product path -> index in plan.meshes. A shared source mesh (the courtyard)
    // uploads once and is referenced by every entity that draws it.
    std::map<std::string, usize> mesh_indices;
    // Material name -> index in plan.materials.
    std::map<std::string, usize> material_indices;
    u32 source_entities = 0;

    if (open_ && !manifest_.assets.empty()) {
        for (usize entity_index = 0; entity_index < scene.entities.size(); ++entity_index) {
            const SceneEntity& entity = scene.entities[entity_index];
            if (entity.mesh.empty()) {
                continue;
            }

            const asset::ManifestAsset* mesh_asset = find_mesh_asset(manifest_, entity.mesh);
            if (mesh_asset == nullptr) {
                ++source_entities;
                add_reason(diagnostics,
                           "no cooked mesh product matches '" + entity.mesh +
                               "'; the entity keeps its source glTF draw",
                           seen_reasons);
                continue;
            }
            const asset::ProductInfo* mesh_product = find_product_kind(*mesh_asset, asset::ProductKind::Mesh);
            if (mesh_product == nullptr) {
                ++source_entities;
                add_reason(diagnostics, "manifest asset '" + mesh_asset->name + "' has no mesh product",
                           seen_reasons);
                continue;
            }

            usize mesh_index = plan.meshes.size();
            const auto cached = mesh_indices.find(mesh_product->path);
            if (cached != mesh_indices.end()) {
                mesh_index = cached->second;
            } else {
                std::string resolve_error;
                const asset::AssetBlobHandle blob = content_.resolve(mesh_asset->id, asset::ProductKind::Mesh,
                                                                     mesh_product->sub, &resolve_error);
                if (blob == nullptr) {
                    ++source_entities;
                    add_reason(diagnostics,
                               "cooked mesh '" + mesh_product->path + "' is missing: " + resolve_error,
                               seen_reasons);
                    continue;
                }
                CookedMeshProduct product;
                product.asset = mesh_asset->id;
                product.asset_name = mesh_asset->name;
                product.source = mesh_asset->source;
                product.product_path = mesh_product->path;
                product.blob = blob;
                std::string parse_error;
                if (!asset::parse_cooked_mesh(blob->bytes, product.mesh, &parse_error)) {
                    ++source_entities;
                    add_reason(diagnostics,
                               "cooked mesh '" + mesh_product->path + "' is invalid: " + parse_error,
                               seen_reasons);
                    continue;
                }
                plan.meshes.push_back(std::move(product));
                mesh_index = plan.meshes.size() - 1;
                mesh_indices.emplace(mesh_product->path, mesh_index);
            }

            const asset::CookedMesh& mesh = plan.meshes[mesh_index].mesh;
            CookedEntityDraw draw;
            draw.entity = entity_index;
            draw.mesh = mesh_index;
            draw.material = entity.material;
            draw.mesh_product = mesh_product->path;
            for (const u32 primitive : entity.primitives) {
                if (primitive < mesh.submeshes.size()) {
                    draw.primitives.push_back(primitive);
                }
            }
            if (draw.primitives.empty()) {
                ++source_entities;
                add_reason(diagnostics,
                           "cooked mesh '" + mesh_product->path + "' has no submesh for entity '" +
                               entity.name + "'; the source draw stays",
                           seen_reasons);
                continue;
            }

            if (!entity.material.empty() && !material_indices.contains(entity.material)) {
                const asset::ManifestAsset* texture_asset = find_texture_asset(manifest_, entity.material);
                if (texture_asset == nullptr) {
                    add_reason(diagnostics,
                               "material '" + entity.material +
                                   "' has no cooked texture product; the source texture stays",
                               seen_reasons);
                } else if (const asset::ProductInfo* texture_product =
                               find_product_kind(*texture_asset, asset::ProductKind::Texture);
                           texture_product != nullptr) {
                    std::string resolve_error;
                    const asset::AssetBlobHandle blob = content_.resolve(
                        texture_asset->id, asset::ProductKind::Texture, texture_product->sub, &resolve_error);
                    CookedMaterial material;
                    material.name = entity.material;
                    material.product_path = texture_product->path;
                    std::string parse_error;
                    if (blob == nullptr) {
                        add_reason(diagnostics,
                                   "cooked texture '" + texture_product->path +
                                       "' is missing: " + resolve_error,
                                   seen_reasons);
                    } else if (!asset::parse_cooked_texture(blob->bytes, material.texture, &parse_error)) {
                        add_reason(diagnostics,
                                   "cooked texture '" + texture_product->path +
                                       "' is invalid: " + parse_error,
                                   seen_reasons);
                    } else {
                        material.blob = blob;
                        material_indices.emplace(material.name, plan.materials.size());
                        plan.materials.push_back(std::move(material));
                    }
                }
            }

            plan.draws.push_back(std::move(draw));
        }
    }

    diagnostics.cooked_entities = static_cast<u32>(plan.draws.size());
    diagnostics.cooked_materials = static_cast<u32>(plan.materials.size());
    diagnostics.source_entities = source_entities;
    plan.active = !plan.draws.empty();
    diagnostics.mode = plan.active ? ContentMode::Cooked : ContentMode::Source;
    if (!plan.active) {
        add_reason(diagnostics, "no cooked mesh draw was produced; the source glTF environment is used",
                   seen_reasons);
    }
    plan.generation = diagnostics.generation;
    return plan;
}

void set_cooked_unmount_notify(bool enabled) noexcept {
    LifecycleState& state = lifecycle_state();
    state.enabled = enabled;
    if (!enabled) {
        // Toggling the gate off drops the last published mount view; re-enabling
        // starts from an unknown generation until the next open() broadcasts.
        state.mounted = false;
        state.generation = 0;
    }
}

bool cooked_unmount_notify_enabled() noexcept {
    return lifecycle_state().enabled;
}

bool cooked_unmount_notify_mounted() noexcept {
    return lifecycle_state().mounted;
}

u64 cooked_unmount_notify_generation() noexcept {
    return lifecycle_state().generation;
}

u64 add_cooked_lifecycle_observer(CookedLifecycleObserver observer) {
    LifecycleState& state = lifecycle_state();
    if (!observer) {
        return 0;
    }
    const u64 id = state.next_observer_id++;
    state.observers.emplace_back(id, std::move(observer));
    return id;
}

void remove_cooked_lifecycle_observer(u64 id) noexcept {
    LifecycleState& state = lifecycle_state();
    for (auto it = state.observers.begin(); it != state.observers.end(); ++it) {
        if (it->first == id) {
            state.observers.erase(it);
            return;
        }
    }
}

CookedLifecycleStats cooked_lifecycle_stats() noexcept {
    return lifecycle_state().stats;
}

void reset_cooked_lifecycle_stats() noexcept {
    lifecycle_state().stats = CookedLifecycleStats{};
}

void note_cooked_stale_plan() noexcept {
    ++lifecycle_state().stats.stale_plans_refused;
}

void note_cooked_unmount_retirement() noexcept {
    ++lifecycle_state().stats.unmount_retirements;
}

} // namespace whale::game
