#include "whale/mosaic/Mosaic.h"

#include "whale/core/Log.h"
#include "whale/core/Time.h"
#include "whale/mosaic/StreamingSource.h"
#include "whale/mosaic/WorldAsset.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>
#include <utility>

namespace whale {

namespace {

constexpr usize kMaxCellsPerAxis = 4096;
constexpr i32 kMaxCellsPerAxisI32 = static_cast<i32>(kMaxCellsPerAxis);

[[nodiscard]] i32 clamp_cell_axis(i32 value) {
    if (value < 1) {
        return 1;
    }
    return value > kMaxCellsPerAxisI32 ? kMaxCellsPerAxisI32 : value;
}

[[nodiscard]] f32 non_negative(f32 value) {
    return value < 0.0f ? 0.0f : value;
}

} // namespace

// ---------------------------------------------------------------------------
// Grid
// ---------------------------------------------------------------------------

usize CellCoordHash::operator()(const CellCoord& coord) const noexcept {
    u64 hash = (static_cast<u64>(static_cast<u32>(coord.x)) << 32u) | static_cast<u32>(coord.z);
    hash ^= hash >> 33u;
    hash *= 0xff51afd7ed558ccdULL;
    hash ^= hash >> 33u;
    return static_cast<usize>(hash);
}

CellGrid::CellGrid(CellGridConfig config) : config_(config) {
    config_.cell_size = config_.cell_size > 0.0f ? config_.cell_size : 1.0f;
    config_.cells_x = clamp_cell_axis(config_.cells_x);
    config_.cells_z = clamp_cell_axis(config_.cells_z);
    if (config_.max_y < config_.min_y) {
        std::swap(config_.min_y, config_.max_y);
    }
}

CellCoord CellGrid::cell_at(const Vec3& world) const noexcept {
    const auto axis = [this](f32 value, f32 origin) {
        if (!std::isfinite(value) || !std::isfinite(origin)) {
            // floor(NaN) is NaN and the int cast is undefined; a non-finite source
            // or grid origin resolves to cell 0 instead of arbitrary coordinates.
            return 0;
        }
        const f64 cell = std::floor(static_cast<f64>(value - origin) / static_cast<f64>(config_.cell_size));
        if (!std::isfinite(cell)) {
            return 0;
        }
        if (cell <= static_cast<f64>(std::numeric_limits<i32>::min())) {
            return std::numeric_limits<i32>::min();
        }
        if (cell >= static_cast<f64>(std::numeric_limits<i32>::max())) {
            return std::numeric_limits<i32>::max();
        }
        return static_cast<i32>(cell);
    };
    return CellCoord{axis(world.x, config_.origin_x), axis(world.z, config_.origin_z)};
}

bool CellGrid::contains(const CellCoord& cell) const noexcept {
    return cell.x >= 0 && cell.z >= 0 && cell.x < config_.cells_x && cell.z < config_.cells_z;
}

Vec3 CellGrid::cell_origin(const CellCoord& cell) const noexcept {
    return Vec3{config_.origin_x + static_cast<f32>(cell.x) * config_.cell_size, config_.min_y,
                config_.origin_z + static_cast<f32>(cell.z) * config_.cell_size};
}

Vec3 CellGrid::cell_center(const CellCoord& cell) const noexcept {
    return Vec3{config_.origin_x + (static_cast<f32>(cell.x) + 0.5f) * config_.cell_size,
                (config_.min_y + config_.max_y) * 0.5f,
                config_.origin_z + (static_cast<f32>(cell.z) + 0.5f) * config_.cell_size};
}

AABB CellGrid::cell_bounds(const CellCoord& cell) const noexcept {
    const Vec3 origin = cell_origin(cell);
    return AABB::from_min_max(
        origin, Vec3{origin.x + config_.cell_size, config_.max_y, origin.z + config_.cell_size});
}

i32 CellGrid::chebyshev_distance(const CellCoord& a, const CellCoord& b) const noexcept {
    i64 dx = static_cast<i64>(a.x) - static_cast<i64>(b.x);
    i64 dz = static_cast<i64>(a.z) - static_cast<i64>(b.z);
    dx = dx < 0 ? -dx : dx;
    dz = dz < 0 ? -dz : dz;
    const i64 distance = std::max(dx, dz);
    return distance > static_cast<i64>(std::numeric_limits<i32>::max()) ? std::numeric_limits<i32>::max()
                                                                        : static_cast<i32>(distance);
}

std::vector<CellCoord> CellGrid::cells_in_radius(const CellCoord& center, i32 radius) const {
    std::vector<CellCoord> cells;
    if (radius < 0) {
        return cells;
    }
    const i64 min_x = std::max<i64>(0, static_cast<i64>(center.x) - radius);
    const i64 max_x = std::min<i64>(config_.cells_x - 1, static_cast<i64>(center.x) + radius);
    const i64 min_z = std::max<i64>(0, static_cast<i64>(center.z) - radius);
    const i64 max_z = std::min<i64>(config_.cells_z - 1, static_cast<i64>(center.z) + radius);
    for (i64 x = min_x; x <= max_x; ++x) {
        for (i64 z = min_z; z <= max_z; ++z) {
            cells.push_back(CellCoord{static_cast<i32>(x), static_cast<i32>(z)});
        }
    }
    return cells;
}

// ---------------------------------------------------------------------------
// HLOD handoff
// ---------------------------------------------------------------------------

HlodHandoff::HlodHandoff(HlodHandoffConfig config) : config_(config) {
    config_.fade_in_seconds = non_negative(config_.fade_in_seconds);
    config_.fade_out_seconds = non_negative(config_.fade_out_seconds);
}

void HlodHandoff::set_full(const CellCoord& cell, bool full) {
    auto [entry, inserted] = entries_.try_emplace(cell);
    entry->second.full = full;
    if (inserted) {
        // A cell first seen as a proxy appears immediately; a cell that was
        // full starts with an invisible proxy and fades it out.
        entry->second.proxy_alpha = full ? 0.0f : 1.0f;
    }
}

void HlodHandoff::set_none(const CellCoord& cell) {
    entries_.erase(cell);
}

void HlodHandoff::update(f32 dt) {
    if (dt <= 0.0f) {
        return;
    }
    for (auto& [cell, entry] : entries_) {
        (void)cell;
        const f32 target = entry.full ? 0.0f : 1.0f;
        const f32 duration = entry.full ? config_.fade_out_seconds : config_.fade_in_seconds;
        if (entry.proxy_alpha == target) {
            continue;
        }
        if (duration <= 0.0f) {
            entry.proxy_alpha = target;
            continue;
        }
        const f32 step = dt / duration;
        if (entry.proxy_alpha < target) {
            entry.proxy_alpha = std::min(target, entry.proxy_alpha + step);
        } else {
            entry.proxy_alpha = std::max(target, entry.proxy_alpha - step);
        }
    }
}

void HlodHandoff::clear() {
    entries_.clear();
}

f32 HlodHandoff::proxy_alpha(const CellCoord& cell) const {
    const auto found = entries_.find(cell);
    return found == entries_.end() ? 0.0f : found->second.proxy_alpha;
}

f32 HlodHandoff::full_alpha(const CellCoord& cell) const {
    const auto found = entries_.find(cell);
    return found != entries_.end() && found->second.full ? 1.0f : 0.0f;
}

CellRepresentation HlodHandoff::representation(const CellCoord& cell) const {
    const auto found = entries_.find(cell);
    if (found == entries_.end()) {
        return CellRepresentation::None;
    }
    if (found->second.full) {
        return CellRepresentation::Full;
    }
    return found->second.proxy_alpha > 0.0f ? CellRepresentation::Proxy : CellRepresentation::None;
}

usize HlodHandoff::proxy_count() const {
    usize count = 0;
    for (const auto& [cell, entry] : entries_) {
        (void)cell;
        // A loaded cell whose proxy is still fading out is represented by its
        // detail geometry, not by a proxy; counting it would overstate the
        // streamed census after every reload.
        if (!entry.full && entry.proxy_alpha > 0.0f) {
            ++count;
        }
    }
    return count;
}

// ---------------------------------------------------------------------------
// Mosaic
// ---------------------------------------------------------------------------

Mosaic::Mosaic(CellGrid grid, CellSourcePtr source, StreamingConfig config)
    : Mosaic(std::move(grid), std::move(source), config, nullptr) {}

Mosaic::Mosaic(CellGrid grid, CellSourcePtr source, StreamingConfig config, const WorldAsset* asset)
    : grid_(std::move(grid)), source_(std::move(source)), config_(config), hlod_(config.hlod), asset_(asset) {
    if (source_ == nullptr) {
        WHALE_ASSERT(false, "Mosaic requires a streaming source");
        source_ = std::make_shared<InMemoryCellSource>();
    }

    const i32 max_radius = std::max(grid_.cells_x(), grid_.cells_z());
    config_.load_radius = std::min(std::max<i32>(0, config_.load_radius), max_radius);
    config_.unload_radius = std::min(std::max(config_.load_radius, config_.unload_radius), max_radius);
    config_.hlod_radius = std::min(std::max(config_.unload_radius, config_.hlod_radius), max_radius);
    config_.worker_count = std::clamp<u32>(config_.worker_count, 1u, 8u);
    config_.max_loaded_cells = std::max<u32>(1u, config_.max_loaded_cells);
    config_.max_in_flight = std::max<u32>(1u, config_.max_in_flight);
    config_.max_commits_per_update = std::max<u32>(1u, config_.max_commits_per_update);
    config_.max_commit_bytes_per_update = std::max<usize>(1u, config_.max_commit_bytes_per_update);
    config_.entity_memory_estimate = std::max<usize>(1u, config_.entity_memory_estimate);
    config_.unknown_cell_estimate_bytes = std::max<usize>(1u, config_.unknown_cell_estimate_bytes);
    config_.max_saves_per_update = std::max<u32>(1u, config_.max_saves_per_update);
    config_.max_save_bytes_per_update = std::max<usize>(1u, config_.max_save_bytes_per_update);
    config_.lod_coarse_distance_m = std::clamp(config_.lod_coarse_distance_m, 0.0f, 1.0e7f);
    config_.hlod = hlod_.config();
    uploads_.set_byte_budget(config_.upload_byte_budget);
    uploads_.set_max_items(config_.upload_max_items);
    initialize_layer_state();

    if (config_.asynchronous) {
        start_workers();
    }
}

Mosaic::~Mosaic() {
    stop_workers();
}

void Mosaic::start_workers() {
    workers_.reserve(config_.worker_count);
    for (u32 index = 0; index < config_.worker_count; ++index) {
        workers_.emplace_back([this] { worker_loop(); });
    }
}

void Mosaic::stop_workers() {
    {
        std::lock_guard lock(queue_mutex_);
        if (stopping_) {
            return;
        }
        stopping_ = true;
        const u32 queued = static_cast<u32>(requests_.size());
        const u32 current = in_flight_.load();
        in_flight_.store(current > queued ? current - queued : 0u);
        requests_.clear();
    }
    work_cv_.notify_all();
    for (std::thread& worker : workers_) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    workers_.clear();
}

void Mosaic::worker_loop() {
    for (;;) {
        Request request;
        {
            std::unique_lock lock(queue_mutex_);
            work_cv_.wait(lock, [this] { return stopping_ || !requests_.empty(); });
            if (requests_.empty()) {
                if (stopping_) {
                    return;
                }
                continue;
            }
            request = requests_.front();
            requests_.pop_front();
        }

        CellReadResult read = source_->read(request.cell);

        {
            std::lock_guard lock(queue_mutex_);
            Result result;
            result.cell = request.cell;
            result.generation = request.generation;
            result.sequence = request.sequence;
            result.completion = next_completion_.fetch_add(1u);
            if (read.status == CellReadStatus::Ok && !read.bytes.empty()) {
                const std::string_view json(reinterpret_cast<const char*>(read.bytes.data()),
                                            read.bytes.size());
                result.prepared = prepare_scene(json, nullptr);
                if (result.prepared) {
                    result.entity_count = result.prepared->entity_count();
                }
            }
            result.upload_bytes_estimate =
                read.bytes.size() + static_cast<usize>(result.entity_count) * config_.entity_memory_estimate;
            result.status = read.status;
            result.bytes = std::move(read.bytes);
            result.error = std::move(read.error);
            // Keyed by request sequence so completion order never depends on
            // which worker happened to finish first.
            completed_.emplace(request.sequence, std::move(result));
            in_flight_.fetch_sub(1);
        }
        done_cv_.notify_all();
    }
}

bool Mosaic::enqueue(const CellCoord& cell, u64 sequence, std::string* error) {
    {
        std::lock_guard lock(queue_mutex_);
        if (in_flight_.load() >= config_.max_in_flight) {
            if (error != nullptr) {
                *error = "streaming source is at its in-flight budget";
            }
            return false;
        }
        Request request;
        request.cell = cell;
        request.generation = cells_[cell].generation;
        request.sequence = sequence;
        requests_.push_back(request);
        in_flight_.fetch_add(1);
    }
    work_cv_.notify_one();
    return true;
}

Mosaic::CellRuntime& Mosaic::runtime(const CellCoord& cell) {
    return cells_[cell];
}

CellStreamState Mosaic::state(const CellCoord& cell) const {
    const auto found = cells_.find(cell);
    return found == cells_.end() ? CellStreamState::Unloaded : found->second.state;
}

bool Mosaic::is_loaded(const CellCoord& cell) const {
    return state(cell) == CellStreamState::Loaded;
}

bool Mosaic::is_dirty(const CellCoord& cell) const {
    const auto found = cells_.find(cell);
    return found != cells_.end() && found->second.dirty;
}

const std::vector<Entity>& Mosaic::owned_entities(const CellCoord& cell) const {
    static const std::vector<Entity> kEmpty;
    const auto found = owned_.find(cell);
    return found == owned_.end() ? kEmpty : found->second;
}

void Mosaic::assign_entity(Entity entity, const CellCoord& cell) {
    if (entity == kInvalidEntity || !grid_.contains(cell)) {
        return;
    }
    const auto existing = owner_by_entity_.find(entity);
    if (existing != owner_by_entity_.end()) {
        if (existing->second == cell) {
            return;
        }
        const CellCoord previous = existing->second;
        auto previous_list = owned_.find(previous);
        if (previous_list != owned_.end()) {
            auto& entities = previous_list->second;
            entities.erase(std::remove(entities.begin(), entities.end(), entity), entities.end());
        }
        CellRuntime& previous_state = runtime(previous);
        previous_state.dirty = true;
        if (previous_state.entity_count > 0) {
            --previous_state.entity_count;
        }
        estimated_bytes_ -= (std::min)(estimated_bytes_, config_.entity_memory_estimate);
    }
    owner_by_entity_[entity] = cell;
    owned_[cell].push_back(entity);
    CellRuntime& assigned = runtime(cell);
    ++assigned.entity_count;
    assigned.dirty = true;
    estimated_bytes_ += config_.entity_memory_estimate;
}

bool Mosaic::release_entity(Entity entity) {
    const auto existing = owner_by_entity_.find(entity);
    if (existing == owner_by_entity_.end()) {
        return false;
    }
    const CellCoord cell = existing->second;
    owner_by_entity_.erase(existing);
    auto list = owned_.find(cell);
    if (list != owned_.end()) {
        auto& entities = list->second;
        entities.erase(std::remove(entities.begin(), entities.end(), entity), entities.end());
        if (entities.empty()) {
            owned_.erase(list);
        }
    }
    runtime(cell).dirty = true;
    CellRuntime& released = runtime(cell);
    if (released.entity_count > 0) {
        --released.entity_count;
    }
    estimated_bytes_ -= (std::min)(estimated_bytes_, config_.entity_memory_estimate);
    return true;
}

bool Mosaic::try_cell_for_entity(Entity entity, CellCoord& cell) const {
    const auto found = owner_by_entity_.find(entity);
    if (found == owner_by_entity_.end()) {
        return false;
    }
    cell = found->second;
    return true;
}

void Mosaic::mark_dirty(const CellCoord& cell) {
    runtime(cell).dirty = true;
}

void Mosaic::mark_all_dirty() {
    for (auto& [cell, entry] : cells_) {
        (void)cell;
        if (entry.state == CellStreamState::Loaded) {
            entry.dirty = true;
        }
    }
}

bool Mosaic::request_load(const CellCoord& cell, std::string* error) {
    if (!grid_.contains(cell)) {
        if (error != nullptr) {
            *error = "cell is outside the grid";
        }
        return false;
    }

    CellRuntime& entry = runtime(cell);
    if (entry.state == CellStreamState::Loaded || entry.state == CellStreamState::Loading) {
        return true;
    }
    // Explicit requests share the same hard cap as update()-driven admission;
    // otherwise a caller can load unbounded cells one request at a time.
    u64 active_cells = 0;
    for (const auto& [other, state] : cells_) {
        (void)other;
        if (state.state == CellStreamState::Loaded || state.state == CellStreamState::Loading) {
            ++active_cells;
        }
    }
    if (config_.max_loaded_cells > 0 && active_cells >= config_.max_loaded_cells) {
        if (error != nullptr) {
            *error = "the loaded-cell cap is reached";
        }
        return false;
    }

    entry.state = CellStreamState::Loading;
    ++entry.generation;
    entry.budget_blocked = false;

    if (config_.asynchronous) {
        const u64 sequence = next_request_sequence_;
        if (!enqueue(cell, sequence, error)) {
            entry.state = CellStreamState::Unloaded;
            return false;
        }
        ++next_request_sequence_;
        entry.pending_sequence = sequence;
        entry.has_pending_sequence = true;
        return true;
    }

    CellReadResult read = source_->read(cell);
    Result result;
    result.cell = cell;
    result.generation = entry.generation;
    result.sequence = next_request_sequence_++;
    result.completion = next_completion_.fetch_add(1u);
    if (read.status == CellReadStatus::Ok && !read.bytes.empty()) {
        const std::string_view json(reinterpret_cast<const char*>(read.bytes.data()), read.bytes.size());
        result.prepared = prepare_scene(json, nullptr);
        if (result.prepared) {
            result.entity_count = result.prepared->entity_count();
        }
    }
    result.upload_bytes_estimate =
        read.bytes.size() + static_cast<usize>(result.entity_count) * config_.entity_memory_estimate;
    result.status = read.status;
    result.bytes = std::move(read.bytes);
    result.error = std::move(read.error);
    {
        std::lock_guard lock(queue_mutex_);
        completed_.emplace(result.sequence, std::move(result));
    }
    done_cv_.notify_all();
    return true;
}

void Mosaic::cancel_load(const CellCoord& cell) {
    const auto found = cells_.find(cell);
    if (found == cells_.end() || found->second.state != CellStreamState::Loading) {
        return;
    }
    CellRuntime& entry = found->second;
    entry.state = CellStreamState::Unloaded;
    ++entry.generation;

    if (entry.has_pending_sequence) {
        const u64 sequence = entry.pending_sequence;
        bool removed_from_queue = false;
        {
            std::lock_guard lock(queue_mutex_);
            const auto request =
                std::find_if(requests_.begin(), requests_.end(),
                             [sequence](const Request& candidate) { return candidate.sequence == sequence; });
            if (request != requests_.end()) {
                requests_.erase(request);
                in_flight_.fetch_sub(1);
                removed_from_queue = true;
            }
        }
        (void)removed_from_queue;
        retire_sequence(sequence);
        entry.has_pending_sequence = false;
    }
}

void Mosaic::retire_sequence(u64 sequence) {
    retired_sequences_.insert(sequence);
    advance_commit_sequence();
}

void Mosaic::advance_commit_sequence() {
    for (;;) {
        const auto retired = retired_sequences_.find(next_commit_sequence_);
        if (retired == retired_sequences_.end()) {
            break;
        }
        retired_sequences_.erase(retired);
        ++next_commit_sequence_;
    }
}

bool Mosaic::save_cell_impl(Scene& scene, const CellCoord& cell, std::string* error, usize* bytes_written) {
    SceneSerializationOptions options;
    options.include_entity = [this, &cell](Entity entity) {
        const auto found = owner_by_entity_.find(entity);
        return found != owner_by_entity_.end() && found->second == cell;
    };

    const std::string json = save_scene_json(scene, scene.components(), options);
    const auto* bytes = reinterpret_cast<const u8*>(json.data());
    const std::span<const u8> payload(bytes, json.size());

    std::string write_error;
    if (!source_->write(cell, payload, &write_error)) {
        ++counters_.save_failures;
        if (error != nullptr) {
            *error = write_error.empty() ? "cell source rejected the write" : write_error;
        }
        return false;
    }
    if (bytes_written != nullptr) {
        *bytes_written = json.size();
    }
    runtime(cell).dirty = false;
    return true;
}

bool Mosaic::save_cell(Scene& scene, const CellCoord& cell, std::string* error) {
    return save_cell_impl(scene, cell, error, nullptr);
}

bool Mosaic::save_dirty_cells(Scene& scene, std::string* error) {
    std::vector<CellCoord> dirty;
    for (const auto& [cell, entry] : cells_) {
        if (entry.dirty && (entry.state == CellStreamState::Loaded || !owned_entities(cell).empty())) {
            dirty.push_back(cell);
        }
    }
    std::sort(dirty.begin(), dirty.end());
    bool all_saved = true;
    for (const CellCoord& cell : dirty) {
        std::string cell_error;
        if (!save_cell(scene, cell, &cell_error)) {
            if (all_saved && error != nullptr) {
                *error = cell_error;
            }
            all_saved = false;
        }
    }
    return all_saved;
}

bool Mosaic::unload_cell_impl(Scene& scene, const CellCoord& cell, bool save, bool budgeted) {
    const auto found = cells_.find(cell);
    if (found == cells_.end()) {
        return true;
    }
    CellRuntime& entry = found->second;

    if (entry.state == CellStreamState::Loading) {
        cancel_load(cell);
    }

    const auto owned = owned_.find(cell);
    const bool has_assigned = owned != owned_.end() && !owned->second.empty();
    const bool needs_save = (entry.state == CellStreamState::Loaded || has_assigned) && save &&
                            config_.save_on_unload && (!config_.save_dirty_only || entry.dirty);
    if (needs_save) {
        if (budgeted) {
            // The serialized size is not known until save_scene_json runs, so
            // charge the last payload size as the estimate. A dirty cell that
            // was never saved falls back to the unknown-cell reservation.
            const usize estimate =
                entry.payload_bytes > 0 ? entry.payload_bytes : config_.unknown_cell_estimate_bytes;
            const bool count_full = update_saves_ >= config_.max_saves_per_update;
            const bool bytes_full =
                update_save_bytes_ > 0 && update_save_bytes_ + estimate > config_.max_save_bytes_per_update;
            if (count_full || bytes_full) {
                // Keep the cell resident so its edits are not lost; the next
                // update retries the write once the budget has room.
                ++counters_.save_deferrals;
                return false;
            }
        }
        std::string save_error;
        usize written = 0;
        if (!save_cell_impl(scene, cell, &save_error, &written)) {
            WHALE_LOG_ERROR("scene.mosaic", "failed to save cell ({}, {}): {}", cell.x, cell.z, save_error);
            if (config_.abort_unload_on_save_failure) {
                return false;
            }
        } else if (budgeted) {
            ++update_saves_;
            update_save_bytes_ += written;
        }
    }

    if (owned != owned_.end()) {
        const std::vector<Entity> entities = owned->second;
        for (Entity entity : entities) {
            owner_by_entity_.erase(entity);
            entity_layers_.erase(entity);
            if (scene.registry().valid(entity)) {
                scene.destroy(entity);
            }
        }
        owned_.erase(owned);
    }

    if (entry.state == CellStreamState::Loaded) {
        loaded_bytes_ -= entry.payload_bytes;
        estimated_bytes_ -= entry.payload_bytes + entry.entity_count * config_.entity_memory_estimate;
        ++counters_.cells_unloaded;
    }

    const bool was_resident =
        entry.state == CellStreamState::Loaded || entry.state == CellStreamState::Loading;
    entry.state = CellStreamState::Unloaded;
    entry.payload_bytes = 0;
    entry.entity_count = 0;
    entry.dirty = false;
    entry.budget_blocked = false;
    entry.has_pending_sequence = false;
    entry.lod = CellLod::None;

    if (was_resident) {
        hlod_.set_full(cell, false);
    } else {
        hlod_.set_none(cell);
    }
    return true;
}

bool Mosaic::unload_cell(Scene& scene, const CellCoord& cell, bool save) {
    // An explicit unload is a caller-owned operation: it must not half-succeed
    // because a frame budget was reached.
    return unload_cell_impl(scene, cell, save, false);
}

void Mosaic::unload_all(Scene& scene) {
    std::vector<CellCoord> cells;
    for (const auto& [cell, entry] : cells_) {
        if (entry.state != CellStreamState::Unloaded || !owned_entities(cell).empty()) {
            cells.push_back(cell);
        }
    }
    std::sort(cells.begin(), cells.end());
    for (const CellCoord& cell : cells) {
        unload_cell(scene, cell, true);
    }
    for (auto& [cell, entry] : cells_) {
        (void)cell;
        entry.budget_blocked = false;
    }
    hlod_.clear();
}

void Mosaic::drain_results() {
    {
        std::lock_guard lock(queue_mutex_);
        for (auto& [sequence, result] : completed_) {
            (void)sequence;
            deferred_.push_back(std::move(result));
        }
        completed_.clear();
    }
    // Ordered mode keeps request order. Out-of-order mode applies ready cells
    // in the order their reads finished, which is the point of the v2 option.
    // Either way repeated drains stay deterministic for the same completions.
    if (config_.out_of_order_commit) {
        std::sort(deferred_.begin(), deferred_.end(),
                  [](const Result& a, const Result& b) { return a.completion < b.completion; });
    } else {
        std::sort(deferred_.begin(), deferred_.end(),
                  [](const Result& a, const Result& b) { return a.sequence < b.sequence; });
    }
}

f64 Mosaic::distance_squared(const CellCoord& cell, const Vec3& viewer) const {
    const Vec3 center = grid_.cell_center(cell);
    const f64 dx = static_cast<f64>(center.x) - static_cast<f64>(viewer.x);
    const f64 dz = static_cast<f64>(center.z) - static_cast<f64>(viewer.z);
    return dx * dx + dz * dz;
}

bool Mosaic::commit(Scene& scene, Result&& result, usize& committed_bytes, bool respect_memory_budget) {
    scene_ = &scene;
    const auto found = cells_.find(result.cell);
    if (found == cells_.end() || found->second.state != CellStreamState::Loading ||
        found->second.generation != result.generation) {
        ++counters_.stale_results;
        return false;
    }
    CellRuntime& entry = found->second;

    if (result.status == CellReadStatus::Error) {
        entry.state = CellStreamState::Failed;
        entry.has_pending_sequence = false;
        ++counters_.load_failures;
        const std::string_view message =
            result.error.empty() ? std::string_view{"source error"} : std::string_view{result.error};
        WHALE_LOG_ERROR("scene.mosaic", "failed to read cell ({}, {}): {}", result.cell.x, result.cell.z,
                        message);
        return false;
    }

    if (result.status == CellReadStatus::Missing || result.bytes.empty()) {
        entry.state = CellStreamState::Loaded;
        entry.payload_bytes = 0;
        // Keep any entities assigned while the read was in flight; only the
        // loaded payload contributes no new owned entities.
        entry.size_hint_bytes = 0;
        entry.lod = CellLod::Full;
        entry.last_touch_frame = frame_;
        entry.dirty = false;
        entry.budget_blocked = false;
        entry.has_pending_sequence = false;
        hlod_.set_full(result.cell, true);
        ++counters_.cells_loaded;
        ++counters_.cells_committed;
        return true;
    }

    // The additive loader reports exactly the entities it created. Diffing the
    // live registry against a `before` snapshot made every commit O(scene);
    // this keeps the apply cost O(cell) regardless of how much unrelated
    // content is resident.
    std::vector<Entity> created;
    std::string load_error;
    // The JSON DOM was parsed on the worker; applying the prepared form never
    // parses it again on the main thread. Fall back to a fresh prepare only for
    // a result produced by a caller that did not use the streaming path.
    bool loaded = false;
    if (result.prepared) {
        loaded = result.prepared->apply(scene, scene.components(), {}, true, &load_error, &created);
    } else {
        const std::string_view json(reinterpret_cast<const char*>(result.bytes.data()), result.bytes.size());
        loaded = load_scene_json_additive(scene, scene.components(), json, {}, &load_error, &created);
    }
    if (!loaded) {
        // The additive loader reports whatever it created before a late
        // component failure; destroy it so a rejected cell never leaves a
        // partial actor set in the scene.
        for (Entity entity : created) {
            if (scene.registry().valid(entity)) {
                scene.destroy(entity);
            }
        }
        entry.state = CellStreamState::Failed;
        entry.has_pending_sequence = false;
        ++counters_.load_failures;
        WHALE_LOG_ERROR("scene.mosaic", "cell ({}, {}) rejected: {}", result.cell.x, result.cell.z,
                        load_error);
        return false;
    }

    const usize cell_bytes = result.bytes.size() + created.size() * config_.entity_memory_estimate;
    if (respect_memory_budget && estimated_bytes_ + cell_bytes > config_.memory_budget_bytes) {
        // Roll the partial cell back: streaming must never silently exceed the
        // configured resident budget.
        for (Entity entity : created) {
            if (scene.registry().valid(entity)) {
                scene.destroy(entity);
            }
            entity_layers_.erase(entity);
        }
        entry.state = CellStreamState::Unloaded;
        ++entry.generation;
        entry.budget_blocked = true;
        entry.has_pending_sequence = false;
        ++counters_.budget_rejections;
        return false;
    }

    std::vector<Entity>& owned = owned_[result.cell];
    owned.insert(owned.end(), created.begin(), created.end());
    for (Entity entity : created) {
        owner_by_entity_[entity] = result.cell;
        remember_entity_layers(entity);
        // Visibility is per-entity, so the commit never walks the other cells.
        apply_layer_visibility_to(entity);
    }

    counters_.last_commit_entities = created.size();
    counters_.total_commit_entities += created.size();

    entry.state = CellStreamState::Loaded;
    entry.payload_bytes = result.bytes.size();
    // `created` are the entities the load added. Any entities assigned to the
    // cell while it was loading are already counted, so accumulate rather than
    // overwrite; unload subtracts the same total.
    entry.entity_count += created.size();
    entry.size_hint_bytes = result.bytes.size();
    entry.lod = CellLod::Full;
    entry.last_touch_frame = frame_;
    entry.dirty = false;
    entry.budget_blocked = false;
    entry.has_pending_sequence = false;

    loaded_bytes_ += entry.payload_bytes;
    estimated_bytes_ += cell_bytes;
    // The per-update byte gate is payload-only: the entity apply cost is only known
    // after the cell is loaded, so it is enforced by the resident memory budget
    // above, not by the pre-commit byte check.
    committed_bytes += entry.payload_bytes;
    hlod_.set_full(result.cell, true);
    ++counters_.cells_loaded;
    ++counters_.cells_committed;
    return true;
}

void Mosaic::commit_ready(Scene& scene, bool blocking) {
    advance_commit_sequence();
    usize committed_bytes = 0;
    usize committed_entities = 0;
    u32 commits = 0;
    while (!deferred_.empty()) {
        if (config_.max_commit_entities_per_update != 0u &&
            committed_entities >= config_.max_commit_entities_per_update) {
            ++counters_.entity_budget_deferrals;
            break;
        }
        Result& front = deferred_.front();
        if (front.sequence < next_commit_sequence_) {
            // Stale result: a canceled generation or an already-retired request.
            deferred_.erase(deferred_.begin());
            continue;
        }
        if (!config_.out_of_order_commit && front.sequence > next_commit_sequence_) {
            // A predecessor is still in flight. Even if this result finished
            // first, it waits so the commit order matches request order.
            advance_commit_sequence();
            if (deferred_.front().sequence > next_commit_sequence_) {
                break;
            }
            continue;
        }

        if (!blocking) {
            if (commits >= config_.max_commits_per_update) {
                break;
            }
            if (committed_bytes > 0 &&
                committed_bytes + front.bytes.size() > config_.max_commit_bytes_per_update) {
                // Payload bytes only; the entity apply cost is bounded by the
                // resident memory budget after the load, not known here.
                break;
            }
            if (config_.max_commit_entities_per_update != 0u &&
                committed_entities + front.entity_count > config_.max_commit_entities_per_update) {
                // The worker already parsed the payload, so this is the exact
                // entity count: no overshoot by committing a whole cell blindly.
                ++counters_.entity_budget_deferrals;
                break;
            }
        }

        Result moved = std::move(front);
        const CellCoord committed_cell = moved.cell;
        const usize upload_estimate = moved.upload_bytes_estimate;
        const u64 committed_generation = moved.generation;
        deferred_.erase(deferred_.begin());
        // In ordered mode the commit itself advances the frontier. In out-of-order
        // mode it must not: the frontier still tracks the oldest uncommitted
        // request, and commit() rejects stale generations independently.
        if (!config_.out_of_order_commit) {
            ++next_commit_sequence_;
        }
        if (commit(scene, std::move(moved), committed_bytes, true)) {
            last_commit_batch_.push_back(committed_cell);
            committed_entities += counters_.last_commit_entities;
            counters_.last_commit_upload_bytes = upload_estimate;
            counters_.total_upload_bytes += upload_estimate;
            if (config_.upload_scheduling) {
                UploadRequest request;
                request.key = static_cast<u64>(CellCoordHash{}(committed_cell));
                request.bytes = upload_estimate;
                request.priority = 0; // FIFO across cells; the scheduler handles priority for other owners.
                request.generation = committed_generation;
                uploads_.submit(request);
            }
        }
        ++commits;
    }
}

void Mosaic::update_lod(std::span<const StreamingFocus> focuses) {
    const i32 proxy_radius = max_hlod_radius(focuses);
    for (auto& [cell, entry] : cells_) {
        (void)cell;
        entry.lod = CellLod::None;
    }
    if (focuses.empty()) {
        return;
    }
    for (auto& [cell, entry] : cells_) {
        const bool represented = nearest_hlod_distance(cell, focuses) <= proxy_radius;
        if (!represented) {
            continue;
        }
        const f64 distance_m = std::sqrt(nearest_distance_squared(cell, focuses));
        const bool coarse_distance = config_.lod_coarse_distance_m <= 0.0f ||
                                     distance_m <= static_cast<f64>(config_.lod_coarse_distance_m);

        if (entry.state == CellStreamState::Loaded) {
            // A committed cell is the fine representation. The renderer still
            // applies its own distance handoff inside the draw plan.
            entry.lod = CellLod::Full;
        } else if (config_.lod_fallback_for_missing) {
            // Missing or budget-deferred fine cell: its parent coarse
            // representation keeps the cell on screen instead of a hole.
            entry.lod = coarse_distance ? CellLod::Coarse : CellLod::Group;
        }
    }
}

void Mosaic::recompute_resident_bytes() {
    loaded_bytes_ = 0;
    estimated_bytes_ = 0;
    for (const auto& [cell, entry] : cells_) {
        (void)cell;
        if (entry.state != CellStreamState::Loaded) {
            continue;
        }
        loaded_bytes_ += entry.payload_bytes;
        estimated_bytes_ += entry.payload_bytes + entry.entity_count * config_.entity_memory_estimate;
    }
}

// ---------------------------------------------------------------------------
// Data layers
// ---------------------------------------------------------------------------

void Mosaic::initialize_layer_state() {
    layer_active_.clear();
    layer_visible_.clear();
    layer_policy_.clear();
    if (asset_ != nullptr) {
        for (const DataLayerDefinition& definition : asset_->layers().definitions()) {
            layer_active_[definition.name] = definition.initially_active;
            layer_visible_[definition.name] = definition.editor_visible;
            layer_policy_[definition.name] = static_cast<u8>(definition.policy);
        }
    }
    if (layer_active_.empty()) {
        layer_active_["Default"] = true;
        layer_visible_["Default"] = true;
        layer_policy_["Default"] = static_cast<u8>(DataLayerPolicy::Runtime);
    }
    rebuild_always_loaded_cells();
}

void Mosaic::rebuild_always_loaded_cells() {
    always_loaded_cells_.clear();
    if (asset_ == nullptr) {
        return;
    }
    // The asset owns the actor table; derive the always-loaded set from it so
    // a runtime toggle is reflected on the next update.
    for (const ActorRecord& actor : asset_->actors()) {
        bool always = false;
        for (const std::string& name : actor.layers) {
            const auto found = layer_policy_.find(name);
            if (found != layer_policy_.end() &&
                found->second == static_cast<u8>(DataLayerPolicy::AlwaysLoaded) && data_layer_active(name)) {
                always = true;
                break;
            }
        }
        if (always) {
            always_loaded_cells_.push_back(actor.cell);
        }
    }
    std::sort(always_loaded_cells_.begin(), always_loaded_cells_.end());
    always_loaded_cells_.erase(std::unique(always_loaded_cells_.begin(), always_loaded_cells_.end()),
                               always_loaded_cells_.end());
}

void Mosaic::attach_world_asset(const WorldAsset* asset) {
    asset_ = asset;
    initialize_layer_state();
    refresh_layer_visibility();
}

bool Mosaic::layer_known(std::string_view name) const {
    return layer_active_.find(std::string(name)) != layer_active_.end();
}

std::vector<std::string> Mosaic::data_layer_names() const {
    std::vector<std::string> names;
    names.reserve(layer_active_.size());
    for (const auto& [name, active] : layer_active_) {
        (void)active;
        names.push_back(name);
    }
    return names;
}

bool Mosaic::data_layer_active(std::string_view name) const {
    const auto found = layer_active_.find(std::string(name));
    return found == layer_active_.end() ? true : found->second;
}

bool Mosaic::data_layer_editor_visible(std::string_view name) const {
    const auto found = layer_visible_.find(std::string(name));
    return found == layer_visible_.end() ? true : found->second;
}

bool Mosaic::set_data_layer_active(std::string_view name, bool active) {
    auto found = layer_active_.find(std::string(name));
    if (found == layer_active_.end()) {
        return false;
    }
    if (found->second == active) {
        return true;
    }
    found->second = active;
    ++counters_.layer_toggles;
    rebuild_always_loaded_cells();
    refresh_layer_visibility();
    return true;
}

bool Mosaic::set_data_layer_editor_visible(std::string_view name, bool visible) {
    auto found = layer_visible_.find(std::string(name));
    if (found == layer_visible_.end()) {
        return false;
    }
    if (found->second == visible) {
        return true;
    }
    found->second = visible;
    ++counters_.layer_toggles;
    refresh_layer_visibility();
    return true;
}

bool Mosaic::entity_layer_active(Entity entity) const {
    const auto found = entity_layers_.find(entity);
    if (found == entity_layers_.end()) {
        return true;
    }
    for (const std::string& name : found->second) {
        const auto active = layer_active_.find(name);
        const auto visible = layer_visible_.find(name);
        if (active != layer_active_.end() && !active->second) {
            return false;
        }
        if (visible != layer_visible_.end() && !visible->second) {
            return false;
        }
    }
    return true;
}

std::vector<std::string> Mosaic::entity_layers(Entity entity) const {
    const auto found = entity_layers_.find(entity);
    return found == entity_layers_.end() ? std::vector<std::string>{} : found->second;
}

const std::vector<std::string>& Mosaic::entity_layers_ref(Entity entity) const {
    static const std::vector<std::string> empty;
    const auto found = entity_layers_.find(entity);
    return found == entity_layers_.end() ? empty : found->second;
}

std::vector<Entity> Mosaic::entities_in_layer(std::string_view name) const {
    std::vector<Entity> result;
    for (const auto& [entity, layers] : entity_layers_) {
        if (std::find(layers.begin(), layers.end(), name) != layers.end()) {
            result.push_back(entity);
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

void Mosaic::remember_entity_layers(Entity entity) {
    std::vector<std::string> layers;
    const NameComponent* name =
        scene_ != nullptr ? scene_->registry().try_get<NameComponent>(entity) : nullptr;
    if (asset_ != nullptr && name != nullptr) {
        if (const ActorRecord* record = asset_->find_actor_by_name(name->name); record != nullptr) {
            layers = record->layers;
        }
    }
    if (layers.empty()) {
        layers.push_back("Default");
    }
    entity_layers_[entity] = std::move(layers);
}

void Mosaic::apply_layer_visibility_to(Entity entity) {
    if (scene_ == nullptr || !scene_->registry().valid(entity)) {
        return;
    }
    const bool visible = entity_layer_active(entity);
    const bool hidden = scene_->registry().has<HiddenTag>(entity);
    if (visible && hidden) {
        scene_->registry().remove<HiddenTag>(entity);
    } else if (!visible && !hidden) {
        scene_->registry().emplace<HiddenTag>(entity);
    }
}

void Mosaic::refresh_layer_visibility() {
    if (scene_ == nullptr) {
        return;
    }
    for (const auto& [entity, cell] : owner_by_entity_) {
        (void)cell;
        apply_layer_visibility_to(entity);
    }
}

// ---------------------------------------------------------------------------
// Streaming
// ---------------------------------------------------------------------------

bool Mosaic::cell_is_streamable(const CellCoord& cell) const {
    if (asset_ == nullptr) {
        return true;
    }
    const std::span<const u32> indices = asset_->actors_in_cell(cell);
    if (indices.empty()) {
        return true;
    }
    for (const u32 index : indices) {
        const ActorRecord& record = asset_->actors()[index];
        if (record.layers.empty()) {
            return true;
        }
        for (const std::string& name : record.layers) {
            const auto policy = layer_policy_.find(name);
            if (policy == layer_policy_.end()) {
                // Unknown layers are authored data: keep them streaming.
                return true;
            }
            if (policy->second == static_cast<u8>(DataLayerPolicy::Manual)) {
                continue;
            }
            if (data_layer_active(name)) {
                return true;
            }
        }
    }
    return false;
}

f32 Mosaic::cell_range_scale(const CellCoord& cell) const {
    if (asset_ == nullptr) {
        return 1.0f;
    }
    const DataLayerRegistry& registry = asset_->layers();
    f32 scale = 1.0f;
    for (const u32 index : asset_->actors_in_cell(cell)) {
        const ActorRecord& record = asset_->actors()[index];
        for (const std::string& name : record.layers) {
            const DataLayerDefinition* definition = registry.find(name);
            if (definition != nullptr && definition->policy == DataLayerPolicy::Runtime &&
                data_layer_active(name)) {
                scale = std::max(scale, definition->loading_range_scale);
            }
        }
    }
    return std::clamp(scale, 0.25f, 4.0f);
}

bool Mosaic::cell_within_load_radius(const CellCoord& cell, std::span<const StreamingFocus> focuses) const {
    for (const StreamingFocus& focus : focuses) {
        if (grid_.chebyshev_distance(cell, grid_.cell_at(focus.predicted)) <= focus.load_radius) {
            return true;
        }
    }
    return false;
}

bool Mosaic::cell_beyond_unload_radius(const CellCoord& cell, std::span<const StreamingFocus> focuses) const {
    if (focuses.empty()) {
        return true;
    }
    for (const StreamingFocus& focus : focuses) {
        if (grid_.chebyshev_distance(cell, grid_.cell_at(focus.position)) <= focus.unload_radius) {
            return false;
        }
    }
    return true;
}

f64 Mosaic::nearest_distance_squared(const CellCoord& cell, std::span<const StreamingFocus> focuses) const {
    const Vec3 center = grid_.cell_center(cell);
    f64 best = std::numeric_limits<f64>::max();
    for (const StreamingFocus& focus : focuses) {
        const Vec3& point = focus.predicted;
        const f64 dx = static_cast<f64>(center.x) - static_cast<f64>(point.x);
        const f64 dz = static_cast<f64>(center.z) - static_cast<f64>(point.z);
        best = std::min(best, dx * dx + dz * dz);
    }
    return best;
}

i32 Mosaic::nearest_hlod_distance(const CellCoord& cell, std::span<const StreamingFocus> focuses) const {
    if (focuses.empty()) {
        return std::numeric_limits<i32>::max();
    }
    i32 best = std::numeric_limits<i32>::max();
    for (const StreamingFocus& focus : focuses) {
        best = std::min(best, grid_.chebyshev_distance(cell, grid_.cell_at(focus.position)));
    }
    return best;
}

i32 Mosaic::max_hlod_radius(std::span<const StreamingFocus> focuses) const {
    i32 radius = 0;
    for (const StreamingFocus& focus : focuses) {
        radius = std::max(radius, focus.hlod_radius);
    }
    return radius;
}

StreamingStats Mosaic::update(Scene& scene, const Vec3& viewer, f32 dt) {
    StreamingFocus focus;
    focus.name = "viewer";
    focus.position = viewer;
    focus.predicted = viewer;
    focus.load_radius = config_.load_radius;
    focus.unload_radius = config_.unload_radius;
    focus.hlod_radius = config_.hlod_radius;
    scene_ = &scene;
    const std::span<const StreamingFocus> focuses(&focus, 1);
    return update(scene, focuses, dt);
}

StreamingStats Mosaic::update(Scene& scene, std::span<const StreamingFocus> focuses, f32 dt) {
    const Clock clock;
    scene_ = &scene;
    ++frame_;
    last_evicted_ = 0;
    last_commit_batch_.clear();
    update_saves_ = 0;
    update_save_bytes_ = 0;
    // A deferred cell is retried every update; the flag is per-frame state.
    for (auto& [cell, entry] : cells_) {
        (void)cell;
        entry.budget_blocked = false;
    }

    if (config_.hlod.enabled) {
        hlod_.update(dt);
    } else {
        hlod_.clear();
    }

    drain_results();

    std::vector<StreamingFocus> active;
    active.reserve(focuses.size());
    for (const StreamingFocus& focus : focuses) {
        if (focus.active) {
            active.push_back(focus);
        }
    }
    const std::span<const StreamingFocus> active_focuses(active);

    // 1. Unload everything outside every focus's hysteresis radius, farthest
    //    first so a budget-constrained pass frees the least useful cells.
    std::vector<CellCoord> unload;
    for (const auto& [cell, entry] : cells_) {
        if (entry.state == CellStreamState::Unloaded) {
            continue;
        }
        // An AlwaysLoaded cell is pinned: range hysteresis must not unload and
        // immediately re-request it on every update.
        if (std::binary_search(always_loaded_cells_.begin(), always_loaded_cells_.end(), cell)) {
            continue;
        }
        if (cell_beyond_unload_radius(cell, active_focuses)) {
            unload.push_back(cell);
        }
    }
    std::sort(unload.begin(), unload.end(), [this, &active_focuses](const CellCoord& a, const CellCoord& b) {
        const f64 distance_a = nearest_distance_squared(a, active_focuses);
        const f64 distance_b = nearest_distance_squared(b, active_focuses);
        if (distance_a != distance_b) {
            return distance_a > distance_b;
        }
        return b < a;
    });
    for (const CellCoord& cell : unload) {
        if (unload_cell_impl(scene, cell, true, true)) {
            ++last_evicted_;
            ++counters_.cells_evicted;
        }
    }

    u32 loaded_count = [this] {
        u32 count = 0;
        for (const auto& [cell, entry] : cells_) {
            (void)cell;
            if (entry.state == CellStreamState::Loaded) {
                ++count;
            }
        }
        return count;
    }();

    // 2. Proxy range entries exist even if the cell was never loaded, so HLOD
    //    can represent the ring outside the full-detail radius.
    for (const StreamingFocus& focus : active_focuses) {
        const CellCoord focus_cell = grid_.cell_at(focus.position);
        if (grid_.contains(focus_cell)) {
            for (const CellCoord& cell : grid_.cells_in_radius(focus_cell, focus.hlod_radius)) {
                (void)runtime(cell);
            }
        }
    }

    // 3. Evict resident cells outside the load radius until the cell cap and
    //    memory budget have room for at least one more cell. Pinned cells are
    //    never candidates: cells inside any focus's load radius and cells whose
    //    active data layer is AlwaysLoaded. Among candidates, streaming
    //    priority is the nearest-focus distance (farther is less important);
    //    equal priorities evict the least-recently-touched cell, then the
    //    higher cell coordinate so the choice is byte-for-byte deterministic.
    const auto evict_candidate = [&]() -> bool {
        CellCoord best;
        f64 best_distance = -1.0;
        u64 best_touch = std::numeric_limits<u64>::max();
        bool found = false;
        for (const auto& [cell, entry] : cells_) {
            if (entry.state != CellStreamState::Loaded) {
                continue;
            }
            if (cell_within_load_radius(cell, active_focuses)) {
                continue;
            }
            if (std::binary_search(always_loaded_cells_.begin(), always_loaded_cells_.end(), cell)) {
                continue;
            }
            const f64 distance = nearest_distance_squared(cell, active_focuses);
            const bool better =
                !found || distance > best_distance ||
                (distance == best_distance && entry.last_touch_frame < best_touch) ||
                (distance == best_distance && entry.last_touch_frame == best_touch && best < cell);
            if (better) {
                best = cell;
                best_distance = distance;
                best_touch = entry.last_touch_frame;
                found = true;
            }
        }
        if (!found) {
            return false;
        }
        if (unload_cell_impl(scene, best, true, true)) {
            ++last_evicted_;
            ++counters_.cells_evicted;
            return true;
        }
        return false;
    };

    const usize inflight_estimate = static_cast<usize>(in_flight_) * config_.unknown_cell_estimate_bytes;
    for (;;) {
        const bool over_cells = loaded_count >= config_.max_loaded_cells;
        const bool over_bytes = estimated_bytes_ + inflight_estimate + config_.unknown_cell_estimate_bytes >
                                config_.memory_budget_bytes;
        if (!over_cells && !over_bytes) {
            break;
        }
        if (!evict_candidate()) {
            break;
        }
        if (loaded_count > 0) {
            --loaded_count;
        }
    }

    // 4. Build the desired set as the union of every focus's load ring and the
    //    always-loaded layer cells. Range-scaled layers can grow a cell's ring;
    //    Manual-only cells are never requested by proximity.
    f32 max_range_scale = 1.0f;
    for (const auto& [name, policy] : layer_policy_) {
        if (policy == static_cast<u8>(DataLayerPolicy::Runtime) && data_layer_active(name) &&
            asset_ != nullptr) {
            if (const DataLayerDefinition* definition = asset_->layers().find(name); definition != nullptr) {
                max_range_scale = std::max(max_range_scale, definition->loading_range_scale);
            }
        }
    }
    max_range_scale = std::clamp(max_range_scale, 1.0f, 4.0f);

    std::map<CellCoord, f64> desired;
    for (const StreamingFocus& focus : active_focuses) {
        const CellCoord focus_cell = grid_.cell_at(focus.predicted);
        if (!grid_.contains(focus_cell)) {
            continue;
        }
        const i32 search_radius =
            static_cast<i32>(std::ceil(static_cast<f32>(focus.load_radius) * max_range_scale));
        for (const CellCoord& cell : grid_.cells_in_radius(focus_cell, search_radius)) {
            const f32 scale = cell_range_scale(cell);
            if (static_cast<f32>(grid_.chebyshev_distance(cell, focus_cell)) >
                static_cast<f32>(focus.load_radius) * scale) {
                continue;
            }
            if (!cell_is_streamable(cell)) {
                continue;
            }
            const f64 distance = nearest_distance_squared(cell, active_focuses);
            const auto [found, inserted] = desired.emplace(cell, distance);
            if (!inserted && distance < found->second) {
                found->second = distance;
            }
        }
    }
    for (const CellCoord& cell : always_loaded_cells_) {
        if (!grid_.contains(cell) || !cell_is_streamable(cell)) {
            continue;
        }
        desired.emplace(cell, nearest_distance_squared(cell, active_focuses));
    }

    // Cancellation: a cell that left the desired load ring while still inside
    // the unload hysteresis must not keep a worker busy or consume in-flight
    // budget. Queued requests are removed immediately; an in-flight read is
    // retired and its stale result is dropped on arrival.
    for (auto& [cell, entry] : cells_) {
        if (entry.state == CellStreamState::Loading && desired.find(cell) == desired.end()) {
            cancel_load(cell);
        }
    }

    // Residency touch for LRU eviction: every cell still in the desired set is
    // recently used this frame.
    for (const auto& [cell, distance] : desired) {
        (void)distance;
        runtime(cell).last_touch_frame = frame_;
    }

    std::vector<CellCoord> ordered;
    ordered.reserve(desired.size());
    for (const auto& [cell, distance] : desired) {
        (void)distance;
        ordered.push_back(cell);
    }
    std::sort(ordered.begin(), ordered.end(), [&desired](const CellCoord& a, const CellCoord& b) {
        const f64 distance_a = desired.at(a);
        const f64 distance_b = desired.at(b);
        if (distance_a != distance_b) {
            return distance_a < distance_b;
        }
        return a < b;
    });

    for (const CellCoord& cell : ordered) {
        CellRuntime& entry = runtime(cell);
        if (entry.state != CellStreamState::Unloaded || entry.budget_blocked) {
            continue;
        }

        const u32 resident = [this] {
            u32 count = 0;
            for (const auto& [candidate, candidate_entry] : cells_) {
                (void)candidate;
                if (candidate_entry.state == CellStreamState::Loaded ||
                    candidate_entry.state == CellStreamState::Loading) {
                    ++count;
                }
            }
            return count;
        }();
        if (resident >= config_.max_loaded_cells) {
            if (!evict_candidate()) {
                // The cell is desired but the cap cannot be satisfied without
                // evicting a pinned cell. It is deferred to the next update,
                // not silently dropped from the desired set.
                entry.budget_blocked = true;
                ++counters_.budget_skips;
                continue;
            }
        }

        if (in_flight_.load() >= config_.max_in_flight) {
            entry.budget_blocked = true;
            ++counters_.budget_skips;
            continue;
        }
        const usize estimate =
            entry.size_hint_bytes > 0 ? entry.size_hint_bytes : config_.unknown_cell_estimate_bytes;
        const usize pending_bytes =
            static_cast<usize>(in_flight_.load()) * config_.unknown_cell_estimate_bytes;
        if (estimated_bytes_ + pending_bytes + estimate > config_.memory_budget_bytes) {
            entry.budget_blocked = true;
            ++counters_.budget_skips;
            continue;
        }
        std::string error;
        if (!request_load(cell, &error)) {
            entry.budget_blocked = true;
            ++counters_.budget_skips;
        }
    }

    // A synchronous source produces its result inline; move those results to
    // the deferred queue so the commit pass below can consume them in the same
    // update. Async workers may also have finished, so drain unconditionally.
    drain_results();

    // 5. Pace commits in sequence order under the frame's commit budget.
    //    Deferred results stay queued for the next update.
    const Clock commit_clock;
    commit_ready(scene, false);
    counters_.last_commit_ms = static_cast<f32>(commit_clock.elapsed_milliseconds());
    counters_.max_commit_ms = std::max(counters_.max_commit_ms, counters_.last_commit_ms);

    // 6. Refresh HLOD representation for every tracked cell and drop empty
    //    entries that left the proxy range.
    const i32 max_proxy_radius = max_hlod_radius(active_focuses);
    std::vector<CellCoord> drop;
    for (auto& [cell, entry] : cells_) {
        const i32 distance = nearest_hlod_distance(cell, active_focuses);
        const bool resident = entry.state == CellStreamState::Loaded;
        if (config_.hlod.enabled) {
            if (resident) {
                hlod_.set_full(cell, true);
            } else if (distance <= max_proxy_radius) {
                hlod_.set_full(cell, false);
            } else {
                hlod_.set_none(cell);
            }
        }
        if (!resident && distance > max_proxy_radius && entry.state == CellStreamState::Unloaded &&
            !entry.dirty && owned_entities(cell).empty()) {
            drop.push_back(cell);
        }
    }
    for (const CellCoord& cell : drop) {
        cells_.erase(cell);
    }

    // 7. Deterministic per-cell LOD selection for this frame's focus set. This
    //    is the state the HLOD bridge and the census consume; a missing fine
    //    cell falls back to its coarse representation rather than a hole.
    update_lod(active_focuses);

    if (config_.upload_scheduling && config_.upload_sink) {
        std::vector<UploadPlanItem> upload_plan;
        uploads_.plan(upload_plan);
        for (const UploadPlanItem& item : upload_plan) {
            if (config_.upload_sink(item)) {
                if (generation_completion_enabled()) {
                    // Carry the planned generation into completion: a newer commit for
                    // this cell may have refreshed the pending upload while the sink ran.
                    uploads_.complete(item.key, item.generation);
                } else {
                    uploads_.complete(item.key);
                }
            }
        }
    }

    counters_.last_update_ms = static_cast<f32>(clock.elapsed_milliseconds());
    counters_.max_update_ms = std::max(counters_.max_update_ms, counters_.last_update_ms);
    return stats();
}

void Mosaic::flush(Scene& scene) {
    last_commit_batch_.clear();
    for (;;) {
        {
            std::unique_lock lock(queue_mutex_);
            done_cv_.wait(lock, [this] { return in_flight_ == 0; });
        }
        drain_results();
        advance_commit_sequence();
        if (deferred_.empty()) {
            return;
        }
        commit_ready(scene, true);
        if (deferred_.empty()) {
            return;
        }
        // A result can only remain when its sequence is retired but the
        // retired-set bookkeeping has not advanced yet; loop once more.
        advance_commit_sequence();
        if (!deferred_.empty() && deferred_.front().sequence > next_commit_sequence_) {
            return;
        }
    }
}

StreamingStats Mosaic::poll(Scene& scene) {
    last_commit_batch_.clear();
    drain_results();
    commit_ready(scene, false);
    return stats();
}

StreamingCensus Mosaic::census() const {
    const StreamingStats current = stats();
    StreamingCensus result;
    result.frame = frame_;
    result.loaded = current.loaded_cells;
    result.pending = current.pending_requests;
    result.evicted = last_evicted_;
    result.deferred = current.deferred_cells;
    result.hlod = current.hlod_cells;
    result.lod_full = current.lod_full_cells;
    result.lod_coarse = current.lod_coarse_cells;
    result.lod_group = current.lod_group_cells;
    result.bytes_resident = current.estimated_bytes;
    result.bytes_budget = config_.memory_budget_bytes;
    result.bytes_pending_estimate =
        static_cast<usize>(current.pending_requests) * config_.unknown_cell_estimate_bytes;
    result.last_update_ms = current.last_update_ms;
    result.last_commit_ms = current.last_commit_ms;
    for (const auto& [cell, entry] : cells_) {
        (void)cell;
        if (entry.state == CellStreamState::Failed) {
            ++result.failed;
        }
    }
    return result;
}

CellLod Mosaic::lod_level(const CellCoord& cell) const {
    const auto found = cells_.find(cell);
    return found == cells_.end() ? CellLod::None : found->second.lod;
}

std::vector<CellCoord> Mosaic::deferred_cells() const {
    std::vector<CellCoord> result;
    for (const auto& [cell, entry] : cells_) {
        if (entry.state == CellStreamState::Unloaded && entry.budget_blocked) {
            result.push_back(cell);
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

StreamingStats Mosaic::stats() const {
    StreamingStats result = counters_;

    const UploadSchedulerStats& upload_stats = uploads_.stats();
    result.uploads_pending = upload_stats.pending_items;
    result.uploads_planned = static_cast<u32>(upload_stats.planned);
    result.uploads_deferred_bytes = upload_stats.deferred_bytes;

    for (const auto& [cell, entry] : cells_) {
        (void)cell;
        if (entry.state == CellStreamState::Loaded) {
            ++result.loaded_cells;
        } else if (entry.state == CellStreamState::Loading) {
            ++result.loading_cells;
        } else if (entry.state == CellStreamState::Unloaded && entry.budget_blocked) {
            ++result.deferred_cells;
        }
        switch (entry.lod) {
        case CellLod::Full:
            ++result.lod_full_cells;
            break;
        case CellLod::Coarse:
            ++result.lod_coarse_cells;
            break;
        case CellLod::Group:
            ++result.lod_group_cells;
            break;
        case CellLod::None:
            break;
        }
    }

    {
        std::lock_guard lock(queue_mutex_);
        result.pending_requests = in_flight_;
    }
    result.pending_commits = deferred_.size();
    result.proxy_cells = hlod_.proxy_count();
    result.hlod_cells = result.proxy_cells;
    result.owned_entities = owner_by_entity_.size();
    result.loaded_bytes = loaded_bytes_;
    result.estimated_bytes = estimated_bytes_;
    result.resident_budget_bytes = config_.memory_budget_bytes;
    result.data_layers = layer_active_.size();
    result.always_loaded_cells = always_loaded_cells_.size();
    if (scene_ != nullptr) {
        for (const auto& [entity, cell] : owner_by_entity_) {
            (void)cell;
            if (!scene_->registry().valid(entity)) {
                continue;
            }
            if (scene_->registry().has<HiddenTag>(entity)) {
                ++result.hidden_by_layer;
            } else {
                ++result.active_entities;
            }
        }
    }
    return result;
}

void Mosaic::clear_failures() {
    std::vector<CellCoord> failed;
    for (const auto& [cell, entry] : cells_) {
        if (entry.state == CellStreamState::Failed) {
            failed.push_back(cell);
        }
    }
    for (const CellCoord& cell : failed) {
        cells_.erase(cell);
    }
    for (auto& [cell, entry] : cells_) {
        (void)cell;
        entry.budget_blocked = false;
    }
}

} // namespace whale
