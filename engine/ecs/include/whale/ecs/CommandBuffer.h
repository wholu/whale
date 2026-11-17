#pragma once

// ECS command buffer: deferred structural mutations with a flush budget.
//
// While processors execute, or off the game thread, structural change is not
// applied directly: commands are pushed here and flushed at a safe point. The
// flush repeats while commands pushed during a flush keep the buffer non-empty,
// up to a caller-chosen iteration budget (spec invariants 4-6).

#include "whale/ecs/Ecs.h"
#include "whale/ecs/Observers.h"

#include <cstdint>
#include <vector>

namespace whale::ecs {

class ObserverManager;

class CommandBuffer {
public:
    enum class Kind : u8 {
        CreateEntity = 0,
        DestroyEntity,
        AddFragment,
        RemoveFragment,
    };

    struct Command {
        Kind kind = Kind::CreateEntity;
        EntityHandle entity{};
        TypeId type = kInvalidType;
        u32 chunk_memory = 0;
        std::vector<TypeId> fragments;
    };

    // Owning thread is captured at construction and fixed for the lifetime.
    CommandBuffer(EntityManager& manager, ObserverManager* observers = nullptr);

    // Records a command. Ignored (with a logged error) while this buffer is
    // flushing, and when called from any other thread than the creating one.
    // Notifies the observer manager at request time, not at apply time.
    void notify_observers(ObservedOperation operation, std::span<const TypeId> types,
                          EntityHandle entity);

    void push_create(std::span<const TypeId> fragments, u32 chunk_memory = 0);
    void push_destroy(EntityHandle entity);
    void push_add(EntityHandle entity, TypeId type);
    void push_remove(EntityHandle entity, TypeId type);

    // Moves another buffer's commands into this one. Used by the phase
    // scheduler's merge, which walks the per-worker buffers in job order on the
    // game thread: the move is not a push, so the creating-thread gate does not
    // apply, but pushing while flushing still is.
    void append_from(CommandBuffer&& other);

    // Moves the pending commands out and adopts another buffer's. The pair is how the
    // phase scheduler collects a worker's commands: the worker fills its own buffer
    // (created on that worker), takes the commands out, and the game thread adopts
    // them in job order. Neither operation is a push, so the creating-thread gate does
    // not apply to them.
    [[nodiscard]] std::vector<Command> take_commands();
    void adopt_commands(std::vector<Command> commands);

    // A deterministic fingerprint of the pending stream - kind, entity handle
    // and fragment type per command - so a test can prove two runs produced the
    // same stream, not merely the same count.
    [[nodiscard]] std::string stream_fingerprint() const;

    // Executes the accumulated commands; repeats while newly pushed commands
    // keep the buffer non-empty, up to max_iterations. Returns whether any
    // command ran; anything pushed by the last iteration stays pending.
    bool flush(u32 max_iterations = 0xFFFFFFFFu);

    [[nodiscard]] u32 pending_count() const { return static_cast<u32>(commands_.size()); }
    [[nodiscard]] bool is_flushing() const { return flushing_; }
    [[nodiscard]] u32 last_flush_executed() const { return last_flush_executed_; }
    [[nodiscard]] u32 last_flush_aborted() const { return last_flush_aborted_; }
    [[nodiscard]] u32 rejected_pushes() const { return rejected_pushes_; }

private:
    [[nodiscard]] bool accepts_push() const;
    void execute(Command& command);

    std::vector<Command> commands_;
    EntityManager& manager_;
    ObserverManager* observers_;
    std::uint64_t creating_thread_ = 0;
    bool flushing_ = false;
    u32 last_flush_executed_ = 0;
    u32 last_flush_aborted_ = 0;
    u32 rejected_pushes_ = 0;
};

} // namespace whale::ecs
