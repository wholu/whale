#pragma once

#include "whale/editor/PropertyMatrix.h"
#include "whale/editor/UndoStack.h"

namespace whale::editor::detail {

// Pure, headless seam for the Property Matrix panel's `changed` event. The ImGui
// panel passes its scratch value and lane mask here; tests drive the same
// function without a window. No UI subsystem is faked.
//
// Gate OFF reproduces the panel's legacy snapshot path exactly: finish the
// previous gesture before beginning a new cell, and write to the already-open
// transaction for a same-cell change.
//
// Gate ON drops that ad-hoc pre-finish entirely. The decision returned by
// begin_cell_edit is authoritative, so a focus-regain `changed` arriving before
// `deactivated` can only write into the live transaction (ReenteredSame) or
// replace the stale one without an undo entry (ReplacedStale); neither can
// create a second undo entry.
//


// Slate inline editor or focus events, so the ImGui changed/deactivated arrival
// order is mapped onto this decision seam; the pure decision is testable
// headlessly and no UI surface is simulated.
inline CellEditDecision apply_property_matrix_changed(PropertyMatrix& matrix, UndoStack& undo,
                                                      usize row, usize column,
                                                      const PropertyInfo& property, u32 lane_mask,
                                                      const void* value, bool& mark_dirty) {
    if (property_matrix_reentry_guard_enabled()) {
        const CellEditDecision decision = matrix.begin_cell_edit(row, column);
        if (decision == CellEditDecision::Started ||
            decision == CellEditDecision::ReenteredSame ||
            decision == CellEditDecision::ReplacedStale) {
            (void)matrix.write_cell_lanes(property, lane_mask, value);
            mark_dirty = true;
        }
        return decision;
    }

    const bool already_editing = matrix.editing() && matrix.edit_row() == row &&
                                 matrix.edit_column() == column;
    if (already_editing) {
        (void)matrix.write_cell_lanes(property, lane_mask, value);
        mark_dirty = true;
        return CellEditDecision::ReenteredSame;
    }
    if (matrix.finish_cell_edit(undo)) {
        mark_dirty = true;
    }
    const CellEditDecision decision = matrix.begin_cell_edit(row, column);
    if (decision) {
        (void)matrix.write_cell_lanes(property, lane_mask, value);
        mark_dirty = true;
    }
    return decision;
}

} // namespace whale::editor::detail
