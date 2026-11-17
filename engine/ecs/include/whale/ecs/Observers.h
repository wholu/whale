#pragma once

// ECS observers: composition-change notifications with deterministic ordering.
//
// Add, Remove, Create and Destroy notifications are recorded while a lock is
// alive and delivered at its release (spec invariants 7-10): additive
// notifications queue while a lock is held, Create replays only once every lock
// is gone, per entity Add is delivered before Remove, and delivery is FIFO in
// buffer order.

#include "whale/ecs/Ecs.h"

#include <cstdint>
#include <mutex>
#include <functional>
#include <vector>

namespace whale::ecs {

enum class ObservedOperation : u8 {
    AddFragment = 0,
    RemoveFragment,
    CreateEntity,
    DestroyEntity,
};

struct ObserverNotification {
    ObservedOperation operation = ObservedOperation::AddFragment;
    TypeId type = kInvalidType; // kInvalidType for entity-wide operations
    EntityHandle entity{};
};

using ObserverCallback = std::function<void(const ObserverNotification&)>;

// Registers observers per (type, operation) and plays back the buffered
// notifications in FIFO order. All lock operations are single-threaded by
// contract; the manager does not guard its own state.
//
// Callbacks run with no buffer lock held, so a callback may issue another
// structural command on the CommandBuffer that feeds this manager (push_add,
// push_remove, push_destroy): the command's notification is queued and the drain
// that is already running delivers it next, in FIFO order. A callback may also
// add or remove observers while it runs.
class ObserverManager {
public:
    using CallbackId = std::uint64_t;

    [[nodiscard]] CallbackId add_observer(TypeId type, ObservedOperation operation,
                                          ObserverCallback callback);
    void remove_observer(CallbackId id);

    // Records a notification. While a lock is alive everything is buffered and
    // nothing is delivered; with no lock alive the buffer drains at once.
    void notify(ObservedOperation operation, std::span<const TypeId> types, EntityHandle entity);

    // A scope that holds the buffering regime. Additive notifications queue
    // while it is alive; removals queue too and are delivered at the release of
    // the LAST holder, in buffer order, with Add ahead of Remove per entity.
    class Lock {
    public:
        explicit Lock(ObserverManager& manager);
        ~Lock();

        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;

    private:
        ObserverManager& manager_;
        bool released_ = false;
    };

    [[nodiscard]] u32 live_lock_count() const { return lock_count_; }
    [[nodiscard]] u32 pending_count() const { return static_cast<u32>(buffer_.size()); }
    [[nodiscard]] u32 delivered_count() const { return delivered_count_; }

private:
    friend class Lock;

    struct ObserverEntry {
        CallbackId id = 0;
        TypeId type = kInvalidType;
        ObservedOperation operation = ObservedOperation::AddFragment;
        ObserverCallback callback;
    };

    [[nodiscard]] bool any_lock_alive() const { return lock_count_ > 0; }
    void deliver_one(const ObserverNotification& notification);
    // Drains the buffer in FIFO order, but with all additive entries first so
    // per entity Add precedes Remove.
    void drain_locked(bool deliver_removals);

    std::vector<ObserverEntry> observers_;
    // The buffer is appended from worker threads during a parallel phase, so its
    // mutations are serialized; the observer table itself is registration-time only.
    mutable std::mutex buffer_mutex_;
    std::vector<ObserverNotification> buffer_;
    // Serializes whole drains, callback delivery included. Recursive because an
    // observer callback may issue another structural command, which re-enters
    // notify()/drain_locked() on the same thread; deliver_depth_ turns that
    // same-thread re-entry into a no-op so the outer drain loop delivers the new
    // entries in FIFO order instead of nesting a second delivery.
    std::recursive_mutex drain_mutex_;
    u32 deliver_depth_ = 0;
    std::uint64_t next_callback_id_ = 1;
    u32 lock_count_ = 0;
    u32 delivered_count_ = 0;
};

} // namespace whale::ecs
