#include "whale/scripting/gameplay/GameplayRuntime.h"

// was; the retired-id
// pattern below was for this runtime.

#include "whale/core/Log.h"
#include "whale/scripting/gameplay/GameplayBindings.h"
#include "whale/scripting/gameplay/GameplayTypes.h"

// Generated C ABI mirrors and accessors. The header is produced in the build
// tree by whale_gameplay_dump + whale_bindgen; this translation unit is compiled
// only after that custom command has run.
#include "GameplayBindings.g.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <string>
#include <utility>

namespace whale::gameplay {
namespace {

constexpr int kErrorCapacity = 2048;

[[nodiscard]] const char* status_description(std::int32_t status) noexcept {
    switch (status) {
    case WHALE_SCRIPT_OK:
        return "ok";
    case WHALE_SCRIPT_INVALID_ARGUMENT:
        return "invalid argument";
    case WHALE_SCRIPT_NOT_FOUND:
        return "not found";
    case WHALE_SCRIPT_WRONG_TYPE:
        return "wrong type";
    case WHALE_SCRIPT_STALE_HANDLE:
        return "stale handle";
    case WHALE_SCRIPT_NOT_READY:
        return "not ready";
    case WHALE_SCRIPT_SCRIPT_ERROR:
        return "script error";
    case WHALE_SCRIPT_ABI_MISMATCH:
        return "ABI mismatch";
    case WHALE_SCRIPT_OUT_OF_MEMORY:
        return "out of memory";
    case WHALE_SCRIPT_UNLOAD_PENDING:
        return "unload pending";
    default:
        return "unknown scripting error";
    }
}

const std::string kEmptyString;

} // namespace

GameplayRuntime::GameplayRuntime(Scene& scene) : scene_(scene), watcher_() {}

GameplayRuntime::~GameplayRuntime() {
    release_runtime();
}

void GameplayRuntime::release_runtime() {
    if (host_ == nullptr) {
        return; // Idempotent: the host is gone, so no managed call is possible.
    }

    // Retry ids left pending by earlier frames while the host is still alive.
    retry_retired_generations();

    // Collect every id before touching a slot: retiring can call back into the
    // runtime and must never happen while iterating or altering slots.
    std::vector<std::int32_t> generations;
    generations.reserve(slots_.size() * 2);
    for (Slot& slot : slots_) {
        if (slot.pending_generation >= 0) {
            generations.push_back(slot.pending_generation);
        }
        if (slot.active_generation >= 0) {
            generations.push_back(slot.active_generation);
        }
        slot.pending_generation = -1;
        slot.active_generation = -1;
        slot.pending_version.clear();
        slot.active_version.clear();
    }
    retire_generations(std::move(generations));
    slots_.clear();
    // A retirement created during teardown gets one more retry before the host
    // is destroyed.
    retry_retired_generations();

    if (!retired_.empty()) {
        // These ids stay reserved (never dispatched, never recycled). Without a
        // host there is no later frame to retry them, so report the count.
        WHALE_LOG_WARN("gameplay", "{} script generation(s) still pending unload at teardown", retired_.size());
    }

    whale_script_host_destroy(host_);
    host_ = nullptr;
}

bool GameplayRuntime::initialize(const GameplayRuntimeConfig& config, std::string& error) {
    if (host_ != nullptr) {
        error = "gameplay runtime is already initialized";
        return false;
    }
    if (config.bootstrap_assembly.empty()) {
        error = "gameplay runtime config is missing bootstrap_assembly";
        return false;
    }

    std::filesystem::path runtime_config = config.runtime_config;
    if (runtime_config.empty()) {
        runtime_config = config.bootstrap_assembly;
        runtime_config.replace_extension(".runtimeconfig.json");
    }

    WhaleScriptHostConfig host_config{};
    host_config.struct_size = sizeof(host_config);
    host_config.abi_version = WHALE_SCRIPT_API_VERSION;
    const std::string runtime_config_utf8 = runtime_config.string();
    host_config.runtime_config_path = runtime_config_utf8.c_str();

    host_ = whale_script_host_create(&host_config);
    if (host_ == nullptr) {
        char message[kErrorCapacity] = {};
        (void)whale_script_last_error(message, sizeof(message));
        error = std::format("failed to create scripting host: {}", message);
        return false;
    }

    const std::string bootstrap_utf8 = config.bootstrap_assembly.string();
    const std::int32_t status =
        whale_script_host_load_gameplay(host_, bootstrap_utf8.c_str(),
                                      "Whale.Gameplay.GameplayBootstrap, Whale.Gameplay", "Initialize",
                                      &exports_);
    if (status != WHALE_SCRIPT_OK) {
        char message[kErrorCapacity] = {};
        (void)whale_script_last_error(message, sizeof(message));
        error = std::format("failed to load gameplay bootstrap ({}): {}", status_description(status), message);
        whale_script_host_destroy(host_);
        host_ = nullptr;
        return false;
    }

    script_assembly_ = config.script_assembly;
    script_type_ = config.script_type;
    watch_script_ = config.watch_script;
    watcher_ = asset::FileWatcher(asset::FileWatcherConfig{config.hash_every_poll});
    if (watch_script_ && !script_assembly_.empty()) {
        watcher_.watch(script_assembly_);
    }

    // A fresh host cannot confirm generations retired under a previous one.
    // Normally retired_ is already empty; this only matters after an explicit
    // release_runtime() followed by re-initialize().
    retired_.clear();

    WHALE_LOG_INFO("gameplay", "runtime initialized (bootstrap: '{}')", config.bootstrap_assembly.string());
    return true;
}

bool GameplayRuntime::attach(Entity entity, std::string& error) {
    const Registry& registry = scene_.registry();
    if (!registry.valid(entity)) {
        error = "attach requires a live entity";
        return false;
    }
    if (registry.try_get<TransformComponent>(entity) == nullptr) {
        error = "attach requires TransformComponent";
        return false;
    }

    for (Slot& slot : slots_) {
        if (slot.entity == entity) {
            // Re-attaching the same entity is a no-op: its active generation
            // already owns a behaviour and duplicating OnCreate would leak a
            // second instance into the same collectible generation.
            return true;
        }
    }

    // Reuse a detached placeholder created by load_script() before attach().
    // Work by index so a retire hook that re-enters the runtime cannot leave a
    // dangling Slot& behind.
    usize target_index = slots_.size();
    for (usize index = 0; index < slots_.size(); ++index) {
        if (slots_[index].entity == kInvalidEntity) {
            target_index = index;
            break;
        }
    }
    if (target_index == slots_.size()) {
        slots_.push_back(Slot{});
        target_index = slots_.size() - 1;
    }
    const bool adopted_placeholder = slots_[target_index].entity == kInvalidEntity;
    slots_[target_index].entity = entity;

    if (adopted_placeholder && slots_[target_index].active_generation >= 0) {
        // load_script() ran before any entity was bound. Reuse that generation
        // (it never had a behaviour) instead of loading the assembly again.
        if (!create_behavior(slots_[target_index].active_generation, entity, error)) {
            return false;
        }
        if (slots_[target_index].pending_generation >= 0 &&
            !create_behavior(slots_[target_index].pending_generation, entity, error)) {
            const std::int32_t pending = slots_[target_index].pending_generation;
            slots_[target_index].pending_generation = -1;
            slots_[target_index].pending_version.clear();
            retire_generation(pending);
            return false;
        }
        return true;
    }
    if (any_active() && !script_assembly_.empty()) {
        // The script was already running for other entities; give this one its
        // own generation immediately so it starts on the next update.
        return start_generation_for(target_index, script_assembly_, script_type_, WHALE_SCRIPT_ABI_HASH, error);
    }
    if (slots_[target_index].active_generation >= 0 &&
        !create_behavior(slots_[target_index].active_generation, entity, error)) {
        return false;
    }
    if (slots_[target_index].pending_generation >= 0 &&
        !create_behavior(slots_[target_index].pending_generation, entity, error)) {
        const std::int32_t pending = slots_[target_index].pending_generation;
        slots_[target_index].pending_generation = -1;
        slots_[target_index].pending_version.clear();
        retire_generation(pending);
        return false;
    }
    return true;
}

bool GameplayRuntime::start_generation_for(usize slot_index, const std::filesystem::path& assembly,
                                           std::string_view type_name, std::uint64_t expected_abi_hash,
                                           std::string& error) {
    if (host_ == nullptr) {
        error = "gameplay runtime is not initialized";
        return false;
    }
    if (assembly.empty() || type_name.empty()) {
        error = "script assembly and type name are required";
        return false;
    }

    const std::string assembly_utf8 = assembly.string();
    const std::string type_utf8(type_name);
    char message[kErrorCapacity] = {};
    std::int32_t generation = -1;
    const std::int32_t status = exports_.load_generation(
        assembly_utf8.c_str(), type_utf8.c_str(), expected_abi_hash, WHALE_BINDINGS_MANIFEST_HASH, &generation,
        message, sizeof(message));
    if (status != WHALE_SCRIPT_OK || generation < 0) {
        error = std::format("script load failed ({}): {}", status_description(status),
                            message[0] != '\0' ? message : managed_error());
        return false;
    }

    const std::string info = generation_info(generation);
    if (slots_[slot_index].active_generation < 0) {
        slots_[slot_index].active_generation = generation;
        slots_[slot_index].active_version = info;
        WHALE_LOG_INFO("gameplay", "script generation {} active: {}", generation, info);
        if (slots_[slot_index].entity != kInvalidEntity &&
            !create_behavior(generation, slots_[slot_index].entity, error)) {
            slots_[slot_index].active_generation = -1;
            slots_[slot_index].active_version.clear();
            retire_generation(generation);
            return false;
        }
        return true;
    }

    // The new behaviour is created now, against the current entity state, but
    // it does not receive a frame until commit_pending_reload() runs after the
    // current frame. This is the "swap after the frame" half of reload.
    if (slots_[slot_index].entity != kInvalidEntity &&
        !create_behavior(generation, slots_[slot_index].entity, error)) {
        retire_generation(generation);
        return false;
    }
    if (slots_[slot_index].pending_generation >= 0) {
        // A second change arrived before the frame boundary. Drop the previous
        // pending build rather than leaking its collectible context; a failed
        // unload is tracked in retired_ instead of being silently forgotten.
        const std::int32_t previous = slots_[slot_index].pending_generation;
        slots_[slot_index].pending_generation = -1;
        slots_[slot_index].pending_version.clear();
        retire_generation(previous);
    }
    slots_[slot_index].pending_generation = generation;
    slots_[slot_index].pending_version = info;
    WHALE_LOG_INFO("gameplay", "script generation {} loaded, awaiting frame boundary: {}", generation, info);
    return true;
}

bool GameplayRuntime::start_generation(const std::filesystem::path& assembly, std::string_view type_name,
                                       std::uint64_t expected_abi_hash, std::string& error) {
    if (slots_.empty()) {
        // Script loaded before any entity was attached: keep one placeholder so
        // a later attach() adopts the running generation.
        slots_.push_back(Slot{});
    }

    const usize slot_count = slots_.size();
    std::vector<std::int32_t> active_before;
    active_before.reserve(slot_count);
    for (const Slot& slot : slots_) {
        active_before.push_back(slot.active_generation);
    }

    for (usize index = 0; index < slot_count; ++index) {
        if (!start_generation_for(index, assembly, type_name, expected_abi_hash, error)) {
            // Roll back generations created by this call so a partial load never
            // leaves some entities running a script and others without one.
            // Collect all ids first: retiring can re-enter the runtime, so no
            // slot iteration or Slot& may be live during a destroy.
            std::vector<std::int32_t> rollback;
            for (usize slot_index = 0; slot_index < slot_count; ++slot_index) {
                const Slot& current = slots_[slot_index];
                if (current.pending_generation >= 0) {
                    rollback.push_back(current.pending_generation);
                }
                if (current.active_generation >= 0 && current.active_generation != active_before[slot_index]) {
                    rollback.push_back(current.active_generation);
                }
            }
            for (usize slot_index = 0; slot_index < slot_count; ++slot_index) {
                Slot& current = slots_[slot_index];
                current.pending_generation = -1;
                current.pending_version.clear();
                current.active_generation = active_before[slot_index];
                if (current.active_generation < 0) {
                    current.active_version.clear();
                }
            }
            // A failed unload here is tracked too; active generations are back
            // in place and the pending id keeps its reservation for a retry.
            retire_generations(std::move(rollback));
            return false;
        }
    }
    return true;
}

bool GameplayRuntime::load_script(const std::filesystem::path& assembly, std::string_view type_name,
                                  std::string& error, std::uint64_t expected_abi_hash) {
    if (any_active()) {
        error = "load_script is only valid before the first generation; use request_reload";
        return false;
    }
    script_assembly_ = assembly;
    script_type_ = std::string(type_name);
    if (watch_script_) {
        watcher_.clear();
        watcher_.watch(script_assembly_);
    }
    return start_generation(assembly, type_name, expected_abi_hash, error);
}

bool GameplayRuntime::poll_reload(std::string& error) {
    error.clear();
    if (!watch_script_ || script_assembly_.empty()) {
        return false;
    }

    bool changed = false;
    for (const asset::FileChange& change : watcher_.poll()) {
        // Dotnet may delete and recreate the output during a build; the
        // watcher reports that as Removed followed by Added. Treat Removed as
        // transient so the next poll observes the completed file instead of
        // surfacing a spurious reload failure.
        if (change.kind == asset::FileChangeKind::Removed) {
            continue;
        }
        changed = true;
    }
    if (!changed) {
        return false;
    }
    return request_reload(error);
}

bool GameplayRuntime::request_reload(std::string& error) {
    if (script_assembly_.empty() || script_type_.empty()) {
        error = "no script is configured for reload";
        return false;
    }
    if (!any_active()) {
        return load_script(script_assembly_, script_type_, error);
    }
    return start_generation(script_assembly_, script_type_, WHALE_SCRIPT_ABI_HASH, error);
}

bool GameplayRuntime::create_behavior(std::int32_t generation, Entity entity, std::string& error) {
    Registry& registry = scene_.registry();
    if (!registry.valid(entity)) {
        error = "cannot create behaviour for a dead entity";
        return false;
    }
    auto* transform = registry.try_get<TransformComponent>(entity);
    if (transform == nullptr) {
        error = "cannot create behaviour without TransformComponent";
        return false;
    }

    const auto* name_component = registry.try_get<NameComponent>(entity);
    std::string name;
    if (name_component != nullptr) {
        const std::int32_t length = whale_bind_Name_name_get(name_component, nullptr, 0);
        if (length > 0) {
            name.resize(static_cast<std::size_t>(length));
            (void)whale_bind_Name_name_get(name_component, name.data(), length);
        }
    }

    WhaleBind_Transform transform_mirror{};
    if (whale_bind_Transform_to_abi(&transform->local, &transform_mirror) != WHALE_BIND_OK) {
        error = "generated Transform accessor rejected a valid component";
        return false;
    }

    WhaleBind_SpinnerComponent spinner_mirror{};
    auto* spinner = registry.try_get<SpinnerComponent>(entity);
    if (spinner != nullptr && whale_bind_SpinnerComponent_to_abi(spinner, &spinner_mirror) != WHALE_BIND_OK) {
        error = "generated SpinnerComponent accessor rejected a valid component";
        return false;
    }

    WhaleBind_PlayerIntent intent_mirror{};
    auto* intent = registry.try_get<PlayerIntent>(entity);
    if (intent != nullptr && whale_bind_PlayerIntent_to_abi(intent, &intent_mirror) != WHALE_BIND_OK) {
        error = "generated PlayerIntent accessor rejected a valid component";
        return false;
    }

    char message[kErrorCapacity] = {};
    const std::int32_t status = exports_.create(
        generation, entity, name.data(), static_cast<std::int32_t>(name.size()), &transform_mirror,
        static_cast<std::int32_t>(sizeof(transform_mirror)),
        spinner != nullptr ? static_cast<void*>(&spinner_mirror) : nullptr,
        spinner != nullptr ? static_cast<std::int32_t>(sizeof(spinner_mirror)) : 0,
        intent != nullptr ? static_cast<void*>(&intent_mirror) : nullptr,
        intent != nullptr ? static_cast<std::int32_t>(sizeof(intent_mirror)) : 0, message,
        sizeof(message));
    if (status != WHALE_SCRIPT_OK) {
        error = std::format("OnCreate failed ({}): {}", status_description(status),
                            message[0] != '\0' ? message : managed_error());
        return false;
    }

    // OnCreate may author the initial transform, spinner, or intent, so copy
    // all three back.
    if (whale_bind_Transform_from_abi(&transform_mirror, &transform->local) != WHALE_BIND_OK) {
        error = "generated Transform accessor rejected the OnCreate result";
        return false;
    }
    scene_.transforms().mark_transform_dirty(entity);
    if (spinner != nullptr) {
        (void)whale_bind_SpinnerComponent_from_abi(&spinner_mirror, spinner);
    }
    if (intent != nullptr) {
        (void)whale_bind_PlayerIntent_from_abi(&intent_mirror, intent);
    }
    return true;
}

bool GameplayRuntime::update_slot(Slot& slot, float delta_time, std::string& error) {
    Registry& registry = scene_.registry();
    if (!registry.valid(slot.entity)) {
        // A scripted entity may be destroyed by gameplay code. Never call into
        // managed code with a stale handle or a pointer into a dead pool slot.
        error = std::format("script entity {} is no longer live", slot.entity);
        return false;
    }
    auto* transform = registry.try_get<TransformComponent>(slot.entity);
    if (transform == nullptr) {
        error = "script entity lost TransformComponent";
        return false;
    }
    WhaleBind_Transform transform_mirror{};
    if (whale_bind_Transform_to_abi(&transform->local, &transform_mirror) != WHALE_BIND_OK) {
        error = "failed to marshal Transform";
        return false;
    }

    WhaleBind_SpinnerComponent spinner_mirror{};
    auto* spinner = registry.try_get<SpinnerComponent>(slot.entity);
    if (spinner != nullptr && whale_bind_SpinnerComponent_to_abi(spinner, &spinner_mirror) != WHALE_BIND_OK) {
        error = "failed to marshal SpinnerComponent";
        return false;
    }

    WhaleBind_PlayerIntent intent_mirror{};
    auto* intent = registry.try_get<PlayerIntent>(slot.entity);
    if (intent != nullptr && whale_bind_PlayerIntent_to_abi(intent, &intent_mirror) != WHALE_BIND_OK) {
        error = "failed to marshal PlayerIntent";
        return false;
    }

    char message[kErrorCapacity] = {};
    const std::int32_t status = exports_.update(
        slot.active_generation, slot.entity, delta_time, &transform_mirror,
        static_cast<std::int32_t>(sizeof(transform_mirror)),
        spinner != nullptr ? static_cast<void*>(&spinner_mirror) : nullptr,
        spinner != nullptr ? static_cast<std::int32_t>(sizeof(spinner_mirror)) : 0,
        intent != nullptr ? static_cast<void*>(&intent_mirror) : nullptr,
        intent != nullptr ? static_cast<std::int32_t>(sizeof(intent_mirror)) : 0, message,
        sizeof(message));
    if (status != WHALE_SCRIPT_OK) {
        error = std::format("OnUpdate failed ({}): {}", status_description(status),
                            message[0] != '\0' ? message : managed_error());
        return false;
    }

    if (whale_bind_Transform_from_abi(&transform_mirror, &transform->local) != WHALE_BIND_OK) {
        error = "failed to apply the managed Transform";
        return false;
    }
    scene_.transforms().mark_transform_dirty(slot.entity);
    if (spinner != nullptr) {
        (void)whale_bind_SpinnerComponent_from_abi(&spinner_mirror, spinner);
    }
    if (intent != nullptr) {
        (void)whale_bind_PlayerIntent_from_abi(&intent_mirror, intent);
    }
    return true;
}

bool GameplayRuntime::update(float delta_time, std::string& error) {
    // Frame boundary: retry unloads left pending by earlier frames before any
    // new work. With no retired ids this is just an empty check.
    retry_retired_generations();

    if (!any_active()) {
        error = "no active script generation";
        return false;
    }

    // One bad slot must not stop the frame for every other entity. Record the
    // first error, retire that slot's generation, and keep updating the rest.
    bool ok = true;
    std::string first_error;
    std::vector<usize> failed_slots;
    std::vector<std::int32_t> retiring;
    for (usize index = 0; index < slots_.size(); ++index) {
        Slot& slot = slots_[index];
        if (slot.active_generation < 0) {
            continue;
        }
        std::string slot_error;
        if (!update_slot(slot, delta_time, slot_error)) {
            if (ok) {
                ok = false;
                first_error = std::move(slot_error);
            }
            // A dead or invalid slot can never recover. Collect both ids before
            // clearing the slot so a retire hook cannot observe a live stub.
            failed_slots.push_back(index);
            if (slot.active_generation >= 0) {
                retiring.push_back(slot.active_generation);
            }
            if (slot.pending_generation >= 0) {
                retiring.push_back(slot.pending_generation);
            }
        }
    }
    for (usize index : failed_slots) {
        Slot& slot = slots_[index];
        slot.active_generation = -1;
        slot.active_version.clear();
        slot.pending_generation = -1;
        slot.pending_version.clear();
    }
    retire_generations(std::move(retiring));

    // Frame boundary: the generations used for this frame remain valid until
    // here, then every pending build becomes active and the old ALCs unload.
    // This runs even when a slot failed, so a healthy reload is never blocked.
    if (has_pending_reload()) {
        commit_pending_reload();
    }
    if (!ok) {
        error = std::move(first_error);
    }
    return ok;
}

void GameplayRuntime::commit_pending_reload() {
    // Collect first, as retiring a generation must not happen while iterating
    // the objects in its package. A destroy may re-enter the runtime (for
    // example by loading another generation), so no slot reference is held.
    std::vector<std::int32_t> retiring;
    for (const Slot& slot : slots_) {
        if (slot.pending_generation >= 0 && slot.active_generation >= 0) {
            retiring.push_back(slot.active_generation);
        }
    }

    std::string summary;
    for (Slot& slot : slots_) {
        if (slot.pending_generation < 0) {
            continue;
        }
        const std::string old_version = slot.active_version;

        slot.active_generation = slot.pending_generation;
        slot.active_version = slot.pending_version;
        slot.pending_generation = -1;
        slot.pending_version.clear();

        if (!summary.empty()) {
            summary += "; ";
        }
        summary += std::format("{} -> {}", old_version.empty() ? "<none>" : old_version, slot.active_version);
    }

    retire_generations(std::move(retiring));

    if (summary.empty()) {
        return;
    }
    const std::string entry = std::format("hot reload: {}", summary);
    reload_log_.push_back(entry);
    WHALE_LOG_INFO("gameplay", "{}", entry);
}

bool GameplayRuntime::destroy_generation(std::int32_t generation) {
    if (generation < 0) {
        return true; // Nothing to destroy.
    }
    if (host_ == nullptr) {
        // No host means collection cannot be confirmed; keep the id retired.
        return false;
    }
    char message[kErrorCapacity] = {};
    const std::int32_t status =
        destroy_override_ ? destroy_override_(generation, message, static_cast<std::int32_t>(sizeof(message)))
                          : exports_.destroy_generation(generation, message, sizeof(message));
    if (status == WHALE_SCRIPT_OK) {
        return true;
    }
    WHALE_LOG_WARN("gameplay", "failed to destroy script generation {} ({}): {}", generation,
                   status_description(status), message[0] != '\0' ? message : managed_error());
    return false;
}

void GameplayRuntime::retire_generation(std::int32_t generation) {
    if (generation < 0 || destroy_generation(generation)) {
        return;
    }
    if (std::find(retired_.begin(), retired_.end(), generation) == retired_.end()) {
        retired_.push_back(generation);
        WHALE_LOG_INFO("gameplay", "script generation {} retired; {} pending unload", generation,
                       retired_.size());
    }
}

void GameplayRuntime::retire_generations(std::vector<std::int32_t> generations) {
    for (std::int32_t generation : generations) {
        retire_generation(generation);
    }
}

void GameplayRuntime::retry_retired_generations() {
    if (retired_.empty()) {
        return;
    }
    // Snapshot the ids: a destroy hook may re-enter and retire another
    // generation, which must not be mistaken for an already-confirmed id.
    const std::vector<std::int32_t> pending = retired_;
    for (std::int32_t generation : pending) {
        if (destroy_generation(generation)) {
            std::erase(retired_, generation);
        }
    }
    if (!retired_.empty()) {
        WHALE_LOG_INFO("gameplay", "{} script generation(s) still retired pending unload", retired_.size());
    }
}

bool GameplayRuntime::has_pending_reload() const noexcept {
    return std::any_of(slots_.begin(), slots_.end(),
                       [](const Slot& slot) { return slot.pending_generation >= 0; });
}

bool GameplayRuntime::any_active() const noexcept {
    return std::any_of(slots_.begin(), slots_.end(),
                       [](const Slot& slot) { return slot.active_generation >= 0; });
}

Entity GameplayRuntime::entity_at(usize index) const noexcept {
    return index < slots_.size() ? slots_[index].entity : kInvalidEntity;
}

std::int32_t GameplayRuntime::generation_at(usize index) const noexcept {
    return index < slots_.size() ? slots_[index].active_generation : -1;
}

const std::string& GameplayRuntime::active_version_at(usize index) const noexcept {
    return index < slots_.size() ? slots_[index].active_version : kEmptyString;
}

std::string GameplayRuntime::generation_info(std::int32_t generation) const {
    if (generation < 0) {
        return "<none>";
    }
    const std::int32_t length = exports_.generation_info(generation, nullptr, 0);
    if (length <= 0) {
        return "<unknown>";
    }
    std::string result(static_cast<std::size_t>(length), '\0');
    (void)exports_.generation_info(generation, result.data(), length);
    return result;
}

std::string GameplayRuntime::managed_error() const {
    if (exports_.last_error == nullptr) {
        return "no gameplay error callback";
    }
    const std::int32_t length = exports_.last_error(nullptr, 0);
    if (length <= 0) {
        return "unknown gameplay error";
    }
    std::string result(static_cast<std::size_t>(length), '\0');
    (void)exports_.last_error(result.data(), length);
    return result;
}

} // namespace whale::gameplay
