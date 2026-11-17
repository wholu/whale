#pragma once

#include "whale/editor/MultiEdit.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale {
class Registry;
}

namespace whale::editor {

struct PropertyMatrixRow {
    Entity entity = kInvalidEntity;
    std::string name;
    bool has_component = false;
    bool selected = true;
};

// Explicit outcome of a cell-edit begin under the opt-in focus-reentry guard.
//

// here. That change stops an inline rename editor from asserting when focus is
// regained: a second begin for the SAME cell is a no-op, a begin for a DIFFERENT
// cell while an edit is live retires the stale gesture without history, and a
// refused begin changes nothing. Whale has no Slate inline editor or focus
// events, so the ImGui `changed`/`deactivated` arrival order maps to this pure
// decision seam; no UI subsystem is faked and the decision is headlessly
// testable.
class CellEditDecision {
public:
    enum class Kind : u8 { Refused = 0, Started = 1, ReenteredSame = 2, ReplacedStale = 3 };

    constexpr CellEditDecision(Kind kind = Kind::Refused) noexcept : kind_(kind) {}

    // Implicit bool keeps the legacy `if (begin_cell_edit(...))` / `!...` call
    // sites compiling unchanged; only Refused is false.
    constexpr operator bool() const noexcept { return kind_ != Kind::Refused; }
    [[nodiscard]] constexpr Kind kind() const noexcept { return kind_; }

    friend constexpr bool operator==(CellEditDecision lhs, CellEditDecision rhs) noexcept {
        return lhs.kind_ == rhs.kind_;
    }
    friend constexpr bool operator!=(CellEditDecision lhs, CellEditDecision rhs) noexcept {
        return !(lhs == rhs);
    }
    friend constexpr bool operator==(CellEditDecision lhs, Kind rhs) noexcept {
        return lhs.kind_ == rhs;
    }
    friend constexpr bool operator==(Kind lhs, CellEditDecision rhs) noexcept {
        return rhs == lhs;
    }
    friend constexpr bool operator!=(CellEditDecision lhs, Kind rhs) noexcept {
        return !(lhs == rhs);
    }
    friend constexpr bool operator!=(Kind lhs, CellEditDecision rhs) noexcept {
        return !(rhs == lhs);
    }

    static const CellEditDecision Started;
    static const CellEditDecision ReenteredSame;
    static const CellEditDecision ReplacedStale;
    static const CellEditDecision Refused;

private:
    Kind kind_;
};

inline const CellEditDecision CellEditDecision::Started{CellEditDecision::Kind::Started};
inline const CellEditDecision CellEditDecision::ReenteredSame{
    CellEditDecision::Kind::ReenteredSame};
inline const CellEditDecision CellEditDecision::ReplacedStale{
    CellEditDecision::Kind::ReplacedStale};
inline const CellEditDecision CellEditDecision::Refused{CellEditDecision::Kind::Refused};

// Process-wide diagnostics for the opt-in guard. All counters are left untouched
// while the guard is OFF, so default behavior stays byte-identical.
struct PropertyMatrixReentryStats {
    u64 started = 0;
    u64 same_cell_reentries = 0;
    u64 stale_replacements = 0;
    u64 refusals = 0;
};

using PropertyMatrixReentryObserver = void (*)(usize old_row, usize old_column, usize new_row,
                                               usize new_column);

namespace property_matrix_detail {
inline bool& guard_state() noexcept {
    static bool enabled = false;
    return enabled;
}
inline PropertyMatrixReentryStats& stats_state() noexcept {
    static PropertyMatrixReentryStats stats;
    return stats;
}
inline PropertyMatrixReentryObserver& observer_state() noexcept {
    static PropertyMatrixReentryObserver observer = nullptr;
    return observer;
}
} // namespace property_matrix_detail

[[nodiscard]] inline bool property_matrix_reentry_guard_enabled() noexcept {
    return property_matrix_detail::guard_state();
}
inline void set_property_matrix_reentry_guard(bool enabled) noexcept {
    property_matrix_detail::guard_state() = enabled;
}
[[nodiscard]] inline const PropertyMatrixReentryStats& property_matrix_reentry_stats() noexcept {
    return property_matrix_detail::stats_state();
}
// Full reset: clears all four counters AND the one-shot observer so an episode
// cannot leak into the next test or editor session.
inline void reset_property_matrix_reentry_stats() noexcept {
    property_matrix_detail::stats_state() = PropertyMatrixReentryStats{};
    property_matrix_detail::observer_state() = nullptr;
}
inline void set_property_matrix_reentry_observer(PropertyMatrixReentryObserver observer) noexcept {
    property_matrix_detail::observer_state() = observer;
}
[[nodiscard]] inline PropertyMatrixReentryObserver property_matrix_reentry_observer() noexcept {
    return property_matrix_detail::observer_state();
}

// Virtualized objects x properties grid. Rows are the selected entities, columns are
// pinned reflected properties of one common component type. The widget lives in
// PropertyMatrixPanel.cpp; this class owns selection, filtering, pinning, and the
// one-transaction cell edit so all of it is testable without a window.
class PropertyMatrix {
public:
    static constexpr u32 kMaxDefaultColumns = 8;
    static constexpr u32 kFallbackColumns = 6;
    static constexpr u32 kInvalidRow = 0xFFFFFFFFu;

    PropertyMatrix() = default;

    // `type` may be kInvalidComponentTypeId to pick the common component with the most
    // properties. A type that is not common to every entity produces a read-only matrix
    // with an explanation, matching the mixed-component-type rule.
    [[nodiscard]] static PropertyMatrix build(Registry& registry,
                                              std::span<const Entity> entities,
                                              ComponentTypeId type = kInvalidComponentTypeId);

    [[nodiscard]] bool valid() const { return valid_; }
    [[nodiscard]] bool editable() const { return editable_; }
    [[nodiscard]] const std::string& readonly_reason() const { return readonly_reason_; }

    [[nodiscard]] ComponentTypeId type() const { return type_; }
    [[nodiscard]] const ReflectedComponentInfo* component() const { return component_; }
    [[nodiscard]] const TypeInfo* type_info() const { return type_info_; }

    [[nodiscard]] usize row_count() const { return rows_.size(); }
    [[nodiscard]] const PropertyMatrixRow& row(usize index) const;
    [[nodiscard]] Entity entity(usize index) const;

    [[nodiscard]] usize candidate_count() const { return candidates_.size(); }
    [[nodiscard]] const PropertyInfo& candidate(usize index) const;
    [[nodiscard]] bool pinned(usize candidate) const;
    void toggle_pinned(usize candidate);

    void set_column_filter(std::string_view filter);
    [[nodiscard]] const std::string& column_filter() const { return column_filter_; }
    [[nodiscard]] bool candidate_matches(usize candidate) const;
    // Pinned candidates that match the current column filter.
    [[nodiscard]] std::vector<u32> visible_columns() const;

    void set_row_filter(std::string_view filter);
    [[nodiscard]] const std::string& row_filter() const { return row_filter_; }
    [[nodiscard]] std::vector<u32> visible_rows() const;
    [[nodiscard]] u32 visible_count() const;

    [[nodiscard]] bool row_selected(usize index) const;
    void select_all_visible();
    void clear_selection();
    // `range` uses visible positions, so a shift-click skips rows hidden by the filter.
    void select_row(usize index, bool toggle, bool range);
    [[nodiscard]] std::vector<u32> selected_rows() const;
    [[nodiscard]] std::vector<Entity> selected_entities() const;

    // True when the rows that have the component disagree on this property. Header
    // labels append an em dash while a column is mixed.
    [[nodiscard]] bool column_mixed(usize candidate) const;

    // Cell edit: the widget edits a scratch copy, then writes it here. The first write of
    // a gesture opens a MultiEditTransaction; finish records one undo entry for every
    // target. A selected row edits every selected row; an unselected row edits only itself.
    // The process-wide guard (default OFF) turns this into the explicit reentry decision;
    // the implicit bool conversion keeps gate-off call sites source-compatible.
    [[nodiscard]] CellEditDecision begin_cell_edit(usize row, usize candidate);
    usize write_cell_value(const PropertyInfo& property, const void* value);
    usize write_cell_lanes(const PropertyInfo& property, u32 lane_mask, const void* value);
    bool finish_cell_edit(UndoStack& undo);
    void cancel_cell_edit();
    [[nodiscard]] bool editing() const { return editing_; }
    [[nodiscard]] u32 edit_row() const { return edit_row_; }
    [[nodiscard]] u32 edit_column() const { return edit_column_; }
    [[nodiscard]] u32 edit_target_count() const { return static_cast<u32>(edit_set_.size()); }

private:
    void pin_default_columns();
    // Shared target binding for both the legacy and guarded paths. It validates

    // transaction, so a Refused decision cannot disturb a live edit.
    [[nodiscard]] bool resolve_cell_targets(usize row, usize candidate,
                                            std::vector<Entity>& targets, MultiEditSet& set) const;

    Registry* registry_ = nullptr;
    ComponentTypeId type_ = kInvalidComponentTypeId;
    const ReflectedComponentInfo* component_ = nullptr;
    const TypeInfo* type_info_ = nullptr;
    std::vector<PropertyMatrixRow> rows_;
    std::vector<const PropertyInfo*> candidates_;
    std::vector<bool> pinned_;
    MultiEditSet compare_set_;
    std::string column_filter_;
    std::string row_filter_;
    std::string readonly_reason_;
    bool valid_ = false;
    bool editable_ = false;
    u32 anchor_ = kInvalidRow;

    MultiEditSet edit_set_;
    MultiEditTransaction edit_tx_;
    u32 edit_row_ = kInvalidRow;
    u32 edit_column_ = kInvalidRow;
    bool editing_ = false;
};

} // namespace whale::editor
