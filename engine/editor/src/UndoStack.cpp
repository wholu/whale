#include "whale/editor/UndoStack.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace whale::editor {
namespace {

// Rule-of-zero guard: leaves the stack usable even if a user closure throws.
struct ApplyingGuard {
    bool& flag;
    explicit ApplyingGuard(bool& value) : flag(value) { flag = true; }
    ~ApplyingGuard() { flag = false; }
    ApplyingGuard(const ApplyingGuard&) = delete;
    ApplyingGuard& operator=(const ApplyingGuard&) = delete;
};

} // namespace

UndoStack::UndoStack(const UndoStack& other)
    : undo_(other.undo_), redo_(other.redo_), applying_(other.applying_), generation_(other.generation_),
      bytes_(other.bytes_) {}

UndoStack& UndoStack::operator=(const UndoStack& other) {
    if (this == &other) {
        return *this;
    }
    undo_ = other.undo_;
    redo_ = other.redo_;
    applying_ = other.applying_;
    generation_ = other.generation_;
    bytes_ = other.bytes_;
    forward_ = nullptr;
    isolations_.clear();
    next_isolation_token_ = 0;
    return *this;
}

UndoStack::UndoStack(UndoStack&& other) noexcept
    : undo_(std::move(other.undo_)), redo_(std::move(other.redo_)), applying_(other.applying_),
      generation_(other.generation_), bytes_(other.bytes_) {
    other.applying_ = false;
    other.forward_ = nullptr;
    other.isolations_.clear();
    other.next_isolation_token_ = 0;
}

UndoStack& UndoStack::operator=(UndoStack&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    undo_ = std::move(other.undo_);
    redo_ = std::move(other.redo_);
    applying_ = other.applying_;
    generation_ = other.generation_;
    bytes_ = other.bytes_;
    other.applying_ = false;
    forward_ = nullptr;
    isolations_.clear();
    next_isolation_token_ = 0;
    other.isolations_.clear();
    other.next_isolation_token_ = 0;
    return *this;
}

UndoStack::IsolationToken UndoStack::install_isolation(UndoStack& target) {
    // Never interpose while a closure is running: the applying flag belongs to
    // the stack currently receiving operations, which applying() resolves.
    // A self-target would recurse forever in every forwarded call.
    if (&target == this || applying()) {
        return 0;
    }
    const IsolationToken token = ++next_isolation_token_;
    isolations_.push_back(IsolationRecord{token, forward_, &target});
    forward_ = &target;
    return token;
}

bool UndoStack::remove_isolation(IsolationToken token) noexcept {
    if (token == 0 || isolations_.empty()) {
        return false;
    }
    const auto found = std::find_if(isolations_.begin(), isolations_.end(),
                                    [token](const IsolationRecord& record) { return record.token == token; });
    if (found == isolations_.end()) {
        return false;
    }
    const auto next = std::next(found);
    if (next != isolations_.end()) {
        // Out-of-order release. Keep the innermost redirect intact, repair any
        // nested record that captured the redirect being removed, and report the
        // violation so the guard can surface it through reason().
        UndoStack* const restored = found->saved;
        UndoStack* const removed = found->installed;
        for (auto later = next; later != isolations_.end(); ++later) {
            if (later->saved == removed) {
                later->saved = restored;
            }
        }
        isolations_.erase(found);
        return false;
    }
    forward_ = found->saved;
    isolations_.pop_back();
    return true;
}

void UndoStack::retarget_isolation(IsolationToken token, UndoStack* target) noexcept {
    const auto found = std::find_if(isolations_.begin(), isolations_.end(),
                                    [token](const IsolationRecord& record) { return record.token == token; });
    if (found == isolations_.end()) {
        return;
    }
    UndoStack* const previous = found->installed;
    found->installed = target;
    for (auto later = std::next(found); later != isolations_.end(); ++later) {
        if (later->saved == previous) {
            later->saved = target;
        }
    }
    if (forward_ == previous) {
        forward_ = target;
    }
}

ScopedUndoIsolation::ScopedUndoIsolation(UndoStack& target, RestoreHook on_restore)
    : target_(&target), on_restore_(std::move(on_restore)) {
    token_ = target.install_isolation(private_);
    active_ = token_ != 0;
    reason_ = active_ ? std::string_view("active") : std::string_view("refused: undo is applying");
}

ScopedUndoIsolation::~ScopedUndoIsolation() {
    release();
}

ScopedUndoIsolation::ScopedUndoIsolation(ScopedUndoIsolation&& other) noexcept
    : target_(other.target_), private_(std::move(other.private_)), token_(other.token_),
      active_(other.active_), on_restore_(std::move(other.on_restore_)), reason_(other.reason_) {
    if (active_ && target_ != nullptr) {
        target_->retarget_isolation(token_, &private_);
    }
    other.active_ = false;
    other.token_ = 0;
    other.target_ = nullptr;
    other.reason_ = std::string_view("moved-from");
}

ScopedUndoIsolation& ScopedUndoIsolation::operator=(ScopedUndoIsolation&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    release();
    target_ = other.target_;
    private_ = std::move(other.private_);
    token_ = other.token_;
    active_ = other.active_;
    on_restore_ = std::move(other.on_restore_);
    reason_ = other.reason_;
    if (active_ && target_ != nullptr) {
        target_->retarget_isolation(token_, &private_);
    }
    other.active_ = false;
    other.token_ = 0;
    other.target_ = nullptr;
    other.reason_ = std::string_view("moved-from");
    return *this;
}

void ScopedUndoIsolation::release() noexcept {
    if (!active_) {
        return;
    }
    active_ = false;
    const bool restored = target_->remove_isolation(token_);
    token_ = 0;
    reason_ = restored ? std::string_view("released") : std::string_view("released out of order");
    if (!restored) {
        return;
    }
    // Discard the private buffer and every retained closure it owns. An owner
    // that installed a reset observer on the outer stack learns about it, so
    // the same rule fires on a discarded isolation buffer as on clear().
    const usize discarded = private_.undo_size() + private_.redo_size();
    private_.clear();
    if (discarded != 0) {
        target_->notify_reset(discarded);
    }
    if (on_restore_) {
        on_restore_();
    }
}

void UndoStack::record(std::string name, std::function<void()> undo, std::function<void()> redo,
                       usize byte_cost) {
    record_affected(std::move(name), std::move(undo), std::move(redo), {}, byte_cost);
}

void UndoStack::record_affected(std::string name, std::function<void()> undo,
                                std::function<void()> redo, std::span<const u64> affected_ids,
                                usize byte_cost) {
    if (forward_ != nullptr) {
        forward_->record_affected(std::move(name), std::move(undo), std::move(redo), affected_ids,
                                  byte_cost);
        return;
    }
    if (!undo || !redo) {
        return;
    }
    // Redo entries are discarded with their retained cost.
    for (const Entry& entry : redo_) {
        bytes_ -= (std::min)(bytes_, entry.byte_cost);
    }
    redo_.clear();
    Entry entry;
    entry.name = std::move(name);
    entry.undo = std::move(undo);
    entry.redo = std::move(redo);
    entry.byte_cost = byte_cost;
    // Canonicalize once, at record time: undo and redo then report exactly the
    // same ids in first-seen order without paying for dedup during application.
    entry.affected_ids.reserve(affected_ids.size());
    for (u64 id : affected_ids) {
        if (std::find(entry.affected_ids.begin(), entry.affected_ids.end(), id) ==
            entry.affected_ids.end()) {
            entry.affected_ids.push_back(id);
        }
    }
    bytes_ += byte_cost;
    undo_.push_back(std::move(entry));
    // Keep at least the newest entry even when it alone exceeds the byte budget;
    // dropping it would silently make the last edit un-undoable.
    while (undo_.size() > kMaxEntries || (bytes_ > kMaxBytes && undo_.size() > 1)) {
        bytes_ -= (std::min)(bytes_, undo_.front().byte_cost);
        undo_.erase(undo_.begin());
    }
    ++generation_;
}

std::string_view UndoStack::undo_name() const {
    if (forward_ != nullptr) {
        return forward_->undo_name();
    }
    return undo_.empty() ? std::string_view{} : std::string_view(undo_.back().name);
}

std::string_view UndoStack::redo_name() const {
    if (forward_ != nullptr) {
        return forward_->redo_name();
    }
    return redo_.empty() ? std::string_view{} : std::string_view(redo_.back().name);
}

bool UndoStack::undo_impl(std::vector<u64>& affected) {
    if (forward_ != nullptr) {
        return forward_->undo_impl(affected);
    }
    if (undo_.empty() || applying_) {
        return false;
    }
    ApplyingGuard guard(applying_);
    Entry entry = std::move(undo_.back());
    undo_.pop_back();
    // Copy rather than move: the entry keeps its ids while parked on the redo
    // stack, so a later redo reports the same set.
    affected = entry.affected_ids;
    entry.undo();
    redo_.push_back(std::move(entry));
    ++generation_;
    return true;
}

bool UndoStack::redo_impl(std::vector<u64>& affected) {
    if (forward_ != nullptr) {
        return forward_->redo_impl(affected);
    }
    if (redo_.empty() || applying_) {
        return false;
    }
    ApplyingGuard guard(applying_);
    Entry entry = std::move(redo_.back());
    redo_.pop_back();
    affected = entry.affected_ids;
    entry.redo();
    undo_.push_back(std::move(entry));
    ++generation_;
    return true;
}

bool UndoStack::undo() {
    std::vector<u64> affected;
    if (!undo_impl(affected)) {
        return false;
    }
    // undo_impl has returned, so its ApplyingGuard is gone: `applying()` is false
    // here and every restored value is already in place.
    if (completion_observer_) {
        completion_observer_(CompletionDirection::Undo, affected);
    }
    return true;
}

bool UndoStack::redo() {
    std::vector<u64> affected;
    if (!redo_impl(affected)) {
        return false;
    }
    if (completion_observer_) {
        completion_observer_(CompletionDirection::Redo, affected);
    }
    return true;
}

void UndoStack::notify_reset(usize dropped_entries) {
    // An observer may not be replaced from inside itself; a re-entrant
    // installation would silently swallow later resets, so refuse it.
    if (!reset_observer_ || notifying_reset_) {
        return;
    }
    notifying_reset_ = true;
    // Copy the observer first: an observer that clears its own installation
    // must not leave a partially-destroyed callable behind.
    const ResetObserver observer = reset_observer_;
    observer(dropped_entries);
    notifying_reset_ = false;
}

void UndoStack::clear() {
    if (forward_ != nullptr) {
        forward_->clear();
        return;
    }
    const usize dropped = undo_.size() + redo_.size();
    undo_.clear();
    redo_.clear();
    bytes_ = 0;
    ++generation_;
    // Fire after the destruction so the observer sees the emptied stack, and
    // only when something was actually dropped, so an idle clear is silent.
    if (dropped != 0) {
        notify_reset(dropped);
    }
}

} // namespace whale::editor
