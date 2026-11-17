#include "whale/sprout/Runtime.h"

#include "whale/math/Math.h"
#include "whale/math/Vec.h"
#include "whale/sprout/DynamicDensity.h"
#include "whale/sprout/Rng.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <limits>
#include <thread>

namespace whale::sprout {
namespace {

f64 elapsed_ms(const std::chrono::steady_clock::time_point& start) {
    return std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count() * 1000.0;
}

void destroy_entities(Scene& scene, std::vector<Entity>& entities) {
    for (Entity entity : entities) {
        scene.destroy(entity);
    }
    entities.clear();
}

// Writes the instances of one cell into the scene, honouring `density_scale`.
// The scale is applied per instance through a stable per-instance position (see
// DynamicDensity.h), so the same instance is kept or dropped for the same scale
// on every frame: a thinning cell does not flicker while the scale is unchanged.
// Returns the number of instances the scale suppressed.
usize write_cell_instances(Scene& scene, const InstanceSet& instances, f32 density_scale,
                           std::vector<Entity>& entities) {
    usize suppressed = 0;
    entities.clear();
    entities.reserve(instances.instances.size());
    for (const Instance& instance : instances.instances) {
        if (!instance_survives_density(instance, density_scale)) {
            ++suppressed;
            continue;
        }
        const Entity entity = scene.create_with_transform();
        if (!scene.transforms().set_local(entity, instance.position, instance.rotation,
                                          instance.scale)) {
            scene.destroy(entity);
            ++suppressed;
            continue;
        }
        RenderableComponent renderable;
        renderable.mesh = instance.mesh;
        renderable.material = instance.material;
        renderable.bounds = AABB::from_center_extents(
            instance.position,
            Vec3{std::fabs(instance.scale.x) * 0.5f, std::fabs(instance.scale.y) * 0.5f,
                 std::fabs(instance.scale.z) * 0.5f});
        scene.registry().emplace<RenderableComponent>(entity, renderable);
        NameComponent name;
        name.name = "sprout.instance";
        scene.registry().emplace<NameComponent>(entity, std::move(name));
        entities.push_back(entity);
    }
    return suppressed;
}

InstanceSet to_instances(NodeValue&& value) {
    if (InstanceSet* instances = value_instances(value)) {
        return std::move(*instances);
    }
    InstanceSet result;
    if (const PointCloud* points = value_points(value)) {
        result.instances.reserve(points->size());
        for (const Point& point : points->points) {
 // The same shared point-to-instance boundary the graph's spawner
 // nodes use, so a streamed cell and a one-shot generate() agree on
 // which points become instances.
            (void)project_instance(point, 0u, 0u, result);
        }
    }
    return result;
}

} // namespace

struct SproutAsyncGenerator::Impl {
    Graph graph;
    ExecutionContext context;
    SproutStreamConfig config;
    u64 generation = 0;

    mutable std::mutex mutex;
    std::condition_variable work_cv;
    std::condition_variable done_cv;
    std::deque<SproutCellResult> jobs;
    std::set<SproutCellCoord> requested;
    std::vector<SproutCellResult> done;
    std::vector<std::thread> workers;
    bool stopping = false;
    u32 in_flight = 0;
    u64 stale = 0;
    u64 budget_skips = 0;
    f64 last_pump_ms = 0.0;
    f64 max_pump_ms = 0.0;

    Impl(Graph graph_in, ExecutionContext context_in, SproutStreamConfig config_in)
        : graph(std::move(graph_in)), context(std::move(context_in)), config(config_in) {
        const u32 count = clamp(config.worker_count, 1u, 8u);
        workers.reserve(count);
        for (u32 index = 0; index < count; ++index) {
            workers.emplace_back([this] { worker_loop(); });
        }
    }

    ~Impl() {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        work_cv.notify_all();
        for (std::thread& worker : workers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

    [[nodiscard]] AABB bounds_for(const SproutCellCoord& cell) const {
        const f32 size = config.cell_size;
        const f32 min_x = config.origin_x + static_cast<f32>(cell.x) * size;
        const f32 min_z = config.origin_z + static_cast<f32>(cell.z) * size;
        return AABB::from_min_max(Vec3{min_x, config.world_min_y, min_z},
                                  Vec3{min_x + size, config.world_max_y, min_z + size});
    }

    void worker_loop() {
        while (true) {
            SproutCellResult job;
            Graph local_graph;
            ExecutionContext cell_context;
            {
                std::unique_lock lock(mutex);
                work_cv.wait(lock, [this] { return stopping || !jobs.empty(); });
                if (stopping) {
                    return;
                }
                job = std::move(jobs.front());
                jobs.pop_front();
                ++in_flight;
                local_graph = graph;
                cell_context = context;
            }

            cell_context.cell_bounds = bounds_for(job.cell);
            cell_context.seed = cell_seed(cell_context.seed, job.cell.x, job.cell.z);
            cell_context.max_instances = config.max_instances_per_cell;

            GraphExecutor executor(cell_context);
            ExecutionResult result = executor.execute(local_graph);
            job.instances = result.ok ? to_instances(std::move(result.value)) : InstanceSet{};
            job.generation_ms = result.stats.milliseconds;

            {
                std::lock_guard lock(mutex);
                --in_flight;
                if (job.generation != generation) {
                    ++stale;
                    requested.erase(job.cell);
                } else {
                    done.push_back(std::move(job));
                }
            }
            done_cv.notify_all();
        }
    }
};

SproutAsyncGenerator::SproutAsyncGenerator(Graph graph, ExecutionContext context, SproutStreamConfig config)
    : impl_(std::make_unique<Impl>(std::move(graph), std::move(context), config)), config_(config) {}

SproutAsyncGenerator::~SproutAsyncGenerator() = default;

void SproutAsyncGenerator::set_graph(Graph graph) {
    {
        std::lock_guard lock(impl_->mutex);
        ++impl_->generation;
        impl_->graph = std::move(graph);
        impl_->jobs.clear();
        impl_->done.clear();
        impl_->requested.clear();
    }
    impl_->work_cv.notify_all();
    impl_->done_cv.notify_all();
}

void SproutAsyncGenerator::set_context(ExecutionContext context) {
    std::lock_guard lock(impl_->mutex);
    impl_->context = std::move(context);
}

void SproutAsyncGenerator::request(const SproutCellCoord& cell) {
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->stopping || impl_->requested.count(cell) != 0) {
            return;
        }
        impl_->requested.insert(cell);
        SproutCellResult job;
        job.cell = cell;
        job.generation = impl_->generation;
        impl_->jobs.push_back(std::move(job));
    }
    impl_->work_cv.notify_one();
}

void SproutAsyncGenerator::cancel(const SproutCellCoord& cell) {
    std::lock_guard lock(impl_->mutex);
    impl_->requested.erase(cell);
    impl_->jobs.erase(std::remove_if(impl_->jobs.begin(), impl_->jobs.end(),
                                     [&](const SproutCellResult& job) { return job.cell == cell; }),
                      impl_->jobs.end());
    impl_->done.erase(std::remove_if(impl_->done.begin(), impl_->done.end(),
                                     [&](const SproutCellResult& result) { return result.cell == cell; }),
                      impl_->done.end());
}

bool SproutAsyncGenerator::pending(const SproutCellCoord& cell) const {
    std::lock_guard lock(impl_->mutex);
    return impl_->requested.count(cell) != 0;
}

bool SproutAsyncGenerator::busy() const {
    std::lock_guard lock(impl_->mutex);
    return !impl_->jobs.empty() || impl_->in_flight != 0 || !impl_->done.empty();
}

void SproutAsyncGenerator::pump(std::vector<SproutCellResult>& out, u32 commit_limit) {
 // 0 selects the copied config value, preserving every existing caller.
    const u32 limit = commit_limit != 0 ? commit_limit : config_.max_commits_per_frame;
    const auto start = std::chrono::steady_clock::now();
    const f64 budget = config_.frame_budget_ms;
    u32 commits = 0;
    while (commits < limit) {
        SproutCellResult result;
        bool more = false;
        {
            std::lock_guard lock(impl_->mutex);
            if (impl_->done.empty()) {
                break;
            }
            if (commits > 0 && elapsed_ms(start) >= budget) {
                ++impl_->budget_skips;
                break;
            }
            result = std::move(impl_->done.front());
            impl_->done.erase(impl_->done.begin());
            impl_->requested.erase(result.cell);
            more = !impl_->done.empty();
        }
        out.push_back(std::move(result));
        ++commits;
        if (!more) {
            break;
        }
    }
    const f64 elapsed = elapsed_ms(start);
    std::lock_guard lock(impl_->mutex);
    impl_->last_pump_ms = elapsed;
    impl_->max_pump_ms = std::max(impl_->max_pump_ms, elapsed);
}

void SproutAsyncGenerator::flush(std::vector<SproutCellResult>& out) {
    {
 // `requested` holds queued, in-flight and finished cells until a consumer
 // takes the result, so waiting on it would deadlock against the worker.
        std::unique_lock lock(impl_->mutex);
        impl_->done_cv.wait(lock, [this] {
            return impl_->jobs.empty() && impl_->in_flight == 0;
        });
        for (SproutCellResult& result : impl_->done) {
            impl_->requested.erase(result.cell);
            out.push_back(std::move(result));
        }
        impl_->done.clear();
    }
    impl_->done_cv.notify_all();
}

AABB SproutAsyncGenerator::cell_bounds(const SproutCellCoord& cell) const {
    return impl_->bounds_for(cell);
}

u64 SproutAsyncGenerator::generation() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->generation;
}

usize SproutAsyncGenerator::pending_count() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->requested.size();
}

f64 SproutAsyncGenerator::last_pump_ms() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->last_pump_ms;
}

f64 SproutAsyncGenerator::max_pump_ms() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->max_pump_ms;
}

u64 SproutAsyncGenerator::stale_results() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->stale;
}

u64 SproutAsyncGenerator::budget_skips() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->budget_skips;
}

struct SproutStreaming::Impl {
    struct Cell {
        InstanceSet instances;
        std::vector<Entity> entities;
        AABB bounds{};
 // Density scale the entities were last written at. A cell whose written
 // scale differs from the running scale is re-written by the refresh pass.
        f32 written_scale = 1.0f;
    };

    Graph graph;
    ExecutionContext context;
    SproutStreamConfig config;
    std::unique_ptr<SproutAsyncGenerator> generator;
    std::map<SproutCellCoord, Cell> resident;
    SproutStreamStats stats;

 // Camera-motion density state. Main-thread only (update/recompute_stats),
 // so no locking is needed: it is advanced from the same (camera, dt) pair
 // the camera-cut detector reads, and cleared whenever the cut detector is.
    DynamicDensityScale density;

 // Camera-cut prioritization state. Main-thread only (update/recompute_stats),
 // so no locking is needed. The clock is accumulated dt, never wall time.
    static constexpr usize kCameraHistoryCapacity = 4;
    std::deque<Vec3> camera_history;
    f64 camera_clock = 0.0;
    f64 priority_deadline = 0.0;
    bool priority_active = false;

    [[nodiscard]] static bool camera_cut_enabled(const SproutStreamConfig& config) {
        return config.camera_cut_translation_threshold > 0.0f &&
               std::isfinite(config.camera_cut_translation_threshold) &&
               config.camera_cut_prioritize_seconds > 0.0f &&
               std::isfinite(config.camera_cut_prioritize_seconds) &&
               config.camera_cut_commit_multiplier != 0;
    }

    void reset_camera_cut() {
        camera_history.clear();
        camera_clock = 0.0;
        priority_deadline = 0.0;
        priority_active = false;
    }

    void reset_density() {
        density.reset();
    }

 // One frame of the density decision. The cut detector runs first so a cut is
 // known before the density is advanced: a cut is the frame the density must
 // refuse to thin through (see DynamicDensity.h).
    void track_camera_motion(const Vec3& camera, f32 dt, bool camera_cut) {
 // Re-read the tuning every frame so a caller that mutates config()
 // mid-stream takes effect, exactly as the cut detector reads config live.
        density.set_tuning(config.dynamic_density);
        const f32 scale = density.update(camera, dt, camera_cut);
        stats.density_scale = scale;
        stats.camera_speed = density.smoothed_speed();
    }

 // Re-writes resident cells whose entities were written at a different scale.
 // A budget of 0 refreshes every stale cell; a positive budget caps the work
 // per frame at that many cells, taken in resident (coordinate) order so the
 // choice is deterministic.
    void refresh_density(Scene* scene) {
        if (scene == nullptr || !config.write_scene || !density.enabled()) {
            return;
        }
        const f32 scale = density.scale();
        u32 refreshed = 0;
        const u32 budget = config.dynamic_density_refresh_budget;
        for (auto& [coord, cell] : resident) {
            (void)coord;
            if (cell.written_scale == scale) {
                continue;
            }
            if (budget != 0u && refreshed >= budget) {
                break;
            }
            destroy_entities(*scene, cell.entities);
            const usize suppressed =
                write_cell_instances(*scene, cell.instances, scale, cell.entities);
            cell.written_scale = scale;
            stats.instances_suppressed += suppressed;
            ++stats.density_refreshes;
            ++refreshed;
        }
    }

 // Returns true when this frame is a cut. The return value is what the density
 // model consumes (see track_camera_motion); `priority_active` is the window
 // that follows a cut and outlives it.
    bool track_camera_cut(const Vec3& camera, f32 dt) {
        if (!camera_cut_enabled(config)) {
 // Disabled: clear all state so residency and determinism are the
 // same as a stream that never had the opt-in set.
            reset_camera_cut();
            return false;
        }
        if (std::isfinite(dt) && dt > 0.0f) {
            camera_clock += static_cast<f64>(dt);
        }
 // A cut is a camera at least the threshold from *every* recorded camera,
 // mirroring the reference's comparison against all cameras of the previous update.
 // No history yet (first camera) means no cut.
        bool jumped = false;
        if (!camera_history.empty()) {
            jumped = true;
            for (const Vec3& previous : camera_history) {
                if (whale::distance(camera, previous) < config.camera_cut_translation_threshold) {
                    jumped = false;
                    break;
                }
            }
        }
        if (camera_history.size() == kCameraHistoryCapacity) {
            camera_history.pop_front();
        }
        camera_history.push_back(camera);
        if (jumped) {
            priority_deadline =
                camera_clock + static_cast<f64>(config.camera_cut_prioritize_seconds);
        }
        priority_active = camera_clock < priority_deadline;
        return jumped;
    }

 // Elevated commit limit while the priority window is draining a backlog.
 // The normal cap is the trigger: once pending falls to it we fall back to
 // the configured limit, so the drain is bounded and cannot loop forever.
    [[nodiscard]] u32 priority_commit_limit() const {
        const u32 normal = config.max_commits_per_frame;
        if (!priority_active || generator->pending_count() <= normal) {
            return 0; // sentinel: generator uses its copied config value
        }
        const u64 scaled = static_cast<u64>(normal) *
                           static_cast<u64>(config.camera_cut_commit_multiplier);
        constexpr u64 kMaxElevatedCommits = 256;
        return static_cast<u32>(std::min<u64>(scaled, kMaxElevatedCommits));
    }

    Impl(Graph graph_in, ExecutionContext context_in, SproutStreamConfig config_in)
        : graph(std::move(graph_in)),
          context(std::move(context_in)),
          config(config_in),
          generator(std::make_unique<SproutAsyncGenerator>(graph, context, config)) {
        density.set_tuning(config.dynamic_density);
    }

    [[nodiscard]] i32 distance(const SproutCellCoord& a, const SproutCellCoord& b) const {
        return std::max(std::abs(a.x - b.x), std::abs(a.z - b.z));
    }

    void apply(Scene* scene, SproutCellResult&& result) {
        if (result.generation != generator->generation()) {
            ++stats.stale_results;
            return;
        }
        auto existing = resident.find(result.cell);
        if (existing != resident.end()) {
            if (scene != nullptr) {
                destroy_entities(*scene, existing->second.entities);
            }
            resident.erase(existing);
        }
        Cell cell;
        cell.instances = std::move(result.instances);
        cell.bounds = generator->cell_bounds(result.cell);
 // A cell is written at the scale running when it commits, so a cell that
 // becomes resident while the camera is moving fast starts life thinned.
        const f32 scale = density.enabled() ? density.scale() : 1.0f;
        cell.written_scale = scale;
        if (scene != nullptr && config.write_scene) {
            const usize suppressed =
                write_cell_instances(*scene, cell.instances, scale, cell.entities);
            stats.instances_suppressed += suppressed;
        }
        ++stats.cells_generated_total;
        resident.emplace(result.cell, std::move(cell));
    }

    void unload(Scene* scene, const SproutCellCoord& cell_coord) {
        auto it = resident.find(cell_coord);
        if (it == resident.end()) {
            return;
        }
        if (scene != nullptr) {
            destroy_entities(*scene, it->second.entities);
        }
        resident.erase(it);
        ++stats.cells_unloaded_total;
    }

    void recompute_stats() {
        stats.resident_cells = resident.size();
        stats.pending_cells = generator->pending_count();
        stats.instances_resident = 0;
        stats.owned_entities = 0;
        for (const auto& [coord, cell] : resident) {
            (void)coord;
            stats.instances_resident += cell.instances.size();
            stats.owned_entities += cell.entities.size();
        }
        stats.workers = config.worker_count;
        stats.frame_budget_ms = config.frame_budget_ms;
        stats.last_pump_ms = generator->last_pump_ms();
        stats.max_pump_ms = generator->max_pump_ms();
        stats.stale_results = generator->stale_results();
        stats.budget_skips = generator->budget_skips();
        stats.priority_active = priority_active;
        stats.density_scale = density.scale();
        stats.camera_speed = density.smoothed_speed();
    }
};

SproutStreaming::SproutStreaming(Graph graph, ExecutionContext context, SproutStreamConfig config)
    : impl_(std::make_unique<Impl>(std::move(graph), std::move(context), config)) {}

SproutStreaming::~SproutStreaming() = default;

void SproutStreaming::set_graph(Graph graph, Scene* scene) {
    if (scene != nullptr) {
        for (auto& [coord, cell] : impl_->resident) {
            (void)coord;
            destroy_entities(*scene, cell.entities);
        }
    }
    impl_->resident.clear();
    impl_->reset_camera_cut();
    impl_->reset_density();
    impl_->graph = std::move(graph);
    impl_->generator =
        std::make_unique<SproutAsyncGenerator>(impl_->graph, impl_->context, impl_->config);
}

void SproutStreaming::update(Scene* scene, const Vec3& camera, f32 dt) {
    const auto start = std::chrono::steady_clock::now();
    const f32 size = impl_->config.cell_size;
    if (!(size > 0.0f) || !std::isfinite(size)) {
 // The cell coordinate is the camera divided by the cell size. A zero or
 // non-finite size would produce an out-of-range float-to-int cast.
        impl_->reset_camera_cut();
        impl_->reset_density();
        impl_->stats.last_frame_ms = elapsed_ms(start);
        impl_->stats.max_frame_ms = std::max(impl_->stats.max_frame_ms, impl_->stats.last_frame_ms);
        impl_->recompute_stats();
        return;
    }
 // Opt-in camera-cut detection, and the density thinning fed by it. With all
 // cut/density fields at their defaults both only clear already-default state
 // and leave the stream behaving exactly as before. The cut is decided before
 // the density is advanced because a cut is exactly the frame the density must
 // refuse to thin through, and before the refresh below so the cut's full
 // density reaches resident cells in the same frame.
    const bool camera_cut = impl_->track_camera_cut(camera, dt);
    impl_->track_camera_motion(camera, dt, camera_cut);

    const SproutCellCoord center{
        static_cast<i32>(std::floor((camera.x - impl_->config.origin_x) / size)),
        static_cast<i32>(std::floor((camera.z - impl_->config.origin_z) / size))};

 // Unload first so request/commit work stays below the configured budgets.
    std::vector<SproutCellCoord> unload;
    for (const auto& [coord, cell] : impl_->resident) {
        (void)cell;
        if (impl_->distance(coord, center) > impl_->config.unload_radius) {
            unload.push_back(coord);
        }
    }
    for (const SproutCellCoord& coord : unload) {
        impl_->unload(scene, coord);
    }

    for (i32 dz = -impl_->config.load_radius; dz <= impl_->config.load_radius; ++dz) {
        for (i32 dx = -impl_->config.load_radius; dx <= impl_->config.load_radius; ++dx) {
            const SproutCellCoord coord{center.x + dx, center.z + dz};
            if (impl_->resident.count(coord) != 0 || impl_->generator->pending(coord)) {
                continue;
            }
            impl_->generator->request(coord);
        }
    }

    std::vector<SproutCellResult> ready;
 // 0 preserves the generator's copied config limit when the opt-in is off.
 // The explicit per-call limit avoids mutating config.max_commits_per_frame,
 // which the generator copies at construction and would silently ignore.
    impl_->generator->pump(ready, impl_->priority_commit_limit());
    for (SproutCellResult& result : ready) {
        impl_->apply(scene, std::move(result));
    }

 // Resident cells follow the density scale. Without this a thinned cell would
 // stay thin until it happened to be re-committed, and a cell that committed
 // while the camera was moving fast would stay thinned after it stopped.
    impl_->refresh_density(scene);

    impl_->stats.last_frame_ms = elapsed_ms(start);
    impl_->stats.max_frame_ms = std::max(impl_->stats.max_frame_ms, impl_->stats.last_frame_ms);
    impl_->recompute_stats();
}

void SproutStreaming::flush(Scene* scene) {
    std::vector<SproutCellResult> ready;
    impl_->generator->flush(ready);
    for (SproutCellResult& result : ready) {
        impl_->apply(scene, std::move(result));
    }
    impl_->recompute_stats();
}

void SproutStreaming::clear(Scene* scene) {
    if (scene != nullptr) {
        for (auto& [coord, cell] : impl_->resident) {
            (void)coord;
            destroy_entities(*scene, cell.entities);
        }
    }
    impl_->resident.clear();
    impl_->reset_camera_cut();
    impl_->reset_density();
    impl_->generator =
        std::make_unique<SproutAsyncGenerator>(impl_->graph, impl_->context, impl_->config);
    impl_->stats = {};
}

std::vector<SproutCellSnapshot> SproutStreaming::snapshot() const {
    std::vector<SproutCellSnapshot> result;
    result.reserve(impl_->resident.size());
    for (const auto& [coord, cell] : impl_->resident) {
        SproutCellSnapshot snapshot;
        snapshot.cell = coord;
        snapshot.bounds = cell.bounds;
        snapshot.instances = &cell.instances;
        snapshot.entity_count = cell.entities.size();
        result.push_back(snapshot);
    }
    return result;
}

const InstanceSet* SproutStreaming::cell_instances(const SproutCellCoord& cell) const {
    auto it = impl_->resident.find(cell);
    return it == impl_->resident.end() ? nullptr : &it->second.instances;
}

usize SproutStreaming::instances_resident() const {
    usize count = 0;
    for (const auto& [coord, cell] : impl_->resident) {
        (void)coord;
        count += cell.instances.size();
    }
    return count;
}

SproutStreamStats SproutStreaming::stats() const {
    return impl_->stats;
}

SproutStreamConfig& SproutStreaming::config() noexcept {
    return impl_->config;
}

const SproutStreamConfig& SproutStreaming::config() const noexcept {
    return impl_->config;
}

const ExecutionContext& SproutStreaming::context() const noexcept {
    return impl_->context;
}

ExecutionResult SproutStreaming::generate(const Graph& graph, ExecutionContext context) {
    GraphExecutor executor(std::move(context));
    return executor.execute(graph);
}

} // namespace whale::sprout
