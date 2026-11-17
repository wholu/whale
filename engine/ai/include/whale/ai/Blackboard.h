#pragma once

// Definition-edit propagation / observer retargeting / validation / symmetric attach state:

// All of the new entry points are opt-in; the legacy attach/set/observe paths are unchanged
// when the opt-in switches are left at their defaults.

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::ai {

inline constexpr u32 kInvalidBlackboardIndex = 0xFFFFFFFFu;

// Maximum nested observer dispatch depth. A callback may write another key, but
// a mutually-recursive pair stops after this many frames instead of exhausting
// the stack.
inline constexpr u32 kMaxObserverDepth = 16;

// Typed key kinds supported by the blackboard. `Entity` stores an opaque 64-bit
// handle: the AI module never includes scene headers, so the bridge layer owns
// the entity/generation encoding.
enum class BlackboardKeyType : u8 {
    Bool = 0,
    Int = 1,
    Float = 2,
    Vec3 = 3,
    Entity = 4,
    String = 5,
};

[[nodiscard]] const char* blackboard_key_type_name(BlackboardKeyType type) noexcept;

// A tagged value. All fields are always present so copies and serialization are
// trivial; only `type` selects the field that is meaningful.
struct BlackboardValue {
    BlackboardKeyType type = BlackboardKeyType::Bool;
    bool bool_value = false;
    i64 int_value = 0;
    f32 float_value = 0.0f;
    Vec3 vec3_value{};
    u64 entity_value = 0;
    std::string string_value;

    [[nodiscard]] static BlackboardValue make_bool(bool value);
    [[nodiscard]] static BlackboardValue make_int(i64 value);
    [[nodiscard]] static BlackboardValue make_float(f32 value);
    [[nodiscard]] static BlackboardValue make_vec3(const Vec3& value);
    [[nodiscard]] static BlackboardValue make_entity(u64 value);
    [[nodiscard]] static BlackboardValue make_string(std::string value);

    [[nodiscard]] bool operator==(const BlackboardValue& other) const noexcept;
    [[nodiscard]] bool operator!=(const BlackboardValue& other) const noexcept {
        return !(*this == other);
    }
};

struct BlackboardKey {
    std::string name;
    BlackboardKeyType type = BlackboardKeyType::Bool;
    BlackboardValue default_value{};
};

// Authored key table. Keys keep insertion order, which is the deterministic
// iteration order used by reset, serialization, and debug output. Duplicate
// names are programmer errors and assert in debug builds.
class BlackboardDefinition {
public:
    void add(std::string name, BlackboardKeyType type);
    void add(std::string name, BlackboardKeyType type, BlackboardValue default_value);

    // --- Opt-in definition-edit support ---
    // Unchecked insertion: builds deliberately malformed definitions for validation tests.
    // The regular add() keeps its asserts; this path is never used by normal authoring.
    void add_unchecked(std::string name, BlackboardKeyType type, BlackboardValue default_value);

    // Optional inheritance link + debug label, used by validation / cycle detection.
    void set_parent(const BlackboardDefinition* parent) noexcept { parent_ = parent; }
    [[nodiscard]] const BlackboardDefinition* parent() const noexcept { return parent_; }
    void set_debug_name(std::string name) { debug_name_ = std::move(name); }
    [[nodiscard]] const std::string& debug_name() const noexcept { return debug_name_; }

    [[nodiscard]] const BlackboardKey* find(std::string_view name) const noexcept;
    [[nodiscard]] u32 index_of(std::string_view name) const noexcept;
    [[nodiscard]] const Array<BlackboardKey>& keys() const noexcept { return keys_; }
    [[nodiscard]] usize size() const noexcept { return keys_.size(); }
    [[nodiscard]] bool empty() const noexcept { return keys_.empty(); }

private:
    Array<BlackboardKey> keys_;
    const BlackboardDefinition* parent_ = nullptr;
    std::string debug_name_;
};

// Per-agent key/value store. A blackboard borrows its definition, so the
// definition (usually owned by the behavior tree) must outlive every instance.
//
// Observers are invoked in registration order after a value actually changes.
// Observer callbacks must not add or remove observers; they may write other
// keys, and those writes notify recursively up to `kMaxObserverDepth` levels.
class Blackboard {
public:
    using Observer =
        std::function<void(Blackboard&, std::string_view, const BlackboardValue& old_value,
                           const BlackboardValue& new_value)>;

    Blackboard() = default;
    explicit Blackboard(const BlackboardDefinition* definition);
    Blackboard(const Blackboard& other);
    Blackboard& operator=(const Blackboard& other);
    Blackboard(Blackboard&& other) noexcept;
    Blackboard& operator=(Blackboard&& other) noexcept;
    ~Blackboard();

    void attach(const BlackboardDefinition* definition);
    [[nodiscard]] const BlackboardDefinition* definition() const noexcept { return definition_; }

    void reset_to_defaults();

    [[nodiscard]] bool has_key(std::string_view name) const noexcept;
    [[nodiscard]] BlackboardKeyType key_type(std::string_view name) const noexcept;
    [[nodiscard]] bool is_set(std::string_view name) const noexcept;

    [[nodiscard]] bool set_value(std::string_view name, const BlackboardValue& value);
    [[nodiscard]] bool set_bool(std::string_view name, bool value);
    [[nodiscard]] bool set_int(std::string_view name, i64 value);
    [[nodiscard]] bool set_float(std::string_view name, f32 value);
    [[nodiscard]] bool set_vec3(std::string_view name, const Vec3& value);
    [[nodiscard]] bool set_entity(std::string_view name, u64 value);
    [[nodiscard]] bool set_string(std::string_view name, std::string value);

    [[nodiscard]] bool get_value(std::string_view name, BlackboardValue& out) const;
    [[nodiscard]] bool get_bool(std::string_view name, bool& out) const;
    [[nodiscard]] bool get_int(std::string_view name, i64& out) const;
    [[nodiscard]] bool get_float(std::string_view name, f32& out) const;
    [[nodiscard]] bool get_vec3(std::string_view name, Vec3& out) const;
    [[nodiscard]] bool get_entity(std::string_view name, u64& out) const;
    [[nodiscard]] bool get_string(std::string_view name, std::string& out) const;

    // Values in definition order. The array always has `definition()->size()`
    // entries after attach/reset.
    [[nodiscard]] const Array<BlackboardValue>& values() const noexcept { return values_; }

    // A zero handle is invalid. Removing an unknown handle returns false.
    [[nodiscard]] u32 add_observer(std::string_view name, Observer observer);
    [[nodiscard]] bool remove_observer(u32 handle);
    void clear_observers();
    [[nodiscard]] usize observer_count() const noexcept { return observers_.size(); }

    // --- Opt-in definition-edit reconciliation ---
    // These entry points are inert unless called. They layer on top of the existing API.
    void set_definition_edit_tracking(bool enabled) noexcept { definition_edit_tracking_ = enabled; }
    [[nodiscard]] bool definition_edit_tracking() const noexcept { return definition_edit_tracking_; }

    // Resize/rekey values_ and set_flags_ against the (possibly edited) definition,
    // retarget observers by their stable key NAME, drop observers for removed keys,
    // clear parent cycles and rebuild derived state. Values survive rekeys by name.
    //
    // The definition stays logically owned by the caller: breaking a parent cycle
    // writes the offending link through the pointer you pass in, so pass a mutable
    // definition you own rather than a genuinely const one.
    void reconcile_definition();
    void reconcile_definition(const BlackboardDefinition* definition);
    void reconcile_definition(const BlackboardDefinition& definition) {
        reconcile_definition(&definition);
    }

    // Reconcile (including derived-state rebuild) BEFORE notifying observers.
    // Returns the validation warnings for the incoming definition.
    std::vector<std::string> apply_definition_edit(const BlackboardDefinition* definition,
                                                   bool notify = true);
    std::vector<std::string> apply_definition_edit(const BlackboardDefinition& definition,
                                                   bool notify = true) {
        return apply_definition_edit(&definition, notify);
    }

    [[nodiscard]] const std::vector<std::string>& last_edit_warnings() const noexcept {
        return last_edit_warnings_;
    }
    // Derived state rebuilt during reconciliation (definition key names, in order).
    [[nodiscard]] const std::vector<std::string>& derived_key_names() const noexcept {
        return derived_key_names_;
    }
    [[nodiscard]] usize derived_key_count() const noexcept { return derived_key_names_.size(); }

    // --- Opt-in symmetric sync-tracking instrumentation ---
    // Tracks registration parity independently of any AI system being present.
    void set_sync_tracking_enabled(bool enabled) noexcept { sync_tracking_enabled_ = enabled; }
    [[nodiscard]] bool sync_tracking_enabled() const noexcept { return sync_tracking_enabled_; }
    [[nodiscard]] bool sync_tracked() const noexcept { return sync_tracked_; }
    [[nodiscard]] static u32 sync_registration_count() noexcept;
    static void reset_sync_registration_count() noexcept;

private:
    struct ObserverEntry {
        u32 handle = 0;
        u32 key_index = 0;
        Observer callback;
    };

    void notify(std::string_view name, u32 key_index, const BlackboardValue& old_value,
                const BlackboardValue& new_value);
    void reset_values();

    // Opt-in internals.
    void reconcile_impl();
    void rebuild_derived_state();
    void clear_parent_cycle(const BlackboardDefinition* definition);
    // Re-points every observer at the key index its stable name resolves to in the
    // current definition and drops observers whose key is gone. Keeps observers_ and
    // stable_observer_names_ the same length.
    void retarget_observers();
    void register_sync();
    void unregister_sync();

    const BlackboardDefinition* definition_ = nullptr;
    Array<BlackboardValue> values_;
    Array<bool> set_flags_;
    std::vector<ObserverEntry> observers_;
    u32 next_observer_ = 1;
    u32 observer_depth_ = 0;

    // Stable key name for each observer (kept parallel to observers_).
    std::vector<std::string> stable_observer_names_;
    bool definition_edit_tracking_ = false;

    std::vector<std::string> last_edit_warnings_;
    std::vector<std::string> derived_key_names_;

    bool sync_tracking_enabled_ = false;
    bool sync_tracked_ = false;
};

// Non-fatal validation. Fills `out_warnings` and returns the same messages.
// Checks: empty key name, duplicate name, missing/invalid type, parent cycle,
// and keys already declared by a parent (the warning names the owner).
[[nodiscard]] std::vector<std::string> validate_definition(const BlackboardDefinition& definition,
                                                           std::vector<std::string>& out_warnings);
[[nodiscard]] std::vector<std::string> validate_definition(const BlackboardDefinition& definition);

} // namespace whale::ai
