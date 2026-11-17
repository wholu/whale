#include "whale/ecs/Observers.h"

#include "whale/core/Log.h"

#include <algorithm>

namespace whale::ecs {

ObserverManager::CallbackId ObserverManager::add_observer(TypeId type, ObservedOperation operation,
                                                         ObserverCallback callback) {
    const CallbackId id = next_callback_id_++;
    ObserverEntry entry;
    entry.id = id;
    entry.type = type;
    entry.operation = operation;
    entry.callback = std::move(callback);
    observers_.push_back(std::move(entry));
    return id;
}

void ObserverManager::remove_observer(CallbackId id) {
    const auto it = std::find_if(observers_.begin(), observers_.end(),
                                 [id](const ObserverEntry& entry) { return entry.id == id; });
    if (it != observers_.end()) {
        observers_.erase(it);
    }
}

void ObserverManager::deliver_one(const ObserverNotification& notification) {
    const bool additive = notification.operation == ObservedOperation::AddFragment ||
                          notification.operation == ObservedOperation::CreateEntity;
    // A callback may register or remove observers, so the matching set is captured
    // first and each id is looked up again before it runs: iterating observers_
    // while a callback mutates it would invalidate the iterator, and a callback that
    // removes itself must not have its own function object torn down mid-call.
    std::vector<CallbackId> matched;
    for (const ObserverEntry& entry : observers_) {
        if (entry.operation != notification.operation) {
            continue;
        }
        if (additive && entry.type != notification.type) {
            continue; // additive observers are per fragment type
        }
        matched.push_back(entry.id);
    }
    for (const CallbackId id : matched) {
        const auto it = std::find_if(observers_.begin(), observers_.end(),
                                     [id](const ObserverEntry& entry) { return entry.id == id; });
        if (it == observers_.end()) {
            continue; // removed by a callback that already ran
        }
        ObserverCallback callback = it->callback; // the entry may be erased while it runs
        callback(notification);
        ++delivered_count_;
    }
}

void ObserverManager::notify(ObservedOperation operation, std::span<const TypeId> types,
                             EntityHandle entity) {
    bool drain_now = false;
    {
        // The buffer append is serialized (workers push during a parallel
        // phase), but the drain below takes the same mutex, so the lock is
        // released before draining rather than re-entered.
        std::lock_guard<std::mutex> guard(buffer_mutex_);
        const bool entity_wide = operation == ObservedOperation::CreateEntity ||
                                 operation == ObservedOperation::DestroyEntity;
        if (entity_wide) {
            buffer_.push_back(ObserverNotification{operation, kInvalidType, entity});
        } else {
            for (const TypeId type : types) {
                buffer_.push_back(ObserverNotification{operation, type, entity});
            }
        }
        drain_now = !any_lock_alive() && !buffer_.empty();
    }
    if (drain_now) {
        // Safe point: nothing is buffered under a lock, so everything drains now.
        drain_locked(true);
    }
}

void ObserverManager::drain_locked(bool deliver_removals) {
    // Whole drains, callback delivery included, are serialized by drain_mutex_; the
    // buffer itself is only touched under buffer_mutex_, and never while a callback
    // runs. A callback that issues another structural command re-enters this
    // function on the same thread: the recursive mutex lets that through instead of
    // deadlocking (a plain std::mutex reports "resource deadlock would occur" on
    // MSVC and hangs on pthread), and deliver_depth_ makes it a no-op so the loop
    // below delivers the new entries in FIFO order.
    std::lock_guard<std::recursive_mutex> drain_guard(drain_mutex_);
    if (deliver_depth_ != 0) {
        return;
    }
    struct DepthGuard {
        u32& depth;
        ~DepthGuard() { --depth; }
    } depth_guard{deliver_depth_};
    ++deliver_depth_;
    for (;;) {
        std::vector<ObserverNotification> additive;
        std::vector<ObserverNotification> removals;
        {
            std::lock_guard<std::mutex> guard(buffer_mutex_);
            if (buffer_.empty()) {
                break;
            }
            additive.reserve(buffer_.size());
            removals.reserve(buffer_.size());
            for (const ObserverNotification& notification : buffer_) {
                const bool is_additive =
                    notification.operation == ObservedOperation::AddFragment ||
                    notification.operation == ObservedOperation::CreateEntity;
                if (is_additive) {
                    additive.push_back(notification);
                } else {
                    removals.push_back(notification);
                }
            }
            buffer_.clear();
            if (!deliver_removals) {
                // Removals wait for the last lock holder. Putting them back before the
                // additive pass keeps them ahead of anything a callback appends.
                buffer_.swap(removals);
            }
        }
        // Pass 1 delivers every additive entry in buffer order, so per entity
        // Add(T) precedes the Remove(T) it is paired with (spec invariant 9).
        for (const ObserverNotification& notification : additive) {
            deliver_one(notification);
        }
        if (!deliver_removals) {
            break;
        }
        // Pass 2 delivers the removals when the regime allows them.
        for (const ObserverNotification& notification : removals) {
            deliver_one(notification);
        }
        // Loop: a callback may have queued more notifications, which keep FIFO order.
    }
}

ObserverManager::Lock::Lock(ObserverManager& manager) : manager_(manager) {
    ++manager_.lock_count_;
}

ObserverManager::Lock::~Lock() {
    if (released_) {
        return;
    }
    released_ = true;
    --manager_.lock_count_;
    // The last holder drains everything; earlier holders only drain what their
    // regime allows, and Create entries wait for LocksCount == 0.
    const bool last_holder = manager_.lock_count_ == 0;
    manager_.drain_locked(last_holder);
}

} // namespace whale::ecs
