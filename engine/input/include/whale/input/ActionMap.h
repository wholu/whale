#pragma once

#include "whale/core/Config.h"
#include "whale/input/InputSource.h"

#include <atomic>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::input {

// ---------------------------------------------------------------------------
// (UInputMappingContext must
// call Modify() on in-place key-mapping edits and rebuild consumers) was read

// EnhancedInput rebuild manager, so a single revision bump plus a same-pointer
// InputSystem rearm is the analogue. The only shipped reader of revision() is
// the replay `INP1` verifier (engine/game/ReplayTape.cpp plus tests/docs); the
// directly observable benefit is the consumer rearm clearing stale down/repeat/
// consume flags. Default OFF keeps every legacy revision value and byte.
// ---------------------------------------------------------------------------

// Ordered collection of named actions. Order is preserved across serialization
// so generated binding files stay stable. Lookup is linear over a small number
// of actions; the compiled input system evaluates them every frame.
class ActionMap {
public:
    ActionMap();

    // Adds an action, or returns the existing action with the same name.
    [[nodiscard]] ActionDef* add_action(std::string_view name, ActionKind kind = ActionKind::Button);
    bool remove_action(std::string_view name);
    void clear();

    [[nodiscard]] ActionDef* find(std::string_view name);
    [[nodiscard]] const ActionDef* find(std::string_view name) const;
    [[nodiscard]] usize index_of(std::string_view name) const;

    [[nodiscard]] const std::vector<ActionDef>& actions() const noexcept { return actions_; }
    [[nodiscard]] std::vector<ActionDef>& actions() noexcept { return actions_; }
    [[nodiscard]] usize size() const noexcept { return actions_.size(); }
    [[nodiscard]] bool empty() const noexcept { return actions_.empty(); }

    // Revision is settled on read: edits made directly through a live
    // ActionDef* (the bind* helpers live in InputSource.cpp and cannot report
    // back to the map) are reconciled here under the opt-in gate.
    [[nodiscard]] u64 revision() const noexcept {
        if (rebind_tracking_enabled()) {
            reconcile_direct_edits();
        }
        return revision_;
    }

    // ---- opt-in in-place rebind tracking ---------------
    // Process-wide switch, default OFF. OFF keeps legacy revision values,
    // binding order and serialized bytes unchanged. ON marks a real binding
    // edit dirty BEFORE it is applied and bumps revision exactly once for it;
    // identical writes, empty clears and missing removals stay silent.
    static void set_rebind_tracking_enabled(bool enabled) noexcept {
        rebind_enabled_.store(enabled, std::memory_order_relaxed);
        // Escalate the epoch so a map assembled while the gate was off cannot
        // be mistaken for carrying pending direct edits when it turns on.
        gate_epoch_.fetch_add(1u, std::memory_order_relaxed);
    }
    [[nodiscard]] static bool rebind_tracking_enabled() noexcept {
        return rebind_enabled_.load(std::memory_order_relaxed);
    }

    using DirtyObserver = void (*)(std::string_view action, u64 revision) noexcept;
    static void set_dirty_observer(DirtyObserver observer) noexcept { dirty_observer_ = observer; }
    [[nodiscard]] static DirtyObserver dirty_observer() noexcept { return dirty_observer_; }
    [[nodiscard]] static u64 dirty_events() noexcept { return dirty_events_.load(std::memory_order_relaxed); }
    [[nodiscard]] static u64 no_op_silences() noexcept {
        return no_op_silences_.load(std::memory_order_relaxed);
    }
    // Resets the diagnostics and observer, leaves the switch as-is.
    static void reset_rebind_counters() noexcept {
        dirty_events_.store(0u, std::memory_order_relaxed);
        no_op_silences_.store(0u, std::memory_order_relaxed);
        dirty_observer_ = nullptr;
    }

    // Settles pending direct bind* edits eagerly. A no-op when the gate is off;
    // revision() calls the same reconciliation lazily.
    void flush_direct_edits() const noexcept {
        if (rebind_tracking_enabled()) {
            reconcile_direct_edits();
        }
    }

    // Runtime rebinding. Indices are into ActionDef::bindings / chords.
    bool set_binding(std::string_view action, usize index, InputSource source,
                     Modifiers modifiers = ModifierNone);
    bool add_binding(std::string_view action, InputSource source, Modifiers modifiers = ModifierNone);
    bool remove_binding(std::string_view action, usize index);
    bool clear_bindings(std::string_view action);
    bool swap_bindings(std::string_view action, usize first, usize second);

    // Installs the built-in gameplay bindings (move/look/jump/fire/...).
    // Existing actions with the same names are replaced.
    void install_defaults();

    // Versioned little-endian binary format. Deserialization validates every
    // length and value before mutating the map; on failure the map is untouched.
    [[nodiscard]] bool serialize(std::vector<u8>& output) const;
    bool deserialize(std::span<const u8> data, std::string* error = nullptr);

    [[nodiscard]] bool save_to_file(const std::string& path, std::string* error = nullptr) const;
    [[nodiscard]] bool load_from_file(const std::string& path, std::string* error = nullptr);

    static constexpr u32 kMagic = 0x494E5045u; // "EPNI" little-endian
    static constexpr u16 kVersion = 1;

private:
    void bump_revision() noexcept { ++revision_; }

    // Marks a real edit dirty before it is applied. Gate OFF is the legacy
    // single bump. During install_defaults() individual edits are coalesced
    // (bulk_edit_) into one bump at the end instead of one per add_action.
    void mark_edited(std::string_view action) noexcept;
    void mark_no_op() noexcept;
    // Observed binding/chord counts, used only to notice edits made through a
    // live ActionDef*. Kept sized to actions_ even while the gate is off so
    // reconciliation never allocates inside the noexcept revision() path.
    void reconcile_direct_edits() const noexcept;
    void sync_observed_shape() const noexcept;

    inline static std::atomic<bool> rebind_enabled_{false};
    inline static std::atomic<u64> gate_epoch_{0};
    inline static std::atomic<u64> dirty_events_{0};
    inline static std::atomic<u64> no_op_silences_{0};
    inline static DirtyObserver dirty_observer_ = nullptr;

    std::vector<ActionDef> actions_;
    // revision_ is written by the const reconciliation path: only the
    // bookkeeping of a direct bind is deferred until the revision is read.
    mutable u64 revision_ = 1;
    mutable std::vector<std::pair<usize, usize>> observed_shape_;
    mutable u64 observed_gate_epoch_ = 0;
    mutable bool bulk_edit_ = false;
};

} // namespace whale::input
