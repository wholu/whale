#include "whale/relay/Relay.h"

#include <utility>

namespace whale::relay {

// whale::Array has no erase: drop the front by shifting down and popping.
template <typename T>
void drop_front(Array<T>& values) {
    for (usize index = 1; index < values.size(); ++index) {
        values[index - 1] = values[index];
    }
    values.pop_back();
}

namespace {

// Gate-on diagnostics: the shared counter snapshots the shape of the free
// structure most recently mutated under the gate (per-stream here).
void note_relay_free_shape(const Array<u32>& free_slots) {
    if (free_slots.empty()) {
        slot_reuse::note_free_shape(0, slot_reuse::kNoFreeIndex, slot_reuse::kNoFreeIndex,
                                    slot_reuse::kNoFreeIndex);
        return;
    }
    u32 lowest = free_slots.front();
    u32 highest = lowest;
    for (const u32 slot : free_slots) {
        if (slot < lowest) {
            lowest = slot;
        }
        if (slot > highest) {
            highest = slot;
        }
    }
    slot_reuse::note_free_shape(static_cast<u32>(free_slots.size()), lowest, highest,
                                free_slots.back());
}

} // namespace

// ---------------------------------------------------------------------------
// Shared state
// ---------------------------------------------------------------------------

// The stream's records and closed ticks live here, behind a shared_ptr so a
// move-only handle can keep them alive past the manager. `lane` is raw and
// only used while `lane->alive`, which is what lets release() work at
// teardown while create/set_component refuse to.
struct StreamShared : std::enable_shared_from_this<StreamShared> {
    struct Record {
        TickIndex created = kInvalidTick;
        TickIndex released = kInvalidTick;
        u32 generation = 0;
        // Set once the released slot has been handed to the free list, so a
        // later reclaim pass does not queue it twice.
        bool recycled = false;
    };

    StreamId id = kInvalidStream;
    LaneState* lane = nullptr;
    Array<Record> records;
    Array<u32> free_slots;
    Array<u32> slot_version;
    Array<ClosedTick> closed;
    TickIndex floor = 0;
    bool created_in_open = false;
    // Set by reserve() so a stream created during this open tick still takes
    // part in the close about to happen (the subscribe/reserve distinction).
    bool reserved_for_open = false;

    [[nodiscard]] std::shared_ptr<StreamShared> owner_shared() { return shared_from_this(); }

    [[nodiscard]] TickIndex oldest() const {
        return closed.empty() ? kInvalidTick : closed.front().tick.index;
    }
    [[nodiscard]] TickIndex newest() const {
        return closed.empty() ? kInvalidTick : closed.back().tick.index;
    }
    [[nodiscard]] const Record* record(u32 slot, u32 generation) const {
        if (slot >= records.size() || records[slot].generation != generation) {
            return nullptr;
        }
        return &records[slot];
    }
};

struct LaneState {
    struct Consumer {
        u32 id = kInvalidLane;
        TickIndex floor = 0;
    };

    struct Open {
        TickIndex index = kInvalidTick;
        TickTime time = 0.0;
        bool active = false;
        Array<std::pair<StreamId, ComponentDelta>> writes;
        Array<StreamShared*> participating;
    };

    u32 lane_id = kInvalidLane;
    bool used = false;
    bool alive = true;
    Array<std::shared_ptr<StreamShared>> streams;
    Open open;
    TickIndex closed_count = 0;
    bool fused = false;
    bool warned_fused = false;
    Array<Consumer> consumers;
    u32 next_consumer = 1;
};

struct RelayManager::Impl {
    // Presized once, so a Lane reference stays valid for the manager's life.
    Array<LaneState> lanes;
    u32 used_lanes = 0;
};

// ---------------------------------------------------------------------------
// EntityHandle
// ---------------------------------------------------------------------------

EntityHandle::EntityHandle(std::shared_ptr<StreamShared> stream, u32 slot, u32 generation)
    : stream_(std::move(stream)), slot_(slot), generation_(generation) {}

EntityHandle::EntityHandle(EntityHandle&& other) noexcept
    : stream_(std::move(other.stream_)), slot_(other.slot_), generation_(other.generation_) {
    other.slot_ = kInvalidSlot;
    other.generation_ = 0;
}

EntityHandle& EntityHandle::operator=(EntityHandle&& other) noexcept {
    if (this != &other) {
        release();
        stream_ = std::move(other.stream_);
        slot_ = other.slot_;
        generation_ = other.generation_;
        other.slot_ = kInvalidSlot;
        other.generation_ = 0;
    }
    return *this;
}

EntityHandle::~EntityHandle() {
    // Do not release on destruction: the handle owns the entity, and the
    // consumer decides when it goes away. A dropped handle leaks the entity
    // until teardown, which the manager reclaims.
}

bool EntityHandle::is_valid() const {
    return stream_ != nullptr && slot_ != kInvalidSlot &&
           stream_->record(slot_, generation_) != nullptr;
}

void EntityHandle::release() {
    if (stream_ == nullptr || slot_ == kInvalidSlot) {
        return;
    }
    // Producer-independent: the record lives in the shared state, so this
    // works with no open tick and after the manager is gone.
    StreamShared::Record* record = nullptr;
    if (slot_ < stream_->records.size() && stream_->records[slot_].generation == generation_) {
        record = &stream_->records[slot_];
    }
    if (record != nullptr && record->released == kInvalidTick) {
        // The Deleted window fires on the tick after the release: the open
        // tick when one is running, otherwise the next produced tick.
        record->released = stream_->lane != nullptr && stream_->lane->alive &&
                                   stream_->lane->open.active
                               ? stream_->lane->open.index
                               : stream_->newest() + 1;
    }
    slot_ = kInvalidSlot;
    generation_ = 0;
    stream_.reset();
}

// ---------------------------------------------------------------------------
// Stream
// ---------------------------------------------------------------------------

Stream::Stream(StreamId id, StreamShared* shared) : id_(id), shared_(shared) {}

EntityHandle Stream::create_entity() {
    if (shared_ == nullptr || shared_->lane == nullptr || !shared_->lane->alive ||
        !shared_->lane->open.active) {
        WHALE_LOG_ERROR("relay", "create_entity refused: no open tick on lane {}",
                      static_cast<u64>(shared_ != nullptr && shared_->lane != nullptr
                                           ? shared_->lane->lane_id
                                           : kInvalidLane));
        return {};
    }
    u32 slot = kInvalidSlot;
    u32 generation = 1;
    if (!shared_->free_slots.empty()) {
        if (slot_reuse::lowest_free_index_first()) {
            // StateStream rule,: recycle the LOWEST free slot,
            // regardless of the order in which retired slots were queued.
            usize lowest = 0;
            for (usize i = 1; i < shared_->free_slots.size(); ++i) {
                if (shared_->free_slots[i] < shared_->free_slots[lowest]) {
                    lowest = i;
                }
            }
            slot = shared_->free_slots[lowest];
            slot_reuse::note_reuse(slot, slot); // lowest by construction
            // Array has no erase: move the last queued slot into the hole.
            shared_->free_slots[lowest] = shared_->free_slots.back();
            shared_->free_slots.pop_back();
            note_relay_free_shape(shared_->free_slots);
        } else {
            slot = shared_->free_slots.back(); // v1 LIFO, byte-identical when off
            shared_->free_slots.pop_back();
        }
        generation = shared_->records[slot].generation + 1; // stale handles must not match
    } else {
        slot = static_cast<u32>(shared_->records.size());
        StreamShared::Record record;
        record.generation = generation;
        shared_->records.push_back(record);
        shared_->slot_version.push_back(0);
    }
    shared_->records[slot].generation = generation;
    shared_->records[slot].created = shared_->lane->open.index;
    shared_->records[slot].released = kInvalidTick;
    shared_->slot_version[slot] = 0;
    return EntityHandle(shared_->owner_shared(), slot, generation);
}

bool Stream::release_entity(EntityHandle handle) {
    if (!handle.is_valid()) {
        return false;
    }
    handle.release();
    return true;
}

bool Stream::set_component(const EntityHandle& handle, TypeId type, const void* data, u32 bytes) {
    if (shared_ == nullptr || shared_->lane == nullptr || !shared_->lane->alive ||
        !shared_->lane->open.active) {
        WHALE_LOG_ERROR("relay", "set_component refused: no open tick");
        return false;
    }
    if (bytes > kMaxComponentBytes) {
        WHALE_LOG_ERROR("relay", "set_component refused: {} bytes over the {} cap", bytes,
                      static_cast<u64>(kMaxComponentBytes));
        return false;
    }
    const u32 slot = handle.slot();
    const u32 generation = handle.generation();
    const StreamShared::Record* record = shared_->record(slot, generation);
    if (record == nullptr || !handle.is_valid()) {
        WHALE_LOG_ERROR("relay", "set_component refused: stale or foreign handle (slot {}, gen {})",
                      static_cast<u64>(slot), static_cast<u64>(generation));
        return false;
    }

    ComponentDelta delta;
    delta.type = type;
    delta.slot = slot;
    delta.generation = generation;
    shared_->slot_version[slot] += 1;
    delta.version = shared_->slot_version[slot];
    delta.payload.resize(bytes);
    if (bytes > 0 && data != nullptr) {
        std::memcpy(delta.payload.data(), data, bytes);
    }
    shared_->lane->open.writes.push_back({shared_->id, std::move(delta)});
    return true;
}

const ClosedTick* Stream::tick_at(TickIndex index) const {
    if (shared_ == nullptr) {
        return nullptr;
    }
    // Ticks are appended in ascending index order; walk down from the newest.
    for (usize position = shared_->closed.size(); position > 0; --position) {
        const ClosedTick& tick = shared_->closed[position - 1];
        if (tick.tick.index == index) {
            return &tick;
        }
        if (tick.tick.index < index) {
            break;
        }
    }
    return nullptr;
}

TickIndex Stream::oldest_retained() const {
    return shared_ == nullptr ? kInvalidTick : shared_->oldest();
}

TickIndex Stream::newest_retained() const {
    return shared_ == nullptr ? kInvalidTick : shared_->newest();
}

u32 Stream::retained_count() const {
    return shared_ == nullptr ? 0 : static_cast<u32>(shared_->closed.size());
}

bool Stream::component_at(TickIndex index, u32 slot, u32 generation, TypeId type, const u8*& data,
                          u32& bytes) const {
    if (shared_ == nullptr || shared_->record(slot, generation) == nullptr) {
        return false;
    }
    for (usize position = shared_->closed.size(); position > 0; --position) {
        const ClosedTick& tick = shared_->closed[position - 1];
        if (tick.tick.index > index) {
            continue;
        }
        // Newest write first, so the first match is the value at `index`.
        for (usize delta_index = tick.deltas.size(); delta_index > 0; --delta_index) {
            const ComponentDelta& delta = tick.deltas[delta_index - 1];
            if (delta.slot == slot && delta.generation == generation && delta.type == type) {
                data = delta.payload.data();
                bytes = static_cast<u32>(delta.payload.size());
                return true;
            }
        }
        // The newest tick at or below the index did not write this component:
        // the value comes from an older tick, so keep walking down.
    }
    return false;
}

u32 Stream::entity_capacity() const {
    return shared_ == nullptr ? 0 : static_cast<u32>(shared_->records.size());
}

u32 Stream::entity_generation_at(u32 slot) const {
    if (shared_ == nullptr || slot >= shared_->records.size()) {
        return 0;
    }
    return shared_->records[slot].generation;
}

bool Stream::entity_present_at(TickIndex index, u32 slot, u32 generation) const {
    const StreamShared::Record* record = shared_->record(slot, generation);
    if (record == nullptr) {
        return false;
    }
    return record->created <= index && (record->released == kInvalidTick || record->released > index);
}

bool Stream::entity_created_at(TickIndex index, u32 slot, u32 generation) const {
    const StreamShared::Record* record = shared_->record(slot, generation);
    return record != nullptr && record->created == index;
}

bool Stream::entity_released_at(TickIndex index, u32 slot, u32 generation) const {
    const StreamShared::Record* record = shared_->record(slot, generation);
    return record != nullptr && record->released == index && record->released != kInvalidTick;
}

u32 Stream::entity_version_at(TickIndex index, u32 slot, u32 generation) const {
    const StreamShared::Record* record = shared_->record(slot, generation);
    if (record == nullptr) {
        return 0;
    }
    u32 version = 0;
    for (const ClosedTick& tick : shared_->closed) {
        if (tick.tick.index > index) {
            break;
        }
        for (const ComponentDelta& delta : tick.deltas) {
            if (delta.slot == slot && delta.generation == generation) {
                version = delta.version;
            }
        }
    }
    return version;
}

void Stream::set_retained_floor(TickIndex floor) {
    if (shared_ != nullptr && floor > shared_->floor) {
        shared_->floor = floor;
    }
}

// ---------------------------------------------------------------------------
// Lane
// ---------------------------------------------------------------------------

Lane::Lane(u32 lane_id, LaneState* state) : lane_id_(lane_id), state_(state) {}

Stream Lane::stream(StreamId stream_id) {
    if (state_ == nullptr) {
        return {};
    }
    for (const std::shared_ptr<StreamShared>& entry : state_->streams) {
        if (entry->id == stream_id) {
            return Stream(stream_id, entry.get());
        }
    }
    if (state_->streams.size() >= kMaxStreamsPerLane) {
        WHALE_LOG_ERROR("relay", "lane {} is full ({} streams)", static_cast<u64>(state_->lane_id),
                      static_cast<u64>(kMaxStreamsPerLane));
        return {};
    }
    auto shared = std::make_shared<StreamShared>();
    shared->id = stream_id;
    shared->lane = state_;
    if (state_->open.active) {
        shared->created_in_open = true;
    }
    StreamShared* raw = shared.get();
    state_->streams.push_back(std::move(shared));
    return Stream(stream_id, raw);
}

Stream Lane::find_stream(StreamId stream_id) const {
    if (state_ == nullptr) {
        return {};
    }
    for (const std::shared_ptr<StreamShared>& entry : state_->streams) {
        if (entry->id == stream_id) {
            return Stream(stream_id, entry.get());
        }
    }
    return {};
}

u32 Lane::stream_count() const {
    return state_ == nullptr ? 0 : static_cast<u32>(state_->streams.size());
}

void Lane::begin_tick() {
    if (state_ == nullptr) {
        return;
    }
    state_->open.writes.clear();
    state_->open.participating.clear();
    state_->open.index = state_->closed_count + 1;
    state_->open.active = true;
}

bool Lane::end_tick(TickTime time, bool force) {
    if (state_ == nullptr || !state_->open.active) {
        WHALE_LOG_ERROR("relay", "end_tick refused: lane {} has no open tick",
                      static_cast<u64>(state_ != nullptr ? state_->lane_id : kInvalidLane));
        return false;
    }
    if (!force && state_->closed_count >= kMaxRetainedTicks) {
        // Fuse: keep writing into the open tick so memory stays bounded while
        // a consumer is stalled. One warning per lane.
        if (!state_->warned_fused) {
            state_->warned_fused = true;
            WHALE_LOG_WARN("relay", "lane {} fused past {} retained ticks", state_->lane_id,
                         static_cast<u64>(kMaxRetainedTicks));
        }
        state_->fused = true;
        return false;
    }

    const TickIndex index = state_->open.index;
    // Every stream on the lane closes a tick. A stream that was created during
    // this open tick without a reservation waits for the next close, which is
    // the subscribe/reserve distinction.
    for (const std::shared_ptr<StreamShared>& stream : state_->streams) {
        if (stream->created_in_open && !stream->reserved_for_open) {
            continue;
        }
        ClosedTick closed;
        closed.tick.time = time;
        closed.tick.index = index;
        for (const auto& write : state_->open.writes) {
            if (write.first == stream->id) {
                closed.deltas.push_back(write.second);
            }
        }
        stream->closed.push_back(std::move(closed));
        while (stream->closed.size() > kMaxRetainedTicks) {
            drop_front(stream->closed);
        }
        stream->created_in_open = false;
        stream->reserved_for_open = false;
    }
    state_->closed_count += 1;
    state_->open.active = false;
    state_->open.writes.clear();
    state_->fused = false;
    retire_below(oldest_consumer_floor());
    return true;
}

bool Lane::is_open() const {
    return state_ != nullptr && state_->open.active;
}

TickIndex Lane::open_index() const {
    return state_ == nullptr ? kInvalidTick : state_->open.index;
}

bool Lane::fused() const {
    return state_ != nullptr && state_->fused;
}

u32 Lane::add_consumer(TickIndex floor) {
    if (state_ == nullptr || state_->consumers.size() >= kMaxConsumersPerLane) {
        WHALE_LOG_ERROR("relay", "lane {} cannot register another consumer",
                      static_cast<u64>(state_ != nullptr ? state_->lane_id : kInvalidLane));
        return kInvalidLane;
    }
    LaneState::Consumer consumer;
    consumer.id = state_->next_consumer++;
    consumer.floor = floor;
    state_->consumers.push_back(consumer);
    return consumer.id;
}

bool Lane::remove_consumer(u32 consumer_id) {
    if (state_ == nullptr) {
        return false;
    }
    for (usize index = 0; index < state_->consumers.size(); ++index) {
        if (state_->consumers[index].id == consumer_id) {
            for (usize shift = index + 1; shift < state_->consumers.size(); ++shift) {
                state_->consumers[shift - 1] = state_->consumers[shift];
            }
            state_->consumers.pop_back();
            retire_below(oldest_consumer_floor());
            return true;
        }
    }
    return false;
}

bool Lane::set_consumer_floor(u32 consumer_id, TickIndex floor) {
    if (state_ == nullptr) {
        return false;
    }
    for (LaneState::Consumer& consumer : state_->consumers) {
        if (consumer.id == consumer_id) {
            consumer.floor = floor;
            retire_below(oldest_consumer_floor());
            return true;
        }
    }
    return false;
}

TickIndex Lane::oldest_consumer_floor() const {
    if (state_ == nullptr || state_->consumers.empty()) {
        return 0; // no live consumer: nothing is ever reclaimed
    }
    TickIndex oldest = kInvalidTick;
    for (const LaneState::Consumer& consumer : state_->consumers) {
        if (consumer.floor < oldest) {
            oldest = consumer.floor;
        }
    }
    return oldest == kInvalidTick ? 0 : oldest;
}

u32 Lane::consumer_count() const {
    return state_ == nullptr ? 0 : static_cast<u32>(state_->consumers.size());
}

// Reclaim is below the consumer floor: ticks older than what any live consumer
// still retains are freed, and a released record whose release tick fell out
// of the window hands its slot back for recycling.
void Lane::retire_below(TickIndex floor) {
    if (state_ == nullptr) {
        return;
    }
    for (const std::shared_ptr<StreamShared>& stream : state_->streams) {
        while (!stream->closed.empty() && stream->closed.front().tick.index < floor) {
            drop_front(stream->closed);
        }
        bool queued = false;
        for (usize slot = 0; slot < stream->records.size(); ++slot) {
            StreamShared::Record& record = stream->records[slot];
            if (record.generation != 0 && record.released != kInvalidTick &&
                !record.recycled && record.released < floor) {
                record.recycled = true;
                stream->free_slots.push_back(static_cast<u32>(slot));
                queued = true;
            }
        }
        // The delayed-recycle tick above is unchanged; only the diagnostic
        // shape snapshot is new, and only while the gate is on.
        if (queued && slot_reuse::lowest_free_index_first()) {
            note_relay_free_shape(stream->free_slots);
        }
        stream->floor = floor;
    }
}

// ---------------------------------------------------------------------------
// RelayManager
// ---------------------------------------------------------------------------

RelayManager::RelayManager() : impl_(std::make_unique<Impl>()) {
    // resize, not reserve: the table must hold kMaxLanes real lanes so it never
    // reallocates later and lane identity stays stable.
    impl_->lanes.resize(kMaxLanes);
    for (u32 lane_id = 0; lane_id < kMaxLanes; ++lane_id) {
        impl_->lanes[lane_id].lane_id = lane_id;
    }
}

RelayManager::~RelayManager() {
    // The presized lanes die with the manager; handles keep their stream
    // records alive and release without a lane.
    for (LaneState& lane : impl_->lanes) {
        lane.alive = false;
    }
}

RelayManager::RelayManager(RelayManager&&) noexcept = default;
RelayManager& RelayManager::operator=(RelayManager&&) noexcept = default;

Lane RelayManager::lane(u32 lane_id) {
    LaneState* state = nullptr;
    if (lane_id < kMaxLanes) {
        if (!impl_->lanes[lane_id].used) {
            impl_->lanes[lane_id].used = true;
            impl_->lanes[lane_id].alive = true;
            ++impl_->used_lanes;
        }
        state = &impl_->lanes[lane_id];
    }
    return Lane(lane_id < kMaxLanes ? lane_id : kInvalidLane, state);
}

u32 RelayManager::lane_count() const {
    return impl_->used_lanes;
}

Stream RelayManager::subscribe(u32 lane_id, StreamId stream_id) {
    return lane(lane_id).stream(stream_id);
}

Stream RelayManager::reserve(u32 lane_id, StreamId stream_id) {
    Lane lane = this->lane(lane_id);
    Stream stream = lane.stream(stream_id);
    if (stream.is_valid() && lane.is_open()) {
        // Produced at the close that is already running.
        if (StreamShared* shared = stream.shared(); shared != nullptr) {
            shared->reserved_for_open = true;
        }
    }
    return stream;
}

// ---------------------------------------------------------------------------
// ConsumerFrame
// ---------------------------------------------------------------------------

void ConsumerFrame::subscribe(u32 lane_id, StreamId stream_id) {
    if (lane_id == kInvalidLane || stream_id == kInvalidStream) {
        return;
    }
    for (const Subscription& entry : subscriptions_) {
        if (entry.lane_id == lane_id && entry.stream_id == stream_id) {
            return; // idempotent
        }
    }
    // Creating the stream is the consumer-side act; nothing is produced for an
    // unread stream.
    (void)manager_.subscribe(lane_id, stream_id);
    const u32 consumer_id = manager_.lane(lane_id).add_consumer();
    Subscription subscription;
    subscription.lane_id = lane_id;
    subscription.stream_id = stream_id;
    subscription.consumer_id = consumer_id;
    subscriptions_.push_back(subscription);
}

void ConsumerFrame::reserve(u32 lane_id, StreamId stream_id) {
    if (lane_id == kInvalidLane || stream_id == kInvalidStream) {
        return;
    }
    bool exists = false;
    for (Subscription& entry : subscriptions_) {
        if (entry.lane_id == lane_id && entry.stream_id == stream_id) {
            entry.reserved = true;
            exists = true;
            break;
        }
    }
    if (!exists) {
        subscribe(lane_id, stream_id);
        for (Subscription& entry : subscriptions_) {
            if (entry.lane_id == lane_id && entry.stream_id == stream_id) {
                entry.reserved = true;
                break;
            }
        }
    }
    (void)manager_.reserve(lane_id, stream_id);
}

void ConsumerFrame::unsubscribe(u32 lane_id, StreamId stream_id) {
    for (usize index = 0; index < subscriptions_.size(); ++index) {
        if (subscriptions_[index].lane_id == lane_id &&
            subscriptions_[index].stream_id == stream_id) {
            manager_.lane(lane_id).remove_consumer(subscriptions_[index].consumer_id);
            for (usize shift = index + 1; shift < subscriptions_.size(); ++shift) {
                subscriptions_[shift - 1] = subscriptions_[shift];
            }
            subscriptions_.pop_back();
            return;
        }
    }
}

void ConsumerFrame::begin_frame() {
    pinned_.clear();
    for (const Subscription& entry : subscriptions_) {
        const Lane lane = manager_.lane(entry.lane_id);
        const Stream stream = lane.find_stream(entry.stream_id);
        Tick tick;
        if (stream.is_valid()) {
            const TickIndex newest = stream.newest_retained();
            tick.index = newest;
            tick.time = newest == kInvalidTick ? 0.0 : stream.tick_at(newest)->tick.time;
        }
        pinned_.push_back(tick);
    }
}

void ConsumerFrame::end_frame() {
    const usize pinned_count = pinned_.size();
    for (usize index = 0; index < subscriptions_.size() && index < pinned_count; ++index) {
        Subscription& entry = subscriptions_[index];
        const TickIndex pinned = pinned_[index].index;
        manager_.lane(entry.lane_id).set_consumer_floor(entry.consumer_id, pinned);
        entry.previous_pinned = pinned;
    }
}

Tick ConsumerFrame::pinned_tick(u32 lane_id) const {
    for (usize index = 0; index < subscriptions_.size() && index < pinned_.size(); ++index) {
        if (subscriptions_[index].lane_id == lane_id) {
            return pinned_[index];
        }
    }
    return Tick{};
}

Tick ConsumerFrame::target() const {
    // The slowest lane read: the oldest pinned time across subscriptions.
    Tick oldest{};
    bool any = false;
    for (const Tick& tick : pinned_) {
        if (tick.index == kInvalidTick) {
            continue;
        }
        if (!any || tick.time < oldest.time) {
            oldest = tick;
            any = true;
        }
    }
    return oldest;
}

} // namespace whale::relay
