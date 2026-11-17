#pragma once

#include "whale/sprout/DynamicDensity.h"
#include "whale/sprout/Graph.h"
#include "whale/sprout/PointCloud.h"

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace whale {
class Scene;
}

namespace whale::sprout {

struct SproutCellCoord {
    i32 x = 0;
    i32 z = 0;

    [[nodiscard]] constexpr bool operator==(const SproutCellCoord& other) const noexcept {
        return x == other.x && z == other.z;
    }
    [[nodiscard]] constexpr bool operator<(const SproutCellCoord& other) const noexcept {
        return x != other.x ? x < other.x : z < other.z;
    }
};

struct SproutStreamConfig {
    f32 cell_size = 128.0f;
    f32 origin_x = -512.0f;
    f32 origin_z = -512.0f;
    f32 world_min_y = -100.0f;
    f32 world_max_y = 500.0f;
    i32 load_radius = 4;
    i32 unload_radius = 5;
    u32 worker_count = 2;
    // Main-thread generation budget. Heavy graph evaluation runs on the
    // generator workers; update() only commits finished cells.
    f64 frame_budget_ms = 1.5;
    u32 max_commits_per_frame = 1;
    u32 max_instances_per_cell = 12000;
    bool write_scene = true;

    // Opt-in camera-cut creation prioritization (grass streaming parity).
    // were read
    // only All three fields
    // must be non-zero for the feature. With the zero defaults the streaming
    // path is byte-for-byte unchanged (no cut detection, no commit override).
    // Minimum camera translation (metres) that counts as a cut.
    f32 camera_cut_translation_threshold = 0.0f;
    // Seconds of accumulated update() dt to keep creation prioritized after a cut.
    f32 camera_cut_prioritize_seconds = 0.0f;
    // Multiplier applied to max_commits_per_frame while priority is active (e.g. 4).
    u32 camera_cut_commit_multiplier = 0;

    // Opt-in camera-motion density thinning (grass dynamic-density parity).


    // default all-zero tuning, so the streaming path writes every instance of
    // every committed cell exactly as it did before. See DynamicDensity.h.
    DynamicDensityTuning dynamic_density;
    // How many resident cells per update() may be re-written to follow a density
    // change. 0 refreshes every stale cell; the observable thinning therefore
    // appears on resident cells in the same frame rather than only on the next
    // cell that happens to be committed.
    u32 dynamic_density_refresh_budget = 0;
};

struct SproutStreamStats {
    usize resident_cells = 0;
    usize pending_cells = 0;
    usize instances_resident = 0;
    usize owned_entities = 0;
    u64 cells_generated_total = 0;
    u64 cells_unloaded_total = 0;
    u64 stale_results = 0;
    u64 budget_skips = 0;
    u32 workers = 1;
    f64 frame_budget_ms = 1.5;
    f64 last_pump_ms = 0.0;
    f64 max_pump_ms = 0.0;
    f64 last_frame_ms = 0.0;
    f64 max_frame_ms = 0.0;
    // True while an opt-in camera-cut priority window is open.
    bool priority_active = false;
    // Density scale the resident cells were last written at.
    f32 density_scale = 1.0f;
    // Smoothed camera speed (metres per second) behind the density scale.
    f32 camera_speed = 0.0f;
    // Instances not written because the density scale was below 1 (cumulative).
    u64 instances_suppressed = 0;
    // Resident cells re-written to follow a density change (cumulative).
    u64 density_refreshes = 0;
};

struct SproutCellResult {
    SproutCellCoord cell;
    InstanceSet instances;
    u64 generation = 0;
    f64 generation_ms = 0.0;
};

// Worker-backed cell generator. The graph is evaluated off the main thread;
// pump() commits finished cells under a wall-clock budget. Results are ordered
// by cell coordinate when observed through SproutStreaming, so worker scheduling
// does not affect the generated world.
class SproutAsyncGenerator {
public:
    SproutAsyncGenerator(Graph graph, ExecutionContext context, SproutStreamConfig config = {});
    ~SproutAsyncGenerator();

    SproutAsyncGenerator(const SproutAsyncGenerator&) = delete;
    SproutAsyncGenerator& operator=(const SproutAsyncGenerator&) = delete;

    void set_graph(Graph graph);
    void set_context(ExecutionContext context);
    [[nodiscard]] const SproutStreamConfig& config() const noexcept { return config_; }

    void request(const SproutCellCoord& cell);
    void cancel(const SproutCellCoord& cell);
    [[nodiscard]] bool pending(const SproutCellCoord& cell) const;
    [[nodiscard]] bool busy() const;

    // Pops up to `commit_limit` results while the budget lasts; a limit of 0
    // uses config.max_commits_per_frame (the unchanged default path). Always
    // commits at least one ready result so progress is guaranteed. The explicit
    // limit exists because the generator copies its config at construction, so
    // mutating config().max_commits_per_frame would not affect pump().
    void pump(std::vector<SproutCellResult>& out, u32 commit_limit = 0);
    void flush(std::vector<SproutCellResult>& out);

    [[nodiscard]] AABB cell_bounds(const SproutCellCoord& cell) const;
    [[nodiscard]] u64 generation() const;

    [[nodiscard]] usize pending_count() const;
    [[nodiscard]] f64 last_pump_ms() const;
    [[nodiscard]] f64 max_pump_ms() const;
    [[nodiscard]] u64 stale_results() const;
    [[nodiscard]] u64 budget_skips() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    SproutStreamConfig config_;
};

struct SproutCellSnapshot {
    SproutCellCoord cell;
    AABB bounds{};
    const InstanceSet* instances = nullptr;
    usize entity_count = 0;
};

// Streaming facade: tracks cells around a camera, requests missing cells from
// the async generator, unloads out-of-range cells, and mirrors instances into a
// Scene as entities with Transform + Renderable components.
class SproutStreaming {
public:
    SproutStreaming(Graph graph, ExecutionContext context, SproutStreamConfig config = {});
    ~SproutStreaming();

    SproutStreaming(const SproutStreaming&) = delete;
    SproutStreaming& operator=(const SproutStreaming&) = delete;

    void set_graph(Graph graph, Scene* scene = nullptr);
    void update(Scene* scene, const Vec3& camera, f32 dt = 0.0f);
    void flush(Scene* scene);
    void clear(Scene* scene);

    [[nodiscard]] std::vector<SproutCellSnapshot> snapshot() const;
    [[nodiscard]] const InstanceSet* cell_instances(const SproutCellCoord& cell) const;
    [[nodiscard]] usize instances_resident() const;
    [[nodiscard]] SproutStreamStats stats() const;
    [[nodiscard]] SproutStreamConfig& config() noexcept;
    [[nodiscard]] const SproutStreamConfig& config() const noexcept;
    [[nodiscard]] const ExecutionContext& context() const noexcept;

    // Lightweight deterministic launch of a whole graph without streaming. The
    // CLI and editor preview use this; the streaming path above is for runtime.
    [[nodiscard]] static ExecutionResult generate(const Graph& graph, ExecutionContext context);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace whale::sprout
