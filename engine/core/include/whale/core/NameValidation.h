#pragma once



// the reserved None name (the FName::IsNone analogue) or to a name its property-bag
// sanitizer would alter. Whale has no such sanitizer, so the historical `valid_name`
// rules (empty / >256 bytes / control characters) stand in for the sanitizer check.
//
// Everything here is opt-in and OFF by default: with the switch off the dispatcher
// returns exactly the historical allow/reject answer, so no existing writer, editor
// gesture or automation command changes behaviour or format. The switch lives in an
// inline function's static storage, giving one process-wide instance without needing
// a new .cpp (and therefore no build-list change).

#include "whale/core/Config.h"

#include <atomic>
#include <string>
#include <string_view>

namespace whale::core {

// Opt-in switch backing set_name_validation_enabled / name_validation_enabled.
// Default off so every existing path keeps its historical behaviour.
inline std::atomic<bool>& name_validation_switch() noexcept {
    static std::atomic<bool> enabled{false};
    return enabled;
}

inline void set_name_validation_enabled(bool enabled) noexcept {
    name_validation_switch().store(enabled, std::memory_order_relaxed);
}

[[nodiscard]] inline bool name_validation_enabled() noexcept {
    return name_validation_switch().load(std::memory_order_relaxed);
}

// Reserved sentinel. the reference's NAME_None compares by exact spelling, so Whale matches
// exactly "None" rather than a case-insensitive or trimmed form.
inline constexpr std::string_view kReservedNoneName = "None";

// Historical rules, factored verbatim out of the automation-private helper so the
// disabled path stays byte-identical. Shared by automation and the opt-in policy.
[[nodiscard]] inline bool valid_name(std::string_view name, std::string& detail) {
    if (name.empty()) {
        detail = "name must not be empty";
        return false;
    }
    if (name.size() > 256u) {
        detail = "name must be at most 256 bytes";
        return false;
    }
    for (const char character : name) {
        if (static_cast<unsigned char>(character) < 0x20u) {
            detail = "name must not contain control characters";
            return false;
        }
    }
    return true;
}

// Full policy. The reserved check is additive: the historical rules
// are still applied first, so the detail string for those failures is unchanged.
[[nodiscard]] inline bool validate_rename(std::string_view name, std::string& detail) {
    if (!valid_name(name, detail)) {
        return false;
    }
    if (name == kReservedNoneName) {
        detail = "name must not be the reserved 'None'";
        return false;
    }
    return true;
}

// Switch-aware automation gate. Automation already validated names before this
// port, so with the switch off this is exactly `valid_name` (byte-identical);
// with it on the full `validate_rename` policy applies.
[[nodiscard]] inline bool name_allowed(std::string_view name, std::string& detail) {
    return name_validation_enabled() ? validate_rename(name, detail)
                                     : valid_name(name, detail);
}

// Switch-aware inspector gate. The inspector historically applied no name
// validation at all, so with the switch off every string is accepted; only an
// opted-in host gets `validate_rename`. Keeping this separate from `name_allowed`
// is what makes the default-off editor path byte-identical.
[[nodiscard]] inline bool rename_allowed(std::string_view name, std::string& detail) {
    if (!name_validation_enabled()) {
        return true;
    }
    return validate_rename(name, detail);
}

// Shared commit seam for a rename, free of editor/UI types so both the inspector
// panel and CPU tests drive the same code. `apply` writes the accepted name,
// `restore` puts the before-image back on refusal, `record` adds the single undo
// entry and `mark_dirty` dirties the document. On refusal none of them runs except
// `restore`, so the name, undo history and dirty flag are all untouched.
//
// A no-op (proposed == before) is also refused without recording anything.
template <typename Apply, typename Restore, typename Record, typename MarkDirty>
[[nodiscard]] bool commit_rename(std::string_view before, std::string_view proposed,
                                 Apply&& apply, Restore&& restore, Record&& record,
                                 MarkDirty&& mark_dirty, std::string* detail = nullptr) {
    if (proposed == before) {
        return false;
    }
    std::string reason;
    if (!rename_allowed(proposed, reason)) {
        restore();
        if (detail != nullptr) {
 *detail = reason;
        }
        return false;
    }
    const std::string after(proposed);
    apply(after);
    record(before, after);
    mark_dirty();
    return true;
}

} // namespace whale::core
