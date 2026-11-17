#pragma once

#include "whale/core/Config.h"
#include "whale/mosaic/Mosaic.h"
#include "whale/mosaic/StreamingSource.h"
#include "whale/mosaic/WorldAsset.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>

namespace whale {
class Scene;
}

namespace whale::game {

struct MosaicTraversalConfig;

// Runtime Mosaic session shared by the windowed game and the headless
// traversal. It owns the world asset, the cell source, the partition, and the
// two default streaming sources; callers only supply the viewer position.
class MosaicSession {
public:
    MosaicSession();
    ~MosaicSession();

    MosaicSession(const MosaicSession&) = delete;
    MosaicSession& operator=(const MosaicSession&) = delete;
    MosaicSession(MosaicSession&&) = delete;
    MosaicSession& operator=(MosaicSession&&) = delete;

    // Loads <dir>/world.whaleworld when present; otherwise builds the
    // deterministic 16 km demo. `persist_demo` writes the demo actors to disk.
    [[nodiscard]] bool initialize(const MosaicTraversalConfig& config,
                                  std::string* error = nullptr);

    // Advances streaming around `position`. The velocity is derived from the
    // previous sample so prediction follows the player without game-specific
    // plumbing.
    void tick(Scene& scene, const Vec3& position, f32 dt);
    void flush(Scene& scene);

    [[nodiscard]] bool ready() const noexcept { return partition_ != nullptr; }
    [[nodiscard]] WorldAsset& asset() noexcept { return *asset_; }
    [[nodiscard]] const WorldAsset& asset() const noexcept { return *asset_; }
    [[nodiscard]] Mosaic& partition() noexcept { return *partition_; }
    [[nodiscard]] const Mosaic& partition() const noexcept { return *partition_; }
    [[nodiscard]] StreamingSourceManager& sources() noexcept { return sources_; }
    [[nodiscard]] bool using_files() const noexcept { return using_files_; }
    [[nodiscard]] bool generated() const noexcept { return generated_; }
    [[nodiscard]] const std::string& mode() const noexcept { return mode_; }
    // Cooked content root used by the draw builder; empty when the world has no
    // cooked mesh/material products.
    [[nodiscard]] const std::filesystem::path& content_directory() const noexcept {
        return content_directory_;
    }
    [[nodiscard]] const Vec3& source_position() const noexcept { return source_position_; }
    [[nodiscard]] Vec3 source_velocity() const noexcept { return source_velocity_; }

private:
    std::shared_ptr<WorldAsset> asset_;
    CellSourcePtr source_;
    std::unique_ptr<Mosaic> partition_;
    StreamingSourceManager sources_;
    std::filesystem::path content_directory_;
    bool using_files_ = false;
    bool generated_ = false;
    bool have_sample_ = false;
    Vec3 last_position_{};
    Vec3 source_position_{};
    Vec3 source_velocity_{};
    std::string mode_ = "memory";
};

// Headless traversal harness. Drives the same MosaicSession a game uses and
// reports per-update cost, loaded/unloaded cell counts, and resident memory.
struct MosaicTraversalConfig {
    std::filesystem::path world_directory;
    f32 cell_size_m = 256.0f;
    // Authored size of the generated demo. Tests use a small world.
    f32 world_size_m = 16384.0f;
    u32 demo_actors_per_cell = 1;
    // Distance-driven traversal when frames == 0. The 16 km default matches the
    // authored v1 world; frames > 0 (the `--headless --frames N` contract)
    // overrides the length so a smoke run stays short.
    f32 distance_m = 16000.0f;
    f32 step_m = 25.0f;
    f32 speed_m_per_s = 25.0f;
    f32 dt = 1.0f / 60.0f;
    i32 load_radius = 2;
    i32 unload_radius = 3;
    i32 hlod_radius = 4;
    // Streaming HLOD (coarse cell proxies and the fade handoff). When false the
    // residency LOD census is still reported, but the draw plan culls
    // non-resident cells instead of drawing a proxy.
    bool hlod_enabled = true;
    u32 worker_count = 2;
    u32 frames = 0;
    // Log the per-frame streaming census every N updates (0 = off).
    u32 census_interval = 0;
    bool debug = false;
    // Write the generated demo world to `world_directory` instead of keeping
    // the payloads in memory. Off by default because it creates one file per
    // actor.
    bool persist_demo = false;
    // Cooked content root for actor/HLOD mesh and material products. Empty
    // derives `<world_directory>/cooked` when a world directory is set.
    std::filesystem::path content_directory;
    // Generate a deterministic cooked demo product set (actor mesh, one shared
    // HLOD proxy mesh, two materials) and reference the actor mesh from every
    // demo actor. Used by the smoke capture; existing worlds keep their manifest
    // references.
    bool demo_cooked_content = false;
};

struct MosaicTraversalReport {
    bool ok = false;
    bool hitch_ok = false;
    bool used_files = false;
    bool generated = false;
    std::string mode;
    std::string message;
    std::filesystem::path world_directory;

    f64 distance_m = 0.0;
    f64 simulated_seconds = 0.0;
    u32 updates = 0;

    f32 max_hitch_ms = 0.0f;
    f32 average_update_ms = 0.0f;
    f32 p99_update_ms = 0.0f;
    f32 last_commit_ms = 0.0f;
    f32 max_commit_ms = 0.0f;

    u64 cells_loaded = 0;
    u64 cells_unloaded = 0;
    u64 cells_committed = 0;
    u64 load_failures = 0;
    u64 save_failures = 0;
    u64 layer_toggles = 0;
    std::size_t peak_loaded_cells = 0;
    std::size_t peak_entities = 0;
    std::size_t peak_resident_bytes = 0;
    std::size_t final_loaded_cells = 0;
    std::size_t final_entities = 0;
    std::size_t actors = 0;
    std::size_t data_layers = 0;
    std::size_t cells_per_axis = 0;
};

[[nodiscard]] MosaicTraversalReport run_mosaic_traversal(const MosaicTraversalConfig& config);

} // namespace whale::game
