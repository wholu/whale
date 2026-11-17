#pragma once

#include "whale/core/Config.h"

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::editor {

// Delta-based undo stack. Commands are recorded already-applied, matching the editor
// model where a gesture mutates first and finalize() captures the after-image.
// Structural edits and PIE are deferred (gizmos/PIE land in M13); this stack covers
// inspector value changes and renames.
class UndoStack {
public:
    static constexpr usize kMaxEntries = 128;
    // Total retained cost of the undo+redo closures. A large scene stores full
    // before/after JSON per entry, so an entry cap alone can reach gigabytes;
    // the oldest undo entry is evicted until the byte budget is met.
    static constexpr usize kMaxBytes = 256u * 1024u * 1024u;

    // Opt-in redirection hooks used only by ScopedUndoIsolation. install_isolation()
    // makes `target` the effective receiver of every operation on this stack and
    // returns an opaque token; remove_isolation() restores the previously saved
    // receiver. A zero token means installation was refused (an undo is applying).
    // Neither hook is touched by ordinary editor code, so default behavior is
    // unchanged when isolation is not used.
    using IsolationToken = u64;

    [[nodiscard]] IsolationToken install_isolation(UndoStack& target);
    // Returns false (and leaves the redirect chain in place) when `token` is not
    // the innermost active isolation, which diagnoses an out-of-order release.
    [[nodiscard]] bool remove_isolation(IsolationToken token) noexcept;
    // Re-points an installed token, e.g. when a guard is moved. Keeps nested
    // records that captured the old target consistent.
    void retarget_isolation(IsolationToken token, UndoStack* target) noexcept;

    // Copy/move deliberately clone only the undo state. A redirect is a property
    // of the live stack instance and must never be copied into another stack.
    UndoStack() = default;
    UndoStack(const UndoStack& other);
    UndoStack& operator=(const UndoStack& other);
    UndoStack(UndoStack&& other) noexcept;
    UndoStack& operator=(UndoStack&& other) noexcept;


    // Undo/Redo completion event).; here in Whale
    // style. Whale identifies objects with stable Entity/u64 ids (no UObject
    // pointers) and has no separate graph-repair / undo-client phases, so firing
    // after the closure and bookkeeping is the timing equivalent.
    enum class CompletionDirection { Undo, Redo };

    // `affected_ids` is a first-seen-ordered, deduplicated list of stable object
    // ids. The observer is opt-in: with no observer installed the v1 behavior is
    // byte-identical. It fires only for a successful undo()/redo(), after the
    // closures have restored values and the stacks/generation were updated, so
    // `applying()` is false when it runs. The callback receives ids owned by the
    // stack and must not retain the span.
    using CompletionObserver =
        std::function<void(CompletionDirection direction, std::span<const u64> affected_ids)>;

    // Observers belong to the live stack a caller invokes undo()/redo() on. Under
    // ScopedUndoIsolation that is the outer stack; the private buffer carries the
    // tagged ids back to it even though its own history is discarded.
    void set_completion_observer(CompletionObserver observer) {
        completion_observer_ = std::move(observer);
    }


    // owner observe a reset, and the owner releases what it had captured on

    // exposes the reset through a TFunction on the trans buffer; Whale exposes
    // it through an observer on the stack that actually owns the history.
    //
    // Fired once for every reset that destroyed entries: `clear()` on this
    // stack (or a stack it redirects to) and a ScopedUndoIsolation release
    // that discarded a non-empty private buffer. The count is the number of
    // entries the reset destroyed, and the observer runs AFTER the
    // destruction, so it sees the emptied stack. Opt-in: with no observer
    // installed every clear() and every release keeps its exact v1 behavior.
    using ResetObserver = std::function<void(usize dropped_entries)>;

    void set_reset_observer(ResetObserver observer) {
        reset_observer_ = std::move(observer);
    }
    [[nodiscard]] bool has_reset_observer() const noexcept {
        return static_cast<bool>(reset_observer_);
    }

    // Fires the installed reset observer. Idempotent-safe: a no-op with no
    // observer installed.
    void notify_reset(usize dropped_entries);

    // `byte_cost` is the approximate retained size of the closures (0 when the
    // caller cannot estimate it). The entry cap still applies.
    void record(std::string name, std::function<void()> undo, std::function<void()> redo,
                usize byte_cost = 0);

    // Additive form for producers that know which stable objects an edit touched.
    // Ids are deduplicated in first-seen order and travel with the entry through
    // undo and redo. Existing `record(...)` call sites are unchanged.
    void record_affected(std::string name, std::function<void()> undo,
                         std::function<void()> redo, std::span<const u64> affected_ids,
                         usize byte_cost = 0);

    [[nodiscard]] bool can_undo() const {
        return forward_ != nullptr ? forward_->can_undo() : !undo_.empty();
    }
    [[nodiscard]] bool can_redo() const {
        return forward_ != nullptr ? forward_->can_redo() : !redo_.empty();
    }
    [[nodiscard]] std::string_view undo_name() const;
    [[nodiscard]] std::string_view redo_name() const;
    [[nodiscard]] bool applying() const {
        return forward_ != nullptr ? forward_->applying() : applying_;
    }
    [[nodiscard]] usize undo_size() const {
        return forward_ != nullptr ? forward_->undo_size() : undo_.size();
    }
    [[nodiscard]] usize redo_size() const {
        return forward_ != nullptr ? forward_->redo_size() : redo_.size();
    }
    [[nodiscard]] usize undo_bytes() const {
        return forward_ != nullptr ? forward_->undo_bytes() : bytes_;
    }

    // Monotonic counter bumped by record(), undo(), redo(), and clear(). Consumers
    // that mirror this stack (the automation endpoint) use it to notice a human
    // edit without hashing or serializing the whole document every frame.
    [[nodiscard]] u64 generation() const {
        return forward_ != nullptr ? forward_->generation() : generation_;
    }

    bool undo();
    bool redo();
    void clear();

private:
    struct Entry {
        std::string name;
        std::function<void()> undo;
        std::function<void()> redo;
        usize byte_cost = 0;
        std::vector<u64> affected_ids;
    };

    // Applies one entry on the stack that actually owns the history (following
    // any isolation redirect) and returns the affected ids of the applied entry.
    // The completion observer is invoked by the public entry point, not here, so
    // it fires once on the observed stack and only after the guard is gone.
    bool undo_impl(std::vector<u64>& affected);
    bool redo_impl(std::vector<u64>& affected);

    struct IsolationRecord {
        IsolationToken token = 0;
        UndoStack* saved = nullptr;
        UndoStack* installed = nullptr;
    };

    std::vector<Entry> undo_;
    std::vector<Entry> redo_;
    bool applying_ = false;
    u64 generation_ = 0;
    usize bytes_ = 0;

    // Non-null only while an opt-in ScopedUndoIsolation is active.
    UndoStack* forward_ = nullptr;
    std::vector<IsolationRecord> isolations_;
    IsolationToken next_isolation_token_ = 0;

    // Never copied or moved: an observer is a property of the live stack instance,
    // like the isolation redirect, not part of the retained undo state.
    CompletionObserver completion_observer_;
    ResetObserver reset_observer_;
    bool notifying_reset_ = false;
};

// FScopedTestTransactionBuffer.

//
// An RAII guard that redirects a live UndoStack into a private buffer for its
// lifetime. On release/destruction the original stack is restored and the private
// buffer (with every retained undo/redo closure) is discarded, so automation and
// editor tests cannot damage the user's undo history.
//
// Constraint: AutomationSession holds its undo as a reference because callers in
// several modules use `.` syntax. Isolation is therefore implemented inside
// UndoStack as a redirection rather than by rebinding that reference.
class ScopedUndoIsolation {
public:
    using RestoreHook = std::function<void()>;

    // `on_restore` runs after the original stack has been restored. AutomationSession
    // uses it to re-base its observed generation; a bare UndoStack needs no hook.
    explicit ScopedUndoIsolation(UndoStack& target, RestoreHook on_restore = {});
    ~ScopedUndoIsolation();

    ScopedUndoIsolation(const ScopedUndoIsolation&) = delete;
    ScopedUndoIsolation& operator=(const ScopedUndoIsolation&) = delete;
    ScopedUndoIsolation(ScopedUndoIsolation&& other) noexcept;
    ScopedUndoIsolation& operator=(ScopedUndoIsolation&& other) noexcept;

    [[nodiscard]] bool active() const noexcept { return active_; }
    [[nodiscard]] UndoStack& private_stack() noexcept { return private_; }
    [[nodiscard]] std::string_view reason() const noexcept { return reason_; }

    // Restores early and drops the private buffer. Idempotent: a second call and
    // the destructor are no-ops.
    void release() noexcept;

private:
    UndoStack* target_ = nullptr;
    UndoStack private_;
    UndoStack::IsolationToken token_ = 0;
    bool active_ = false;
    RestoreHook on_restore_;
    std::string_view reason_ = "inactive";
};

} // namespace whale::editor
