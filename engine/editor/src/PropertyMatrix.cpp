#include "whale/editor/PropertyMatrix.h"

#include "whale/core/Log.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"

#include <algorithm>
#include <cctype>
#include <string>

namespace whale::editor {
namespace {

char lower_ascii(char value) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(value)));
}

bool contains_case_insensitive(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) {
        return true;
    }
    if (needle.size() > haystack.size()) {
        return false;
    }
    for (usize start = 0; start + needle.size() <= haystack.size(); ++start) {
        bool match = true;
        for (usize offset = 0; offset < needle.size(); ++offset) {
            if (lower_ascii(haystack[start + offset]) != lower_ascii(needle[offset])) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

} // namespace

PropertyMatrix PropertyMatrix::build(Registry& registry, std::span<const Entity> entities,
                                     ComponentTypeId type) {
    PropertyMatrix matrix;
    matrix.registry_ = &registry;

    std::vector<Entity> live;
    live.reserve(entities.size());
    for (Entity entity : entities) {
        if (entity != kInvalidEntity && registry.valid(entity)) {
            live.push_back(entity);
        }
    }
    if (live.empty()) {
        matrix.readonly_reason_ = "No entities selected.";
        return matrix;
    }

    const std::vector<const ReflectedComponentInfo*> common = common_components(registry, live);
    if (type == kInvalidComponentTypeId) {
        const ReflectedComponentInfo* best = nullptr;
        usize best_properties = 0;
        for (const ReflectedComponentInfo* info : common) {
            if (info->type_info == nullptr) {
                continue;
            }
            if (info->type_info->properties.size() > best_properties) {
                best = info;
                best_properties = info->type_info->properties.size();
            }
        }
        if (best == nullptr && !common.empty()) {
            best = common.front();
        }
        if (best == nullptr) {
            matrix.readonly_reason_ = "Selection has no common component type.";
            return matrix;
        }
        matrix.component_ = best;
        matrix.type_ = best->type;
    } else {
        matrix.component_ = TypeRegistry::instance().component(type);
        matrix.type_ = type;
        if (matrix.component_ == nullptr) {
            matrix.readonly_reason_ = "Component type is not reflected.";
            return matrix;
        }
    }
    matrix.type_info_ = matrix.component_->type_info;

    matrix.rows_.reserve(live.size());
    usize missing = 0;
    std::vector<Entity> with_component;
    for (Entity entity : live) {
        PropertyMatrixRow row;
        row.entity = entity;
        const NameComponent* name = registry.try_get<NameComponent>(entity);
        row.name = (name != nullptr && !name->name.empty()) ? name->name
                                                            : "Entity " + std::to_string(entity);
        row.has_component = matrix.component_->has != nullptr &&
                            matrix.component_->has(registry, entity);
        if (!row.has_component) {
            ++missing;
        } else {
            with_component.push_back(entity);
        }
        matrix.rows_.push_back(std::move(row));
    }

    // Stable name order makes the table and the shift-click range deterministic.
    std::stable_sort(matrix.rows_.begin(), matrix.rows_.end(),
                     [](const PropertyMatrixRow& a, const PropertyMatrixRow& b) {
                         return a.name < b.name;
                     });

    matrix.valid_ = true;
    matrix.editable_ = missing == 0 && matrix.type_info_ != nullptr &&
                       !matrix.type_info_->properties.empty();
    if (matrix.type_info_ == nullptr) {
        matrix.readonly_reason_ = "Component has no reflected type information.";
    } else if (matrix.type_info_->properties.empty()) {
        matrix.readonly_reason_ = "Component has no reflected properties.";
    } else if (missing != 0) {
        matrix.readonly_reason_ = std::to_string(missing) + " of " +
                                  std::to_string(matrix.rows_.size()) +
                                  " selected entities lack " +
                                  std::string(matrix.component_->name) + ".";
    }

    if (matrix.type_info_ != nullptr) {
        matrix.candidates_.reserve(matrix.type_info_->properties.size());
        for (const PropertyInfo& property : matrix.type_info_->properties) {
            matrix.candidates_.push_back(&property);
        }
    }
    matrix.compare_set_ =
        MultiEditSet::bind(registry, with_component, *matrix.component_);
    matrix.pin_default_columns();
    return matrix;
}

const PropertyMatrixRow& PropertyMatrix::row(usize index) const {
    static const PropertyMatrixRow empty;
    return index < rows_.size() ? rows_[index] : empty;
}

Entity PropertyMatrix::entity(usize index) const {
    return index < rows_.size() ? rows_[index].entity : kInvalidEntity;
}

const PropertyInfo& PropertyMatrix::candidate(usize index) const {
    static const PropertyInfo empty{};
    return index < candidates_.size() ? *candidates_[index] : empty;
}

bool PropertyMatrix::pinned(usize candidate) const {
    return candidate < pinned_.size() && pinned_[candidate];
}

void PropertyMatrix::toggle_pinned(usize candidate) {
    if (candidate < pinned_.size()) {
        pinned_[candidate] = !pinned_[candidate];
    }
}

void PropertyMatrix::set_column_filter(std::string_view filter) {
    column_filter_.assign(filter);
}

bool PropertyMatrix::candidate_matches(usize candidate) const {
    if (candidate >= candidates_.size()) {
        return false;
    }
    const PropertyInfo& property = *candidates_[candidate];
    return contains_case_insensitive(property.name, column_filter_) ||
           contains_case_insensitive(property.category, column_filter_);
}

std::vector<u32> PropertyMatrix::visible_columns() const {
    std::vector<u32> columns;
    for (u32 index = 0; index < candidates_.size(); ++index) {
        if (pinned(index) && candidate_matches(index)) {
            columns.push_back(index);
        }
    }
    return columns;
}

void PropertyMatrix::set_row_filter(std::string_view filter) {
    row_filter_.assign(filter);
}

std::vector<u32> PropertyMatrix::visible_rows() const {
    std::vector<u32> visible;
    for (u32 index = 0; index < rows_.size(); ++index) {
        if (contains_case_insensitive(rows_[index].name, row_filter_)) {
            visible.push_back(index);
        }
    }
    return visible;
}

u32 PropertyMatrix::visible_count() const {
    u32 count = 0;
    for (const PropertyMatrixRow& row : rows_) {
        if (contains_case_insensitive(row.name, row_filter_)) {
            ++count;
        }
    }
    return count;
}

bool PropertyMatrix::row_selected(usize index) const {
    return index < rows_.size() && rows_[index].selected;
}

void PropertyMatrix::select_all_visible() {
    for (u32 index : visible_rows()) {
        rows_[index].selected = true;
    }
}

void PropertyMatrix::clear_selection() {
    for (PropertyMatrixRow& row : rows_) {
        row.selected = false;
    }
    anchor_ = kInvalidRow;
}

void PropertyMatrix::select_row(usize index, bool toggle, bool range) {
    if (index >= rows_.size()) {
        return;
    }

    if (range && anchor_ != kInvalidRow) {
        const std::vector<u32> visible = visible_rows();
        const auto clicked = std::find(visible.begin(), visible.end(), static_cast<u32>(index));
        const auto anchor = std::find(visible.begin(), visible.end(), anchor_);
        if (clicked != visible.end() && anchor != visible.end()) {
            if (!toggle) {
                for (PropertyMatrixRow& row : rows_) {
                    row.selected = false;
                }
            }
            const usize first = static_cast<usize>(std::min(clicked, anchor) - visible.begin());
            const usize last = static_cast<usize>(std::max(clicked, anchor) - visible.begin());
            for (usize position = first; position <= last; ++position) {
                rows_[visible[position]].selected = true;
            }
            return;
        }
    }

    if (toggle) {
        rows_[index].selected = !rows_[index].selected;
        anchor_ = static_cast<u32>(index);
        return;
    }

    for (PropertyMatrixRow& row : rows_) {
        row.selected = false;
    }
    rows_[index].selected = true;
    anchor_ = static_cast<u32>(index);
}

std::vector<u32> PropertyMatrix::selected_rows() const {
    std::vector<u32> selected;
    for (u32 index = 0; index < rows_.size(); ++index) {
        if (rows_[index].selected) {
            selected.push_back(index);
        }
    }
    return selected;
}

std::vector<Entity> PropertyMatrix::selected_entities() const {
    std::vector<Entity> selected;
    for (u32 index : selected_rows()) {
        selected.push_back(rows_[index].entity);
    }
    return selected;
}

bool PropertyMatrix::column_mixed(usize candidate_index) const {
    if (candidate_index >= candidates_.size() || compare_set_.size() < 2) {
        return false;
    }
    const PropertyCompare state = compare_set_.compare(*candidates_[candidate_index]);
    return state.supported && !state.uniform;
}

bool PropertyMatrix::resolve_cell_targets(usize row_index, usize candidate_index,
                                          std::vector<Entity>& targets, MultiEditSet& set) const {
    if (!editable_ || row_index >= rows_.size() || candidate_index >= candidates_.size() ||
        registry_ == nullptr || component_ == nullptr) {
        return false;
    }

    targets.clear();
    if (rows_[row_index].selected) {
        for (u32 selected : selected_rows()) {
            if (rows_[selected].has_component) {
                targets.push_back(rows_[selected].entity);
            }
        }
    } else if (rows_[row_index].has_component) {
        targets.push_back(rows_[row_index].entity);
    }
    if (targets.empty()) {
        return false;
    }

    set = MultiEditSet::bind(*registry_, targets, *component_);
    return set.size() == targets.size();
}

CellEditDecision PropertyMatrix::begin_cell_edit(usize row_index, usize candidate_index) {
    if (!property_matrix_reentry_guard_enabled()) {
        // Legacy path, byte-for-byte behavior: an active edit (same cell or
        // different cell) is simply refused, no diagnostics and no counters.
        if (editing_) {
            return CellEditDecision::Refused;
        }
        std::vector<Entity> targets;
        MultiEditSet set;
        if (!resolve_cell_targets(row_index, candidate_index, targets, set) ||
            !edit_tx_.begin(set)) {
            return CellEditDecision::Refused;
        }
        edit_set_ = std::move(set);
        edit_row_ = static_cast<u32>(row_index);
        edit_column_ = static_cast<u32>(candidate_index);
        editing_ = true;
        return CellEditDecision::Started;
    }

    PropertyMatrixReentryStats& stats = property_matrix_detail::stats_state();

    // Same-cell focus regain: a pure no-op; the live transaction and its
    // baseline stay untouched and no diagnostic is emitted.
    if (editing_ && row_index == edit_row_ && candidate_index == edit_column_) {
        ++stats.same_cell_reentries;
        return CellEditDecision::ReenteredSame;
    }

    // Validate the new target BEFORE touching the live edit so a refusal leaves
    // every byte of state (including the active transaction) unchanged.
    std::vector<Entity> targets;
    MultiEditSet set;
    if (!resolve_cell_targets(row_index, candidate_index, targets, set)) {
        ++stats.refusals;
        return CellEditDecision::Refused;
    }

    const bool replacing = editing_;
    u32 old_row = kInvalidRow;
    u32 old_column = kInvalidRow;
    if (replacing) {
        old_row = edit_row_;
        old_column = edit_column_;
        // Exactly one diagnostic per stale replacement, naming both targets.
        WHALE_LOG_WARN("editor.property_matrix",
                       "stale cell edit (row {}, column {}) replaced by (row {}, column {})",
                       old_row, old_column, row_index, candidate_index);
        // cancel() restores every target baseline with no undo entry or dirty.
        cancel_cell_edit();
    }

    if (!edit_tx_.begin(set)) {
        ++stats.refusals;
        return CellEditDecision::Refused;
    }
    edit_set_ = std::move(set);
    edit_row_ = static_cast<u32>(row_index);
    edit_column_ = static_cast<u32>(candidate_index);
    editing_ = true;

    if (!replacing) {
        ++stats.started;
        return CellEditDecision::Started;
    }

    ++stats.stale_replacements;
    if (const PropertyMatrixReentryObserver observer = property_matrix_reentry_observer()) {
        observer(old_row, old_column, row_index, candidate_index);
    }
    return CellEditDecision::ReplacedStale;
}

usize PropertyMatrix::write_cell_value(const PropertyInfo& property, const void* value) {
    return write_cell_lanes(property, 0xFFFFFFFFu, value);
}

usize PropertyMatrix::write_cell_lanes(const PropertyInfo& property, u32 lane_mask,
                                       const void* value) {
    if (!editing_ || edit_column_ >= candidates_.size()) {
        return 0;
    }
    const PropertyInfo& edited = *candidates_[edit_column_];
    if (property.offset != edited.offset || property.kind != edited.kind) {
        return 0;
    }
    return edit_tx_.write_lanes(edited, lane_mask, value);
}

bool PropertyMatrix::finish_cell_edit(UndoStack& undo) {
    if (!editing_) {
        return false;
    }
    const std::string label =
        edit_column_ < candidates_.size() ? std::string(candidates_[edit_column_]->name)
                                          : std::string("value");
    const bool recorded = edit_tx_.commit(undo, label);
    editing_ = false;
    edit_row_ = kInvalidRow;
    edit_column_ = kInvalidRow;
    edit_set_ = MultiEditSet{};
    return recorded;
}

void PropertyMatrix::cancel_cell_edit() {
    if (!editing_) {
        return;
    }
    edit_tx_.cancel();
    editing_ = false;
    edit_row_ = kInvalidRow;
    edit_column_ = kInvalidRow;
    edit_set_ = MultiEditSet{};
}

void PropertyMatrix::pin_default_columns() {
    pinned_.assign(candidates_.size(), false);

    u32 pinned_count = 0;
    if (compare_set_.size() >= 2) {
        for (u32 index = 0; index < candidates_.size() && pinned_count < kMaxDefaultColumns;
             ++index) {
            const PropertyCompare state = compare_set_.compare(*candidates_[index]);
            if (state.supported && !state.uniform) {
                pinned_[index] = true;
                ++pinned_count;
            }
        }
    }
    if (pinned_count == 0) {
        for (u32 index = 0; index < candidates_.size() && index < kFallbackColumns; ++index) {
            pinned_[index] = true;
        }
    }
}

} // namespace whale::editor
