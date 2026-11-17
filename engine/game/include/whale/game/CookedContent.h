#pragma once

#include "whale/asset/AssetBlob.h"
#include "whale/asset/AssetReloader.h"
#include "whale/asset/ContentManager.h"
#include "whale/asset/CookedMesh.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/Manifest.h"
#include "whale/core/Config.h"
#include "whale/game/SceneSource.h"

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace whale::game {

// broadcast GetOnPakFileUnmounting

// IoStore/pak container or shader-library load, so the paired mount/unmount
// lifecycle delegate below plus the renderer's stale-generation refusal is the
// analogue. No container subsystem is faked.

// Which source produced the environment draws. The simulation layer always
// loads the source scene document (layout, colliders, navmesh, lights, spawn)
// and the source character rig; only environment meshes and textures switch to
// cooked products.
enum class ContentMode : u8 {
    Source,
    Cooked,
};

[[nodiscard]] const char* content_mode_name(ContentMode mode);

struct ContentMountRequest {
    std::filesystem::path path;
    int priority = 0;
    bool watch = false;
    bool pak = false; // informational; ContentManager also derives it from the path
    std::string manifest = "manifest.whalebin";
    // Set when `path` is a PatchStore root; the active base+patch version is
    // mounted as one layered source instead of the directory contents.
    std::filesystem::path patch_store;
};

// Converts repeated `--cooked` arguments into mounts. Later arguments receive a
// higher priority, so `--cooked loose --cooked game.whalepak` lets the pak shadow
// the loose tree (and the reverse order lets loose files win).
[[nodiscard]] std::vector<ContentMountRequest> cooked_mounts(const std::vector<std::string>& paths);

struct ContentDiagnostics {
    ContentMode mode = ContentMode::Source;
    u64 generation = 0;
    u32 mount_count = 0;
    u32 watched_mount_count = 0;
    u32 manifest_assets = 0;
    u32 mesh_products = 0;
    u32 texture_products = 0;
    u32 cooked_entities = 0;
    u32 source_entities = 0;
    u32 cooked_materials = 0;
    // Human-readable reasons for every entity or material that stayed on the
    // source path. Bounded so a broken tree cannot flood the log.
    std::vector<std::string> fallback_reasons;

    [[nodiscard]] std::string summary() const;
};

// A parsed .kmesh product (CPU-side, no GPU object).
struct CookedMeshProduct {
    asset::AssetId asset;
    std::string asset_name;
    std::string source;
    std::string product_path;
    asset::AssetBlobHandle blob;
    asset::CookedMesh mesh;
};

// A parsed base-colour .ktex product selected by the scene material name.
struct CookedMaterial {
    std::string name;
    std::string product_path;
    asset::CookedTexture texture;
    asset::AssetBlobHandle blob;
};

// One scene entity backed by a cooked mesh. `primitives` keeps the authored
// submesh selection so a shared mesh (the courtyard) still renders its three
// architecture primitives with their distinct materials.
struct CookedEntityDraw {
    usize entity = 0;
    usize mesh = 0;
    std::vector<u32> primitives;
    std::string material;
    std::string mesh_product;
};

// Immutable snapshot of one cooked generation mapped onto a SceneDefinition.
// The parsed products keep their AssetBlobHandle alive, so a plan stays valid
// after the content manager publishes a newer generation.
struct CookedScenePlan {
    bool active = false;
    u64 generation = 0;
    ContentDiagnostics diagnostics;
    std::vector<CookedMeshProduct> meshes;
    std::vector<CookedMaterial> materials;
    std::vector<CookedEntityDraw> draws;

    [[nodiscard]] const CookedMeshProduct* mesh_for(usize entity) const;
    [[nodiscard]] const CookedMaterial* material_for(std::string_view name) const;
    [[nodiscard]] bool covers(usize entity) const;
};

// CPU-only facade over asset::ContentManager for the standalone game.
//
// It owns the mounts, caches the cooked manifest, and turns a SceneDefinition
// into a CookedScenePlan (mesh/texture products only). GPU upload and
// retirement stay in GameRenderer; this class never links the renderer.
class CookedContent {
public:
    CookedContent();
    ~CookedContent();

    CookedContent(const CookedContent&) = delete;
    CookedContent& operator=(const CookedContent&) = delete;
    CookedContent(CookedContent&&) = delete;
    CookedContent& operator=(CookedContent&&) = delete;

    // Missing mounts are ignored with a diagnostic; open() fails only when no
    // mount could be opened at all.
    [[nodiscard]] bool open(const std::vector<ContentMountRequest>& mounts, std::string* error = nullptr);
    void close();

    [[nodiscard]] bool is_open() const noexcept { return open_; }
    [[nodiscard]] bool watching() const;
    [[nodiscard]] u64 generation() const;
    [[nodiscard]] const asset::CookedManifest& manifest() const noexcept { return manifest_; }

    // Forwards to ContentManager::poll() and refreshes the cached manifest.
    std::vector<asset::AssetEvent> poll();
    void retire();

    // Maps the scene onto the current generation. A plan with no valid mesh
    // product reports mode Source and every fallback reason.
    [[nodiscard]] CookedScenePlan build_plan(const SceneDefinition& scene) const;

    [[nodiscard]] const std::vector<ContentMountRequest>& mounts() const noexcept { return mounts_; }
    [[nodiscard]] std::vector<std::string> mount_descriptions() const;

private:
    asset::ContentManager content_;
    std::vector<ContentMountRequest> mounts_;
    asset::CookedManifest manifest_;
    bool open_ = false;
};

// Stable, log-friendly line for a mount request.
[[nodiscard]] std::string describe_mount(const ContentMountRequest& mount);

// ---- Paired mount/unmount lifecycle delegate (opt-in) -----------------------
//
// The switch is process-wide and OFF by default. With it off open()/close()
// behave exactly as before and no observer is invoked. With it on, a successful
// open() broadcasts one Mount and a live close() broadcasts exactly one
// Unmount, both while the generation and mount set are still valid and BEFORE
// the content backend is released. Double close and empty/failed open emit
// nothing. Observers are snapshotted before invocation, so a listener that
// queues a plan during unmount cannot invalidate iteration; a nested broadcast
// is suppressed so the event is delivered once.

enum class CookedLifecycleKind : u8 {
    Mount,
    Unmount,
};

struct CookedLifecycleEvent {
    CookedLifecycleKind kind = CookedLifecycleKind::Mount;
    u64 generation = 0;
    usize mount_count = 0;
};

using CookedLifecycleObserver = std::function<void(const CookedLifecycleEvent&)>;

void set_cooked_unmount_notify(bool enabled) noexcept;
[[nodiscard]] bool cooked_unmount_notify_enabled() noexcept;
// Reflected state of the last broadcast, used by a renderer that subscribes
// after the content was already mounted.
[[nodiscard]] bool cooked_unmount_notify_mounted() noexcept;
[[nodiscard]] u64 cooked_unmount_notify_generation() noexcept;

// Registration returns a non-zero id; zero is never used. Removal during a
// broadcast is safe because listeners run from a snapshot.
[[nodiscard]] u64 add_cooked_lifecycle_observer(CookedLifecycleObserver observer);
void remove_cooked_lifecycle_observer(u64 id) noexcept;

struct CookedLifecycleStats {
    u32 mounts = 0;
    u32 unmounts = 0;
    u32 stale_plans_refused = 0;
    u32 unmount_retirements = 0;
    u32 reentrant_broadcasts_suppressed = 0;
};
[[nodiscard]] CookedLifecycleStats cooked_lifecycle_stats() noexcept;
void reset_cooked_lifecycle_stats() noexcept;

// Renderer-side notes, only called while the gate is on.
void note_cooked_stale_plan() noexcept;
void note_cooked_unmount_retirement() noexcept;

// Test seam observer: records the paired events without any renderer/device.
struct CookedLifecycleProbe {
    u32 mounts = 0;
    u32 unmounts = 0;
    u32 broadcasts = 0;
    u64 last_generation = 0;

    void observe(const CookedLifecycleEvent& event) noexcept {
        ++broadcasts;
        if (event.kind == CookedLifecycleKind::Mount) {
            ++mounts;
        } else {
            ++unmounts;
        }
        last_generation = event.generation;
    }
};

} // namespace whale::game
