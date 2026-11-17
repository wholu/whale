#pragma once

#include "whale/core/Config.h"
#include "whale/core/UploadScheduler.h"
#include "whale/math/AABB.h"
#include "whale/math/Vec.h"
#include "whale/scene/Entity.h"
#include "whale/scene/SceneSerialization.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace whale {

class Scene;
class WorldAsset;
struct StreamingFocus;

// ---------------------------------------------------------------------------
// Grid
// ---------------------------------------------------------------------------

// Integer cell coordinate on the XZ plane. World Y is not partitioned: a cell
// spans the configured vertical slab and streaming is 2D, matching large-world
// streaming defaults (cells stream by their content bounds projected onto the
// grid).
struct CellCoord {
    i32 x = 0;
    i32 z = 0;

    [[nodiscard]] constexpr bool operator==(const CellCoord& other) const noexcept {
        return x == other.x && z == other.z;
    }
    [[nodiscard]] constexpr bool operator<(const CellCoord& other) const noexcept {
        return x != other.x ? x < other.x : z < other.z;
    }
};

struct CellCoordHash {
    [[nodiscard]] usize operator()(const CellCoord& coord) const noexcept;
};

struct CellGridConfig {
    // Metres. 256 m matches common large-world Mosaic grids and gives
    // a 4.096 km square from the default 16 x 16 cell count.
    f32 cell_size = 256.0f;
    i32 cells_x = 16;
    i32 cells_z = 16;
    // World position of the cell (0, 0) minimum corner.
    f32 origin_x = 0.0f;
    f32 origin_z = 0.0f;
    // Vertical slab used by cell_bounds and HLOD proxy handoff.
    f32 min_y = -1024.0f;
    f32 max_y = 1024.0f;
};

// Uniform 2D cell grid. Coordinates outside [0, cells) are valid inputs to
// cell_at (streaming sources may sit outside the authored world) but are
// rejected by contains and are never produced by cells_in_radius.
class CellGrid {
public:
    explicit CellGrid(CellGridConfig config = {});

    [[nodiscard]] const CellGridConfig& config() const noexcept { return config_; }
    [[nodiscard]] f32 cell_size() const noexcept { return config_.cell_size; }
    [[nodiscard]] i32 cells_x() const noexcept { return config_.cells_x; }
    [[nodiscard]] i32 cells_z() const noexcept { return config_.cells_z; }
    [[nodiscard]] usize cell_count() const noexcept {
        return static_cast<usize>(config_.cells_x) * static_cast<usize>(config_.cells_z);
    }

    [[nodiscard]] CellCoord cell_at(const Vec3& world) const noexcept;
    [[nodiscard]] bool contains(const CellCoord& cell) const noexcept;
    [[nodiscard]] Vec3 cell_origin(const CellCoord& cell) const noexcept;
    [[nodiscard]] Vec3 cell_center(const CellCoord& cell) const noexcept;
    [[nodiscard]] AABB cell_bounds(const CellCoord& cell) const noexcept;
    [[nodiscard]] i32 chebyshev_distance(const CellCoord& a, const CellCoord& b) const noexcept;

    // In-bounds cells within Chebyshev `radius` (radius 0 is the centre cell),
    // ordered by x then z so callers that do not re-sort stay deterministic.
    [[nodiscard]] std::vector<CellCoord> cells_in_radius(const CellCoord& center, i32 radius) const;

private:
    CellGridConfig config_{};
};

// ---------------------------------------------------------------------------
// Streaming source
// ---------------------------------------------------------------------------

enum class CellReadStatus : u8 { Ok = 0, Missing, Error };

struct CellReadResult {
    CellReadStatus status = CellReadStatus::Missing;
    std::vector<u8> bytes;
    std::string error;
};

// Payload storage for one cell. Implementations must be safe for concurrent
// read() calls from streaming worker threads; write() is called from the main
// thread and must not race an in-flight read.
class CellSource {
public:
    virtual ~CellSource() = default;

    [[nodiscard]] virtual CellReadResult read(const CellCoord& cell) = 0;
    virtual bool write(const CellCoord& cell, std::span<const u8> bytes, std::string* error = nullptr) = 0;

    [[nodiscard]] virtual std::string name() const { return "cell-source"; }
};

using CellSourcePtr = std::shared_ptr<CellSource>;

// Test and in-memory-authoring source. Missing means "cell has no data"; an
// empty payload is a valid, empty cell document.
class InMemoryCellSource final : public CellSource {
public:
    void set_cell(const CellCoord& cell, std::vector<u8> bytes);
    [[nodiscard]] bool has_cell(const CellCoord& cell) const;
    [[nodiscard]] std::vector<u8> cell_bytes(const CellCoord& cell) const;
    [[nodiscard]] usize cell_count() const;

    void fail_reads(bool fail) { fail_reads_.store(fail); }
    void fail_writes(bool fail) { fail_writes_.store(fail); }

    [[nodiscard]] CellReadResult read(const CellCoord& cell) override;
    bool write(const CellCoord& cell, std::span<const u8> bytes, std::string* error = nullptr) override;
    [[nodiscard]] std::string name() const override { return "memory"; }

private:
    mutable std::mutex mutex_;
    std::map<CellCoord, std::vector<u8>> cells_;
    std::atomic<bool> fail_reads_{false};
    std::atomic<bool> fail_writes_{false};
};

// Loose-directory source: <root>/cell_<x>_<z><extension>. Reads are whole-file;
// writes replace the file by writing a temporary sibling and renaming it so a
// failed write does not truncate the previous cell state.
class DirectoryCellSource final : public CellSource {
public:
    explicit DirectoryCellSource(std::filesystem::path root, std::string extension = ".whalescene");

    [[nodiscard]] std::filesystem::path cell_path(const CellCoord& cell) const;
    [[nodiscard]] const std::filesystem::path& root() const noexcept { return root_; }

    [[nodiscard]] CellReadResult read(const CellCoord& cell) override;
    bool write(const CellCoord& cell, std::span<const u8> bytes, std::string* error = nullptr) override;
    [[nodiscard]] std::string name() const override { return "directory"; }

private:
    std::filesystem::path root_;
    std::string extension_;
    mutable std::mutex mutex_;
};

// ---------------------------------------------------------------------------
// HLOD handoff
// ---------------------------------------------------------------------------

enum class CellStreamState : u8 { Unloaded = 0, Loading, Loaded, Failed };
enum class CellRepresentation : u8 { None = 0, Proxy, Full };

// Per-cell level of detail chosen deterministically from the cell centre's
// distance to the nearest streaming focus. It is a residency/representation
// request, not a renderer state: Full is the committed ECS cell, Coarse is the
// per-cell proxy, and Group is the coarse parent proxy for a 4 x 4 cell block.
// A non-resident cell never reports Full; inside the coarse distance it falls
// back to Coarse so a missing/deferred fine cell still draws.
enum class CellLod : u8 { None = 0, Group, Coarse, Full };

struct HlodHandoffConfig {
    bool enabled = true;
    // Seconds for proxy geometry to fade in when a cell unloads and out when the
    // full cell finishes loading. G3 owns proxy generation and collision.
    f32 fade_in_seconds = 0.35f;
    f32 fade_out_seconds = 0.25f;
};

// Per-cell proxy/full representation with a deterministic fade. This is the
// handoff state G2 exposes to the HLOD renderer; it never creates geometry.
class HlodHandoff {
public:
    explicit HlodHandoff(HlodHandoffConfig config = {});

    void set_full(const CellCoord& cell, bool full);
    void set_none(const CellCoord& cell);
    void update(f32 dt);
    void clear();

    [[nodiscard]] f32 proxy_alpha(const CellCoord& cell) const;
    [[nodiscard]] f32 full_alpha(const CellCoord& cell) const;
    [[nodiscard]] CellRepresentation representation(const CellCoord& cell) const;
    [[nodiscard]] usize proxy_count() const;
    [[nodiscard]] usize tracked_count() const noexcept { return entries_.size(); }
    [[nodiscard]] const HlodHandoffConfig& config() const noexcept { return config_; }

private:
    struct Entry {
        bool full = false;
        f32 proxy_alpha = 1.0f;
    };

    std::map<CellCoord, Entry> entries_;
    HlodHandoffConfig config_{};
};

// ---------------------------------------------------------------------------
// Streaming
// ---------------------------------------------------------------------------

struct StreamingConfig {
    // When false, request_load performs the source read inline on the calling
    // thread. Tests and tools use this; the runtime keeps it on.
    bool asynchronous = true;
    // Background readers. Clamped to [1, 8]; ignored when asynchronous is off.
    u32 worker_count = 1;

    // Chebyshev cell radii around the viewer.
    i32 load_radius = 2;
    i32 unload_radius = 3; // hysteresis: must be >= load_radius
    i32 hlod_radius = 4;   // proxy representation range

    // Distance LOD breakpoint, measured from the cell centre to the nearest
    // streaming focus. A resident cell is always Full (fine). A non-resident
    // (missing, in-flight or budget-deferred) cell inside this distance falls
    // back to the per-cell proxy; beyond it the 4 x 4 parent group proxy
    // represents it. Clamped to [0, 1e7]; 0 keeps every represented
    // non-resident cell on the per-cell proxy tier.
    f32 lod_coarse_distance_m = 1280.0f;
    // Missing/deferred fine cells still draw their coarse representation.
    bool lod_fallback_for_missing = true;

    // Per-update budgets. Loaded cells outside load_radius are evicted before
    // new requests are issued. `max_commits_per_update` bounds how many cells apply
    // per update; `max_commit_bytes_per_update` bounds the payload bytes admitted per
    // update. The entity-apply cost is not known before the load, so it is bounded by
    // the resident memory budget after commit, not by the byte gate.
    u32 max_loaded_cells = 64;
    u32 max_in_flight = 4;
    // v2: when true, a ready cell is committed as soon as its read finishes
    // instead of waiting for every earlier request. Stale results are still
    // rejected by generation in commit(), so this cannot apply an old payload.
    // Off by default: an existing session keeps its deterministic commit order.
    bool out_of_order_commit = false;
    u32 max_commits_per_update = 2;
    usize max_commit_bytes_per_update = 4u * 1024u * 1024u;
    // v2: caps how many entities streaming may create in one update. Each created
    // entity eventually uploads GPU resources, so this smooths upload spikes from
    // cells whose payload byte size is small but whose actor count is large.
    // 0 disables the gate; the byte and cell-count budgets still apply.
    usize max_commit_entities_per_update = 0;

    // v2 opt-in: hand each committed cell's upload hint to an UploadScheduler so
    // the asset layer can drain a bounded per-frame plan. Off by default: the
    // scheduler is a policy layer and does not perform GPU calls itself.
    bool upload_scheduling = false;
    usize upload_byte_budget = 4u * 1024u * 1024u;
    u32 upload_max_items = 4;
    // Optional renderer/asset bridge. Called once per planned upload; returning
    // true retires the request, false leaves it pending for the next update.
    using UploadSink = std::function<bool(const UploadPlanItem&)>;
    UploadSink upload_sink;

    // Estimated resident bytes = payload bytes + entity_count * entity_memory_estimate.
    usize memory_budget_bytes = 512u * 1024u * 1024u;
    usize entity_memory_estimate = 512;
    usize unknown_cell_estimate_bytes = 64u * 1024u;

    // Dirty cells are written back before their entities are destroyed.
    bool save_on_unload = true;
    // When false, every unload writes the cell even if it was not marked dirty.
    bool save_dirty_only = true;
    // A failed save keeps the cell resident instead of silently discarding it.
    bool abort_unload_on_save_failure = true;
    // Write budget for unloads triggered by update(). The write happens on the
    // main thread so the cell file is durable before its entities are
    // destroyed; these two limits cap that stall. A cell whose save is due but
    // would exceed the budget stays resident and is retried next update
    // (StreamingStats::save_deferrals). Explicit unload_cell()/save_cell()
    // calls ignore the budget because the caller owns the stall.
    u32 max_saves_per_update = 4;
    usize max_save_bytes_per_update = 1u * 1024u * 1024u;

    HlodHandoffConfig hlod{};
};

struct StreamingStats {
    usize loaded_cells = 0;
    usize loading_cells = 0;
    usize proxy_cells = 0;
    usize owned_entities = 0;
    usize pending_requests = 0;
    usize pending_commits = 0;
    usize loaded_bytes = 0;
    usize estimated_bytes = 0;
    usize active_entities = 0;
    usize hidden_by_layer = 0;
    usize always_loaded_cells = 0;
    usize data_layers = 0;
    // Budget-deferred cells (did not fit this update) and the LOD census.
    usize deferred_cells = 0;
    usize hlod_cells = 0;
    usize lod_full_cells = 0;
    usize lod_coarse_cells = 0;
    usize lod_group_cells = 0;
    usize resident_budget_bytes = 0;

    u64 cells_loaded = 0;
    u64 cells_unloaded = 0;
    u64 cells_evicted = 0;
    u64 cells_committed = 0;
    u64 load_failures = 0;
    u64 save_failures = 0;
    // Unloads postponed because the per-update write budget was exhausted.
    u64 save_deferrals = 0;
    u64 budget_skips = 0;
    // Commits postponed specifically by the per-update entity budget.
    u64 entity_budget_deferrals = 0;
    u64 budget_rejections = 0;
    u64 stale_results = 0;
    u64 layer_toggles = 0;

    // Entities visited by the most recent successful cell commit. The additive
    // loader reports created entities, so this equals the cell's entity count
    // and does not scale with unrelated live entities.
    usize last_commit_entities = 0;
    u64 total_commit_entities = 0;
    // Upload-budget hint for the committed cell and the whole session.
    usize last_commit_upload_bytes = 0;
    u64 total_upload_bytes = 0;
    // Opt-in upload scheduler census (zero when upload_scheduling is off).
    u32 uploads_pending = 0;
    u32 uploads_planned = 0;
    usize uploads_deferred_bytes = 0;

    // Wall-clock cost of the most recent update() and the worst one since
    // construction. The harness uses this for the no-hitch gate. The commit
    // pair isolates the main-thread apply cost from the streaming scan.
    f32 last_update_ms = 0.0f;
    f32 max_update_ms = 0.0f;
    f32 last_commit_ms = 0.0f;
    f32 max_commit_ms = 0.0f;
};

// One frame's streaming census. `evicted` counts cells unloaded during the
// last update (range eviction and budget eviction); `pending` counts cells
// whose read is in flight; `deferred` counts desired cells that did not fit
// the budget and will be retried. `hlod` counts cells represented only by a
// coarse proxy. `bytes_resident` is the estimate that is compared against
// `bytes_budget`; it never exceeds the budget after an update returns.
struct StreamingCensus {
    u64 frame = 0;
    usize loaded = 0;
    usize pending = 0;
    usize evicted = 0;
    usize deferred = 0;
    usize failed = 0;
    usize hlod = 0;
    usize lod_full = 0;
    usize lod_coarse = 0;
    usize lod_group = 0;
    usize bytes_resident = 0;
    usize bytes_budget = 0;
    usize bytes_pending_estimate = 0;
    f32 last_update_ms = 0.0f;
    f32 last_commit_ms = 0.0f;
};

// Streams a scene from a cell grid.
//
// Threading contract: the source is read on worker threads; everything else
// (scene mutation, cell state, ownership, HLOD) happens on the calling thread.
// update() is therefore the only place a loaded cell touches the Scene, and
// flush() is the blocking equivalent for tests and load screens.
//
// Cell payloads are ordinary .whalescene documents written with
// SceneSerialization's filtered writer and applied with its additive loader.
class Mosaic {
public:
    Mosaic(CellGrid grid, CellSourcePtr source, StreamingConfig config = {});
    // World-asset constructor: the asset supplies the actor table, data-layer
    // definitions, and the spatial index used to filter cells and layer
    // membership. The partition never owns the asset.
    Mosaic(CellGrid grid, CellSourcePtr source, StreamingConfig config, const WorldAsset* asset);
    ~Mosaic();

    Mosaic(const Mosaic&) = delete;
    Mosaic& operator=(const Mosaic&) = delete;
    Mosaic(Mosaic&&) = delete;
    Mosaic& operator=(Mosaic&&) = delete;

    [[nodiscard]] const CellGrid& grid() const noexcept { return grid_; }
    [[nodiscard]] const StreamingConfig& config() const noexcept { return config_; }
    [[nodiscard]] CellSource& source() const noexcept { return *source_; }
    [[nodiscard]] HlodHandoff& hlod() noexcept { return hlod_; }
    [[nodiscard]] const HlodHandoff& hlod() const noexcept { return hlod_; }
    // v2: bounded upload plan for committed cells. The caller drains plan()
    // on the main thread, performs the real GPU uploads, then calls
    // complete(key). Empty when upload_scheduling is off.
    [[nodiscard]] UploadScheduler& upload_scheduler() noexcept { return uploads_; }
    [[nodiscard]] const UploadScheduler& upload_scheduler() const noexcept { return uploads_; }

    [[nodiscard]] CellStreamState state(const CellCoord& cell) const;
    [[nodiscard]] bool is_loaded(const CellCoord& cell) const;
    [[nodiscard]] bool is_dirty(const CellCoord& cell) const;
    [[nodiscard]] const std::vector<Entity>& owned_entities(const CellCoord& cell) const;

    // Explicit ownership for entities authored outside the streaming source.
    // Reassigning marks both old and new cells dirty.
    void assign_entity(Entity entity, const CellCoord& cell);
    bool release_entity(Entity entity);
    [[nodiscard]] bool try_cell_for_entity(Entity entity, CellCoord& cell) const;

    // Marks a resident cell for write-back. Runtime edits call this; streamed
    // loads start clean, and a successful save clears it.
    void mark_dirty(const CellCoord& cell);
    void mark_all_dirty();

    // Explicit single-cell operations. request_load returns false for an
    // out-of-bounds cell or when max_in_flight is full.
    bool request_load(const CellCoord& cell, std::string* error = nullptr);
    void cancel_load(const CellCoord& cell);
    bool unload_cell(Scene& scene, const CellCoord& cell, bool save = true);
    void unload_all(Scene& scene);

    // Streaming tick around a viewer. Requests, unloads, commits, and HLOD
    // updates are all bounded by the config budgets.
    StreamingStats update(Scene& scene, const Vec3& viewer, f32 dt = 0.0f);

    // Multi-source streaming. The union of every active focus is requested,
    // priority follows the nearest predicted position, and a cell is unloaded
    // only when it leaves every focus's unload radius.
    StreamingStats update(Scene& scene, std::span<const StreamingFocus> focuses, f32 dt = 0.0f);

    // ---------------------------------------------------------------------
    // Data layers
    // ---------------------------------------------------------------------

    void attach_world_asset(const WorldAsset* asset);
    [[nodiscard]] const WorldAsset* world_asset() const noexcept { return asset_; }

    [[nodiscard]] std::vector<std::string> data_layer_names() const;
    [[nodiscard]] bool data_layer_active(std::string_view name) const;
    [[nodiscard]] bool data_layer_editor_visible(std::string_view name) const;
    bool set_data_layer_active(std::string_view name, bool active);
    bool set_data_layer_editor_visible(std::string_view name, bool visible);
    // Applies active/visible state to resident entities: actors on an inactive
    // layer get HiddenTag, all others lose it. Unknown layers stay visible.
    void refresh_layer_visibility();
    [[nodiscard]] bool entity_layer_active(Entity entity) const;
    [[nodiscard]] std::vector<std::string> entity_layers(Entity entity) const;
    // Allocation-free view of the same per-entity layer list. The reference is
    // owned by the partition and stays valid until the next streaming update.
    [[nodiscard]] const std::vector<std::string>& entity_layers_ref(Entity entity) const;
    [[nodiscard]] std::vector<Entity> entities_in_layer(std::string_view name) const;

    // Blocks until every in-flight read has completed and been committed.
    void flush(Scene& scene);
    // Non-blocking poll; commits deferred results under the per-update budgets.
    StreamingStats poll(Scene& scene);

    [[nodiscard]] StreamingStats stats() const;
    // Per-frame diagnostics. It walks the runtime map and every owned entity, so
    // it is a debugging dump (the game uses --mosaic-census-frame), not a hot path.
    [[nodiscard]] StreamingCensus census() const;
    // Detaches the borrowed Scene used by stats()/census() and layer toggles. Call
    // this before destroying the scene; entity-derived counts then report zero.
    void detach_scene() noexcept { scene_ = nullptr; }
    // Current LOD tier for a tracked cell. Deterministic: it is a pure function
    // of the last update's focus set, residency and the configured distances.
    [[nodiscard]] CellLod lod_level(const CellCoord& cell) const;
    // Cells that were desired but could not be admitted by the budget in the
    // last update. They remain queued for the next update, never dropped.
    [[nodiscard]] std::vector<CellCoord> deferred_cells() const;
    // Cells committed by the last update()/poll()/flush(), in commit order.
    // Ordered by request sequence, which is the deterministic nearest-first
    // order the queue was filled in.
    [[nodiscard]] const std::vector<CellCoord>& last_commit_batch() const noexcept {
        return last_commit_batch_;
    }
    [[nodiscard]] u64 frame() const noexcept { return frame_; }
    // Drops Failed cells so update() may retry them.
    void clear_failures();

    // Cell persistence helpers. save_cell writes owned entities whose handles
    // are still live; an untouched cell writes a valid empty document.
    bool save_cell(Scene& scene, const CellCoord& cell, std::string* error = nullptr);
    bool save_dirty_cells(Scene& scene, std::string* error = nullptr);

private:
    struct CellRuntime {
        CellStreamState state = CellStreamState::Unloaded;
        u64 generation = 0;
        u64 pending_sequence = 0;
        bool has_pending_sequence = false;
        usize payload_bytes = 0;
        usize entity_count = 0;
        usize size_hint_bytes = 0;
        // Frame of the last residency touch (load or desired-set membership).
        u64 last_touch_frame = 0;
        CellLod lod = CellLod::None;
        bool dirty = false;
        bool budget_blocked = false;
    };

    struct Request {
        CellCoord cell;
        u64 generation = 0;
        u64 sequence = 0;
    };

    struct Result {
        CellCoord cell;
        u64 generation = 0;
        u64 sequence = 0;
        // Monotonic completion stamp, assigned when the worker finishes. Used
        // only by out_of_order_commit so ready cells apply in completion order.
        u64 completion = 0;
        // Entity count prepared on the worker by parsing the scene JSON there;
        // lets the main thread budget uploads before applying the cell.
        u32 entity_count = 0;
        // Payload bytes + entity_count * the configured per-entity estimate.
        // An upper-bound hint for the GPU upload layer, computed off-thread.
        usize upload_bytes_estimate = 0;
        // Parsed on the worker; commit applies it without parsing JSON again.
        std::unique_ptr<PreparedScene> prepared;
        CellReadStatus status = CellReadStatus::Missing;
        std::vector<u8> bytes;
        std::string error;
    };

    void start_workers();
    void stop_workers();
    void worker_loop();
    bool enqueue(const CellCoord& cell, u64 sequence, std::string* error);
    void drain_results();
    bool commit(Scene& scene, Result&& result, usize& committed_bytes, bool respect_memory_budget);
    // Serializes and writes one cell. `bytes_written`, when supplied, reports
    // the JSON payload size so the unload path can charge the write budget.
    bool save_cell_impl(Scene& scene, const CellCoord& cell, std::string* error, usize* bytes_written);
    // Unloads one cell. `budgeted` is set by update(); it postpones a required
    // write that would exceed max_saves_per_update / max_save_bytes_per_update
    // by returning false without destroying the cell. Explicit unload_cell()
    // passes false and never defers.
    bool unload_cell_impl(Scene& scene, const CellCoord& cell, bool save, bool budgeted);
    void recompute_resident_bytes();
    // Commits ready results in request-sequence order up to the frame budgets.
    // Results that are ready out of order wait for the missing predecessor, so
    // a fast worker cannot reorder commits.
    void commit_ready(Scene& scene, bool blocking);
    void retire_sequence(u64 sequence);
    void advance_commit_sequence();
    void update_lod(std::span<const StreamingFocus> focuses);
    [[nodiscard]] f64 distance_squared(const CellCoord& cell, const Vec3& viewer) const;
    [[nodiscard]] CellRuntime& runtime(const CellCoord& cell);

    // Multi-source helpers.
    [[nodiscard]] bool cell_within_load_radius(const CellCoord& cell,
                                               std::span<const StreamingFocus> focuses) const;
    [[nodiscard]] bool cell_beyond_unload_radius(const CellCoord& cell,
                                                 std::span<const StreamingFocus> focuses) const;
    [[nodiscard]] f64 nearest_distance_squared(const CellCoord& cell,
                                               std::span<const StreamingFocus> focuses) const;
    [[nodiscard]] i32 nearest_hlod_distance(const CellCoord& cell,
                                            std::span<const StreamingFocus> focuses) const;
    [[nodiscard]] i32 max_hlod_radius(std::span<const StreamingFocus> focuses) const;
    [[nodiscard]] bool cell_is_streamable(const CellCoord& cell) const;
    [[nodiscard]] f32 cell_range_scale(const CellCoord& cell) const;
    [[nodiscard]] bool layer_known(std::string_view name) const;
    void initialize_layer_state();
    void rebuild_always_loaded_cells();
    void remember_entity_layers(Entity entity);
    void apply_layer_visibility_to(Entity entity);

    CellGrid grid_;
    CellSourcePtr source_;
    StreamingConfig config_;
    HlodHandoff hlod_;
    UploadScheduler uploads_;
    const WorldAsset* asset_ = nullptr;
    // Set by update()/commit(); layer toggles apply to the last scene the
    // partition streamed into.
    Scene* scene_ = nullptr;

    // Runtime data-layer state. Definitions come from the world asset; the
    // maps keep per-session toggles even when no asset is attached.
    std::map<std::string, bool> layer_active_;
    std::map<std::string, bool> layer_visible_;
    std::map<std::string, u8> layer_policy_;
    std::unordered_map<Entity, std::vector<std::string>> entity_layers_;
    std::vector<CellCoord> always_loaded_cells_;

    std::map<CellCoord, CellRuntime> cells_;
    std::map<CellCoord, std::vector<Entity>> owned_;
    std::unordered_map<Entity, CellCoord> owner_by_entity_;

    usize loaded_bytes_ = 0;
    usize estimated_bytes_ = 0;

    // Reset at the start of every update(); charged by unload_cell_impl().
    u32 update_saves_ = 0;
    usize update_save_bytes_ = 0;

    StreamingStats counters_; // cumulative counters; structural fields are recomputed
    u64 frame_ = 0;
    usize last_evicted_ = 0;
    std::vector<CellCoord> last_commit_batch_;

    // Worker plumbing. Request sequences are assigned on the main thread in
    // enqueue order. Workers place completed reads into `completed_` keyed by
    // sequence; drain_results moves them into a sequence-sorted `deferred_`
    // queue so commit order is independent of worker scheduling.
    mutable std::mutex queue_mutex_;
    std::condition_variable work_cv_;
    std::condition_variable done_cv_;
    std::deque<Request> requests_;
    std::map<u64, Result> completed_;
    std::vector<Result> deferred_;
    std::vector<std::thread> workers_;
    std::atomic<u32> in_flight_{0};
    std::atomic<u64> next_completion_{0};
    bool stopping_ = false;

    // Main-thread sequence bookkeeping. A canceled queued request retires its
    // sequence so it cannot block later commits. An in-flight canceled read
    // still completes, then its stale result is dropped and the sequence is
    // retired at drain time.
    u64 next_request_sequence_ = 0;
    u64 next_commit_sequence_ = 0;
    std::set<u64> retired_sequences_;
};

} // namespace whale
