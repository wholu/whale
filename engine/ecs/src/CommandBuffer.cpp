#include "whale/ecs/CommandBuffer.h"

#include "whale/ecs/Observers.h"

#include <atomic>
#include <thread>
#include <utility>

namespace whale::ecs {

namespace {

// A stable per-program thread fingerprint: the creating thread id is compared
// against this, never a stored platform handle.
std::uint64_t thread_fingerprint() {
    static std::atomic<std::uint64_t> next_fingerprint{1};
    thread_local const std::uint64_t fingerprint = next_fingerprint.fetch_add(1);
    return fingerprint;
}

} // namespace

namespace {

// True when this buffer already carries a pending structural change of `kind`
// for exactly this entity and type. A duplicate request is a no-op: the
// composition only changes at the flush, so the buffer's own pending list is the
// authority on what has already been requested.
bool already_pending(const std::vector<CommandBuffer::Command>& commands, CommandBuffer::Kind kind,
                     EntityHandle entity, TypeId type) {
    for (const CommandBuffer::Command& command : commands) {
        if (command.kind == kind && command.entity == entity && command.type == type) {
            return true;
        }
    }
    return false;
}

} // namespace

CommandBuffer::CommandBuffer(EntityManager& manager, ObserverManager* observers)
    : manager_(manager), observers_(observers), creating_thread_(thread_fingerprint()) {}

bool CommandBuffer::accepts_push() const {
    if (flushing_) {
        return false; // invariant 5: no push while flushing
    }
    return thread_fingerprint() == creating_thread_; // invariant 5: no cross-thread push
}

// Notifies the observer manager at request time, not at apply time: the
// mutation is *requested* the moment it is pushed, which is what the phase's
// observer lock buffers (invariant 5 of the scheduler contract).
void CommandBuffer::notify_observers(ObservedOperation operation, std::span<const TypeId> types,
                                     EntityHandle entity) {
    if (observers_ != nullptr) {
        observers_->notify(operation, types, entity);
    }
}

void CommandBuffer::push_create(std::span<const TypeId> fragments, u32 chunk_memory) {
    if (!accepts_push()) {
        ++rejected_pushes_;
        WHALE_LOG_ERROR("ecs", "command buffer rejected a push during flush or from a foreign thread");
        return;
    }
    Command command;
    command.kind = Kind::CreateEntity;
    command.chunk_memory = chunk_memory;
    command.fragments.assign(fragments.begin(), fragments.end());
    commands_.push_back(std::move(command));
    notify_observers(ObservedOperation::CreateEntity, {}, EntityHandle{});
}

void CommandBuffer::push_destroy(EntityHandle entity) {
    if (!accepts_push()) {
        ++rejected_pushes_;
        WHALE_LOG_ERROR("ecs", "command buffer rejected a push during flush or from a foreign thread");
        return;
    }
    Command command;
    command.kind = Kind::DestroyEntity;
    command.entity = entity;
    commands_.push_back(std::move(command));
    notify_observers(ObservedOperation::DestroyEntity, {}, entity);
}

void CommandBuffer::push_add(EntityHandle entity, TypeId type) {
    if (!accepts_push()) {
        ++rejected_pushes_;
        WHALE_LOG_ERROR("ecs", "command buffer rejected a push during flush or from a foreign thread");
        return;
    }
    // A no-op composition change queues nothing and notifies nothing: the
    // mutation itself is deferred, so the entity's archetype and this buffer's
    // own pending list are the authority on what has already been requested.
    if (manager_.has_fragment(entity, type) ||
        already_pending(commands_, Kind::AddFragment, entity, type)) {
        return;
    }
    Command command;
    command.kind = Kind::AddFragment;
    command.entity = entity;
    command.type = type;
    commands_.push_back(std::move(command));
    // Notify with the parameter, not the moved-from command: `command` only
    // stays readable because TypeId is a u32 today.
    notify_observers(ObservedOperation::AddFragment, {&type, 1}, entity);
}

void CommandBuffer::push_remove(EntityHandle entity, TypeId type) {
    if (!accepts_push()) {
        ++rejected_pushes_;
        WHALE_LOG_ERROR("ecs", "command buffer rejected a push during flush or from a foreign thread");
        return;
    }
    // A no-op removal queues nothing and notifies nothing.
    if (!manager_.has_fragment(entity, type) ||
        already_pending(commands_, Kind::RemoveFragment, entity, type)) {
        return;
    }
    Command command;
    command.kind = Kind::RemoveFragment;
    command.entity = entity;
    command.type = type;
    commands_.push_back(std::move(command));
    notify_observers(ObservedOperation::RemoveFragment, {&type, 1}, entity);
}

void CommandBuffer::execute(Command& command) {
    switch (command.kind) {
    case Kind::CreateEntity: {
        const EntityHandle created = manager_.create_entity(command.fragments, command.chunk_memory);
        (void)created; // the caller's future handle is not part of the command
        break;
    }
    case Kind::DestroyEntity: {
        (void)manager_.destroy_entity(command.entity);
        break;
    }
    case Kind::AddFragment: {
        // A composition change is a storage operation: the payloads move to the
        // matching archetype, the source slot closes, the handle survives. This
        // runs at the flush safe point - or directly when deferral is off.
        (void)manager_.add_fragment(command.entity, command.type);
        break;
    }
    case Kind::RemoveFragment: {
        (void)manager_.remove_fragment(command.entity, command.type);
        break;
    }
    }
    ++last_flush_executed_;
}

bool CommandBuffer::flush(u32 max_iterations) {
    last_flush_executed_ = 0;
    last_flush_aborted_ = 0;
    if (commands_.empty()) {
        return false;
    }
    flushing_ = true;

    u32 iterations = 0;
    while (!commands_.empty() && iterations < max_iterations) {
        ++iterations;
        // Move the pending list out first: commands pushed by a command lambda
        // during this iteration land in the (now empty) buffer and are replayed.
        std::vector<Command> batch;
        batch.swap(commands_);
        for (Command& command : batch) {
            execute(command);
        }
        if (commands_.size() > batch.size()) {
            last_flush_aborted_ = static_cast<u32>(commands_.size() - batch.size());
        }
    }

    flushing_ = false;
    return last_flush_executed_ > 0 || !commands_.empty();
}

std::vector<CommandBuffer::Command> CommandBuffer::take_commands() {
    std::vector<Command> taken;
    taken.swap(commands_);
    return taken;
}

void CommandBuffer::adopt_commands(std::vector<Command> commands) {
    if (flushing_) {
        ++rejected_pushes_;
        WHALE_LOG_ERROR("ecs", "command buffer refused an adopt while flushing");
        return;
    }
    commands_.insert(commands_.end(), std::make_move_iterator(commands.begin()),
                     std::make_move_iterator(commands.end()));
}

void CommandBuffer::append_from(CommandBuffer&& other) {
    if (&other == this) {
        return;
    }
    if (flushing_) {
        ++rejected_pushes_;
        WHALE_LOG_ERROR("ecs", "command buffer refused a merge while flushing");
        return;
    }
    // Move, never copy: a merged buffer keeps exactly one owner thread.
    adopt_commands(other.take_commands());
    other.last_flush_executed_ = 0;
}

std::string CommandBuffer::stream_fingerprint() const {
    std::string out;
    out.reserve(commands_.size() * 24);
    for (const Command& command : commands_) {
        out += std::to_string(static_cast<u32>(command.kind));
        out += ":";
        out += std::to_string(command.entity.index);
        out += ".";
        out += std::to_string(command.entity.serial);
        out += ".";
        out += std::to_string(command.type);
        out += ";";
    }
    return out;
}

} // namespace whale::ecs
