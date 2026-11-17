#include "whale/ai/Blackboard.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <utility>

namespace whale::ai {

namespace {

// Global registration counter for the opt-in symmetric-attach instrumentation.
// Atomic: tracked boards may be constructed and destroyed on several threads, and
// a plain counter would race (the parity assertion would then read a torn value).
std::atomic<u32> g_sync_registration_count{0};

[[nodiscard]] bool type_is_valid(BlackboardKeyType type) noexcept {
    return static_cast<u8>(type) <= static_cast<u8>(BlackboardKeyType::String);
}

// Returns the definition whose parent link closes a cycle (clearing that link breaks it).
[[nodiscard]] const BlackboardDefinition* find_cycle_closer(const BlackboardDefinition* definition) {
    std::vector<const BlackboardDefinition*> visited;
    const BlackboardDefinition* current = definition;
    while (current != nullptr) {
        const BlackboardDefinition* parent = current->parent();
        if (parent != nullptr &&
            std::find(visited.begin(), visited.end(), parent) != visited.end()) {
            return current;
        }
        visited.push_back(current);
        current = parent;
    }
    return nullptr;
}

[[nodiscard]] std::string label_of(const BlackboardDefinition* definition) {
    if (definition == nullptr) {
        return "(null)";
    }
    if (!definition->debug_name().empty()) {
        return definition->debug_name();
    }
    return "definition@" + std::to_string(reinterpret_cast<std::uintptr_t>(definition));
}

[[nodiscard]] BlackboardValue default_for_type(BlackboardKeyType type) {
    switch (type) {
    case BlackboardKeyType::Bool:
        return BlackboardValue::make_bool(false);
    case BlackboardKeyType::Int:
        return BlackboardValue::make_int(0);
    case BlackboardKeyType::Float:
        return BlackboardValue::make_float(0.0f);
    case BlackboardKeyType::Vec3:
        return BlackboardValue::make_vec3(Vec3{});
    case BlackboardKeyType::Entity:
        return BlackboardValue::make_entity(0);
    case BlackboardKeyType::String:
        return BlackboardValue::make_string({});
    }
    return BlackboardValue::make_bool(false);
}

} // namespace

const char* blackboard_key_type_name(BlackboardKeyType type) noexcept {
    switch (type) {
    case BlackboardKeyType::Bool:
        return "bool";
    case BlackboardKeyType::Int:
        return "int";
    case BlackboardKeyType::Float:
        return "float";
    case BlackboardKeyType::Vec3:
        return "vec3";
    case BlackboardKeyType::Entity:
        return "entity";
    case BlackboardKeyType::String:
        return "string";
    }
    return "unknown";
}

BlackboardValue BlackboardValue::make_bool(bool value) {
    BlackboardValue result;
    result.type = BlackboardKeyType::Bool;
    result.bool_value = value;
    return result;
}

BlackboardValue BlackboardValue::make_int(i64 value) {
    BlackboardValue result;
    result.type = BlackboardKeyType::Int;
    result.int_value = value;
    return result;
}

BlackboardValue BlackboardValue::make_float(f32 value) {
    BlackboardValue result;
    result.type = BlackboardKeyType::Float;
    result.float_value = value;
    return result;
}

BlackboardValue BlackboardValue::make_vec3(const Vec3& value) {
    BlackboardValue result;
    result.type = BlackboardKeyType::Vec3;
    result.vec3_value = value;
    return result;
}

BlackboardValue BlackboardValue::make_entity(u64 value) {
    BlackboardValue result;
    result.type = BlackboardKeyType::Entity;
    result.entity_value = value;
    return result;
}

BlackboardValue BlackboardValue::make_string(std::string value) {
    BlackboardValue result;
    result.type = BlackboardKeyType::String;
    result.string_value = std::move(value);
    return result;
}

bool BlackboardValue::operator==(const BlackboardValue& other) const noexcept {
    if (type != other.type) {
        return false;
    }
    switch (type) {
    case BlackboardKeyType::Bool:
        return bool_value == other.bool_value;
    case BlackboardKeyType::Int:
        return int_value == other.int_value;
    case BlackboardKeyType::Float:
        return float_value == other.float_value;
    case BlackboardKeyType::Vec3:
        return vec3_value.x == other.vec3_value.x && vec3_value.y == other.vec3_value.y &&
               vec3_value.z == other.vec3_value.z;
    case BlackboardKeyType::Entity:
        return entity_value == other.entity_value;
    case BlackboardKeyType::String:
        return string_value == other.string_value;
    }
    return false;
}

void BlackboardDefinition::add(std::string name, BlackboardKeyType type) {
    add(std::move(name), type, default_for_type(type));
}

void BlackboardDefinition::add(std::string name, BlackboardKeyType type, BlackboardValue default_value) {
    WHALE_ASSERT(!name.empty(), "blackboard key name must not be empty");
    WHALE_ASSERT(index_of(name) == kInvalidBlackboardIndex, "duplicate blackboard key");
    WHALE_ASSERT(default_value.type == type, "blackboard default does not match key type");
    keys_.push_back(BlackboardKey{std::move(name), type, std::move(default_value)});
}

void BlackboardDefinition::add_unchecked(std::string name, BlackboardKeyType type,
                                        BlackboardValue default_value) {
    // Deliberately no asserts: used only to assemble malformed definitions for validation.
    keys_.push_back(BlackboardKey{std::move(name), type, std::move(default_value)});
}

const BlackboardKey* BlackboardDefinition::find(std::string_view name) const noexcept {
    for (const BlackboardKey& key : keys_) {
        if (key.name == name) {
            return &key;
        }
    }
    return nullptr;
}

u32 BlackboardDefinition::index_of(std::string_view name) const noexcept {
    for (usize index = 0; index < keys_.size(); ++index) {
        if (keys_[index].name == name) {
            return static_cast<u32>(index);
        }
    }
    return kInvalidBlackboardIndex;
}

Blackboard::Blackboard(const BlackboardDefinition* definition) {
    attach(definition);
}

Blackboard::Blackboard(const Blackboard& other)
    : definition_(other.definition_), values_(other.values_), set_flags_(other.set_flags_) {}

Blackboard& Blackboard::operator=(const Blackboard& other) {
    if (this == &other) {
        return *this;
    }
    // Observers are per-instance and are deliberately not copied. They are kept but
    // re-pointed at the new definition by their stable key name: keeping the old
    // key_index would silently deliver another key's value to a callback (index 1
    // means "b" in one definition and "y" in the next), while dropping them all
    // would make assignment disagree with reconciliation.
    definition_ = other.definition_;
    values_ = other.values_;
    set_flags_ = other.set_flags_;
    retarget_observers();
    return *this;
}

Blackboard::Blackboard(Blackboard&& other) noexcept
    : definition_(other.definition_),
      values_(std::move(other.values_)),
      set_flags_(std::move(other.set_flags_)),
      observers_(std::move(other.observers_)),
      next_observer_(other.next_observer_),
      stable_observer_names_(std::move(other.stable_observer_names_)),
      definition_edit_tracking_(other.definition_edit_tracking_),
      last_edit_warnings_(std::move(other.last_edit_warnings_)),
      derived_key_names_(std::move(other.derived_key_names_)),
      sync_tracking_enabled_(other.sync_tracking_enabled_),
      sync_tracked_(other.sync_tracked_) {
    // Ownership of any sync registration transfers to the moved-to object.
    other.definition_ = nullptr;
    other.next_observer_ = 1;
    other.sync_tracked_ = false;
}

Blackboard& Blackboard::operator=(Blackboard&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    unregister_sync(); // release this instance's previous registration, if any
    definition_ = other.definition_;
    values_ = std::move(other.values_);
    set_flags_ = std::move(other.set_flags_);
    observers_ = std::move(other.observers_);
    next_observer_ = other.next_observer_;
    stable_observer_names_ = std::move(other.stable_observer_names_);
    definition_edit_tracking_ = other.definition_edit_tracking_;
    last_edit_warnings_ = std::move(other.last_edit_warnings_);
    derived_key_names_ = std::move(other.derived_key_names_);
    sync_tracking_enabled_ = other.sync_tracking_enabled_;
    sync_tracked_ = other.sync_tracked_;
    other.definition_ = nullptr;
    other.next_observer_ = 1;
    other.sync_tracked_ = false;
    return *this;
}

Blackboard::~Blackboard() {
    unregister_sync();
}

u32 Blackboard::sync_registration_count() noexcept {
    return g_sync_registration_count.load(std::memory_order_relaxed);
}

void Blackboard::reset_sync_registration_count() noexcept {
    g_sync_registration_count.store(0, std::memory_order_relaxed);
}

void Blackboard::register_sync() {
    if (sync_tracking_enabled_ && !sync_tracked_) {
        g_sync_registration_count.fetch_add(1, std::memory_order_relaxed);
        sync_tracked_ = true;
    }
}

void Blackboard::unregister_sync() {
    if (sync_tracked_) {
        // No AI system is required to unregister; the flag and counter always balance.
        // Saturate at zero instead of wrapping so a stray extra release cannot leave the
        // parity count permanently wrong.
        u32 current = g_sync_registration_count.load(std::memory_order_relaxed);
        while (current > 0 && !g_sync_registration_count.compare_exchange_weak(
                                  current, current - 1, std::memory_order_relaxed)) {
        }
        sync_tracked_ = false;
    }
}

void Blackboard::attach(const BlackboardDefinition* definition) {
    unregister_sync(); // drop the previous registration (a no-op when tracking is off)
    definition_ = definition;
    observers_.clear();
    stable_observer_names_.clear();
    observer_depth_ = 0;
    reset_values();
    if (definition_ != nullptr) {
        register_sync();
    }
}

void Blackboard::reset_values() {
    values_.clear();
    set_flags_.clear();
    if (definition_ == nullptr) {
        return;
    }
    values_.reserve(definition_->size());
    set_flags_.reserve(definition_->size());
    for (const BlackboardKey& key : definition_->keys()) {
        values_.push_back(key.default_value);
        set_flags_.push_back(false);
    }
}

void Blackboard::reset_to_defaults() {
    reset_values();
}

bool Blackboard::has_key(std::string_view name) const noexcept {
    return definition_ != nullptr && definition_->find(name) != nullptr;
}

BlackboardKeyType Blackboard::key_type(std::string_view name) const noexcept {
    const BlackboardKey* key = definition_ != nullptr ? definition_->find(name) : nullptr;
    return key != nullptr ? key->type : BlackboardKeyType::Bool;
}

bool Blackboard::is_set(std::string_view name) const noexcept {
    if (definition_ == nullptr) {
        return false;
    }
    const u32 index = definition_->index_of(name);
    if (index == kInvalidBlackboardIndex || index >= set_flags_.size()) {
        return false;
    }
    return set_flags_[index];
}

bool Blackboard::set_value(std::string_view name, const BlackboardValue& value) {
    if (definition_ == nullptr) {
        return false;
    }
    const u32 index = definition_->index_of(name);
    if (index == kInvalidBlackboardIndex) {
        return false;
    }
    // A definition can gain keys after attach(); values_/set_flags_ are sized then. Reject an
    // index the arrays do not cover instead of writing past them.
    if (index >= values_.size() || index >= set_flags_.size()) {
        return false;
    }
    const BlackboardKey& key = definition_->keys()[index];
    if (key.type != value.type) {
        return false;
    }

    const BlackboardValue old_value = values_[index];
    set_flags_[index] = true;
    if (old_value == value) {
        // The value was already set; repeat writes are still marked as set but
        // do not generate change notifications.
        return true;
    }
    values_[index] = value;
    notify(key.name, index, old_value, value);
    return true;
}

bool Blackboard::set_bool(std::string_view name, bool value) {
    return set_value(name, BlackboardValue::make_bool(value));
}

bool Blackboard::set_int(std::string_view name, i64 value) {
    return set_value(name, BlackboardValue::make_int(value));
}

bool Blackboard::set_float(std::string_view name, f32 value) {
    return set_value(name, BlackboardValue::make_float(value));
}

bool Blackboard::set_vec3(std::string_view name, const Vec3& value) {
    return set_value(name, BlackboardValue::make_vec3(value));
}

bool Blackboard::set_entity(std::string_view name, u64 value) {
    return set_value(name, BlackboardValue::make_entity(value));
}

bool Blackboard::set_string(std::string_view name, std::string value) {
    return set_value(name, BlackboardValue::make_string(std::move(value)));
}

bool Blackboard::get_value(std::string_view name, BlackboardValue& out) const {
    if (definition_ == nullptr) {
        return false;
    }
    const u32 index = definition_->index_of(name);
    if (index == kInvalidBlackboardIndex || index >= values_.size()) {
        return false;
    }
    out = values_[index];
    return true;
}

bool Blackboard::get_bool(std::string_view name, bool& out) const {
    BlackboardValue value;
    if (!get_value(name, value) || value.type != BlackboardKeyType::Bool) {
        return false;
    }
    out = value.bool_value;
    return true;
}

bool Blackboard::get_int(std::string_view name, i64& out) const {
    BlackboardValue value;
    if (!get_value(name, value) || value.type != BlackboardKeyType::Int) {
        return false;
    }
    out = value.int_value;
    return true;
}

bool Blackboard::get_float(std::string_view name, f32& out) const {
    BlackboardValue value;
    if (!get_value(name, value) || value.type != BlackboardKeyType::Float) {
        return false;
    }
    out = value.float_value;
    return true;
}

bool Blackboard::get_vec3(std::string_view name, Vec3& out) const {
    BlackboardValue value;
    if (!get_value(name, value) || value.type != BlackboardKeyType::Vec3) {
        return false;
    }
    out = value.vec3_value;
    return true;
}

bool Blackboard::get_entity(std::string_view name, u64& out) const {
    BlackboardValue value;
    if (!get_value(name, value) || value.type != BlackboardKeyType::Entity) {
        return false;
    }
    out = value.entity_value;
    return true;
}

bool Blackboard::get_string(std::string_view name, std::string& out) const {
    BlackboardValue value;
    if (!get_value(name, value) || value.type != BlackboardKeyType::String) {
        return false;
    }
    out = value.string_value;
    return true;
}

u32 Blackboard::add_observer(std::string_view name, Observer observer) {
    if (definition_ == nullptr || !observer) {
        return 0;
    }
    const u32 index = definition_->index_of(name);
    if (index == kInvalidBlackboardIndex) {
        return 0;
    }
    const u32 handle = next_observer_++;
    if (next_observer_ == 0) {
        next_observer_ = 1;
    }
    observers_.push_back(ObserverEntry{handle, index, std::move(observer)});
    // Stable name captured at registration time; used only by the opt-in paths.
    stable_observer_names_.push_back(std::string(name));
    return handle;
}

bool Blackboard::remove_observer(u32 handle) {
    for (usize index = 0; index < observers_.size(); ++index) {
        if (observers_[index].handle == handle) {
            observers_.erase(observers_.begin() + static_cast<std::ptrdiff_t>(index));
            if (index < stable_observer_names_.size()) {
                stable_observer_names_.erase(stable_observer_names_.begin() +
                                             static_cast<std::ptrdiff_t>(index));
            }
            return true;
        }
    }
    return false;
}

void Blackboard::clear_observers() {
    observers_.clear();
    stable_observer_names_.clear();
}

void Blackboard::notify(std::string_view name, u32 key_index, const BlackboardValue& old_value,
                        const BlackboardValue& new_value) {
    if (observers_.empty() || observer_depth_ >= kMaxObserverDepth) {
        return;
    }

    struct DepthGuard {
        u32& depth;
        ~DepthGuard() { --depth; }
    };
    ++observer_depth_;
    const DepthGuard guard{observer_depth_};

    // Copy the callbacks that belong to this key before invoking them. That
    // keeps iteration stable if a callback writes another key or appends an
    // observer to a different key.
    std::vector<Observer> callbacks;
    callbacks.reserve(observers_.size());
    for (usize index = 0; index < observers_.size(); ++index) {
        const ObserverEntry& entry = observers_[index];
        bool matches = (entry.key_index == key_index);
        if (definition_edit_tracking_) {
            // Opt-in safety net: an index must still resolve to the name recorded at
            // registration. This keeps a stale index from retargeting the wrong key.
            const std::string_view recorded =
                index < stable_observer_names_.size() ? std::string_view(stable_observer_names_[index])
                                                      : std::string_view{};
            if (!recorded.empty()) {
                const u32 name_index =
                    definition_ != nullptr ? definition_->index_of(recorded) : kInvalidBlackboardIndex;
                matches = (name_index == key_index);
            }
        }
        if (matches) {
            callbacks.push_back(entry.callback);
        }
    }

    for (Observer& callback : callbacks) {
        if (callback) {
            callback(*this, name, old_value, new_value);
        }
    }
}

// ---------------------------------------------------------------------------
// Opt-in definition-edit propagation.
// ---------------------------------------------------------------------------

std::vector<std::string> validate_definition(const BlackboardDefinition& definition,
                                             std::vector<std::string>& out_warnings) {
    out_warnings.clear();

    // (c) Non-fatal key-level warnings.
    std::vector<std::string_view> seen;
    for (usize index = 0; index < definition.size(); ++index) {
        const BlackboardKey& key = definition.keys()[index];
        if (key.name.empty()) {
            out_warnings.push_back("warning: key at index " + std::to_string(index) +
                                   " has an empty name");
        }
        for (usize earlier = 0; earlier < seen.size(); ++earlier) {
            if (seen[earlier] == std::string_view(key.name)) {
                out_warnings.push_back("warning: duplicate key name '" + key.name + "' at index " +
                                       std::to_string(index) + " (first at index " +
                                       std::to_string(earlier) + ")");
                break;
            }
        }
        seen.push_back(key.name);
        if (!type_is_valid(key.type)) {
            out_warnings.push_back("warning: key '" + key.name + "' at index " +
                                   std::to_string(index) + " has an unset/invalid type");
        } else if (key.default_value.type != key.type) {
            out_warnings.push_back("warning: key '" + key.name +
                                   "' default value type does not match declared type");
        }
    }

    // (d) Parent-chain cycle (visited set bounds the walk).
    const BlackboardDefinition* cycle_closer = find_cycle_closer(&definition);
    if (cycle_closer != nullptr) {
        out_warnings.push_back("warning: parent cycle detected at '" + label_of(cycle_closer) +
                               "'; link cleared on reconciliation");
    }

    // (d) Duplicate key already declared by a parent -> warning naming the owner.
    // Seed with the definition itself so a cycle cannot make it its own ancestor.
    std::vector<const BlackboardDefinition*> visited{&definition};
    const BlackboardDefinition* owner = definition.parent();
    while (owner != nullptr && std::find(visited.begin(), visited.end(), owner) == visited.end()) {
        visited.push_back(owner);
        for (const BlackboardKey& key : definition.keys()) {
            if (!key.name.empty() && owner->find(key.name) != nullptr) {
                out_warnings.push_back("warning: duplicate key '" + key.name +
                                       "' already declared by parent '" + label_of(owner) + "'");
            }
        }
        owner = owner->parent();
    }

    return out_warnings;
}

std::vector<std::string> validate_definition(const BlackboardDefinition& definition) {
    std::vector<std::string> warnings;
    return validate_definition(definition, warnings);
}

void Blackboard::rebuild_derived_state() {
    derived_key_names_.clear();
    if (definition_ == nullptr) {
        return;
    }
    derived_key_names_.reserve(definition_->size());
    for (const BlackboardKey& key : definition_->keys()) {
        derived_key_names_.push_back(key.name);
    }
}

void Blackboard::clear_parent_cycle(const BlackboardDefinition* definition) {
    const BlackboardDefinition* closer = find_cycle_closer(definition);
    if (closer != nullptr) {
        const_cast<BlackboardDefinition*>(closer)->set_parent(nullptr);
    }
}

void Blackboard::reconcile_impl() {
    // (a) Snapshot live values keyed by stable NAME using the outgoing definition.
    struct SavedValue {
        BlackboardValue value;
        bool set = false;
    };
    std::vector<std::pair<std::string, SavedValue>> saved;
    if (definition_ != nullptr) {
        for (usize index = 0; index < definition_->size(); ++index) {
            if (index < values_.size() && index < set_flags_.size()) {
                saved.emplace_back(definition_->keys()[index].name,
                                   SavedValue{values_[index], set_flags_[index]});
            }
        }
    }

    // (d) Break any parent cycle before rebuilding derived state.
    clear_parent_cycle(definition_);

    // (a) Resize/rekey values_ and set_flags_ against the new definition. Values survive
    //     reorders by name; removed keys' values are dropped; new keys use their defaults.
    values_.clear();
    set_flags_.clear();
    if (definition_ != nullptr) {
        values_.reserve(definition_->size());
        set_flags_.reserve(definition_->size());
        for (const BlackboardKey& key : definition_->keys()) {
            BlackboardValue value = key.default_value;
            bool set = false;
            for (const auto& entry : saved) {
                if (entry.first == key.name && entry.second.value.type == key.type) {
                    value = entry.second.value;
                    set = entry.second.set;
                    break;
                }
            }
            values_.push_back(std::move(value));
            set_flags_.push_back(set);
        }
    }

    // (b) Retarget observers by stable name; drop observers whose key was removed.
    //     Registration order is preserved.
    retarget_observers();

    // (e) Derived-state rebuild happens here, strictly before any observer notification.
    rebuild_derived_state();
}

void Blackboard::retarget_observers() {
    if (definition_ == nullptr) {
        observers_.clear();
        stable_observer_names_.clear();
        return;
    }

    // Keep the two arrays the same length even if an older build (or a hand-mangled
    // instance) left them out of step: an observer without a stable name cannot be
    // retargeted safely, so it is dropped rather than left pointing at a stale index.
    if (stable_observer_names_.size() > observers_.size()) {
        stable_observer_names_.resize(observers_.size());
    }
    while (stable_observer_names_.size() < observers_.size()) {
        stable_observer_names_.emplace_back();
    }

    usize write = 0;
    for (usize read = 0; read < observers_.size(); ++read) {
        const std::string_view name = stable_observer_names_[read];
        const u32 index = name.empty() ? kInvalidBlackboardIndex : definition_->index_of(name);
        if (index == kInvalidBlackboardIndex) {
            continue; // removed key -> drop the observer and its stable name
        }
        if (write != read) {
            observers_[write] = std::move(observers_[read]);
            stable_observer_names_[write] = std::move(stable_observer_names_[read]);
        }
        observers_[write].key_index = index;
        ++write;
    }
    observers_.resize(write);
    stable_observer_names_.resize(write);
}

void Blackboard::reconcile_definition() {
    reconcile_definition(definition_);
}

void Blackboard::reconcile_definition(const BlackboardDefinition* definition) {
    unregister_sync();
    definition_ = definition;
    last_edit_warnings_ = definition_ != nullptr ? validate_definition(*definition_)
                                                 : std::vector<std::string>{};
    reconcile_impl();
    if (definition_ != nullptr) {
        register_sync();
    }
}

std::vector<std::string> Blackboard::apply_definition_edit(const BlackboardDefinition* definition,
                                                           bool notify) {
    // Reconcile (validate + cycle clear + rekey + derived rebuild) BEFORE notifying.
    reconcile_definition(definition);

    if (notify && definition_ != nullptr) {
        // Notify each affected key once, in observer registration order.
        std::vector<usize> notified;
        for (usize index = 0; index < observers_.size(); ++index) {
            const u32 key_index = observers_[index].key_index;
            if (key_index >= values_.size() || key_index >= derived_key_names_.size()) {
                continue;
            }
            if (std::find(notified.begin(), notified.end(), key_index) != notified.end()) {
                continue;
            }
            notified.push_back(key_index);
            const BlackboardValue& value = values_[key_index];
            this->notify(derived_key_names_[key_index], key_index, value, value);
        }
    }
    return last_edit_warnings_;
}

} // namespace whale::ai
