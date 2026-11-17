// Inline definitions for the templated consumer visitor. Included by Relay.h.

#pragma once

namespace whale::relay {

template <typename Visitor>
void ConsumerFrame::for_each(u32 lane_id, StreamId stream_id, EntityWindow window,
                             Visitor&& visitor) const {
    const Subscription* subscription = nullptr;
    for (const Subscription& entry : subscriptions_) {
        if (entry.lane_id == lane_id && entry.stream_id == stream_id) {
            subscription = &entry;
            break;
        }
    }
    if (subscription == nullptr) {
        return;
    }
    const Lane lane = manager_.lane(lane_id);
    if (!lane.is_valid()) {
        return;
    }
    const Stream stream = lane.find_stream(stream_id);
    if (!stream.is_valid()) {
        return;
    }
    const TickIndex pinned = pinned_tick(lane_id).index;
    if (pinned == kInvalidTick) {
        return;
    }
    const TickIndex previous = subscription->previous_pinned;
    const u32 capacity = stream.entity_capacity();
    for (u32 slot = 0; slot < capacity; ++slot) {
        const u32 generation = stream.entity_generation_at(slot);
        if (generation == 0) {
            continue; // this slot was never used
        }
        const bool present_now = stream.entity_present_at(pinned, slot, generation);
        const bool created_now = stream.entity_created_at(pinned, slot, generation);
        const bool released_now = stream.entity_released_at(pinned, slot, generation);
        const u32 version_now = stream.entity_version_at(pinned, slot, generation);
        const u32 version_before =
            previous == kInvalidTick ? 0 : stream.entity_version_at(previous, slot, generation);
        // A present entity with no recorded write at all is Valid but not Dirty.
        const bool dirty = present_now && version_now > version_before;
        switch (window) {
        case EntityWindow::Valid:
            if (present_now) {
                visitor(slot, generation, version_now, pinned);
            }
            break;
        case EntityWindow::Dirty:
            if (dirty) {
                visitor(slot, generation, version_now, pinned);
            }
            break;
        case EntityWindow::Created:
            if (created_now) {
                visitor(slot, generation, version_now, pinned);
            }
            break;
        case EntityWindow::Deleted:
            if (released_now) {
                visitor(slot, generation, 0, pinned);
            }
            break;
        }
    }
}

} // namespace whale::relay
