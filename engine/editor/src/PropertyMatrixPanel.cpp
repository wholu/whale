#include "whale/editor/EditorContext.h"

#include "whale/editor/EditorScene.h"
#include "whale/editor/MultiEdit.h"
#include "whale/editor/PropertyMatrix.h"
#include "whale/editor/PropertyMatrixPanel.h"
#include "whale/scene/Registry.h"
#include "PropertyWidgets.h"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace whale::editor {
namespace {

std::string format_property_value(const ReflectedComponentInfo& component,
                                  const PropertyInfo& property, const void* data,
                                  EditorScene& scene) {
    char buffer[160] = {};
    if (component.type == type_id<RenderableComponent>() && property.name == "Mesh") {
        const auto index = *static_cast<const u32*>(data);
        return scene.mesh_count() == 0 ? "<no meshes>" : scene.mesh_name(index);
    }
    if (component.type == type_id<RenderableComponent>() && property.name == "Material") {
        return "0 (Default)";
    }
    switch (property.kind) {
    case PropertyKind::Bool:
        return *static_cast<const bool*>(data) ? "true" : "false";
    case PropertyKind::I32:
        std::snprintf(buffer, sizeof(buffer), "%d", *static_cast<const i32*>(data));
        return buffer;
    case PropertyKind::U32:
        std::snprintf(buffer, sizeof(buffer), "%u", *static_cast<const u32*>(data));
        return buffer;
    case PropertyKind::F32:
        std::snprintf(buffer, sizeof(buffer), "%.3f", static_cast<f64>(*static_cast<const f32*>(data)));
        return buffer;
    case PropertyKind::Vec2: {
        const auto* values = static_cast<const f32*>(data);
        std::snprintf(buffer, sizeof(buffer), "%.2f, %.2f", static_cast<f64>(values[0]),
                      static_cast<f64>(values[1]));
        return buffer;
    }
    case PropertyKind::Vec3: {
        const auto* values = static_cast<const f32*>(data);
        std::snprintf(buffer, sizeof(buffer), "%.2f, %.2f, %.2f",
                      static_cast<f64>(values[0]), static_cast<f64>(values[1]),
                      static_cast<f64>(values[2]));
        return buffer;
    }
    case PropertyKind::Quat: {
        const auto* values = static_cast<const f32*>(data);
        std::snprintf(buffer, sizeof(buffer), "%.2f, %.2f, %.2f, %.2f",
                      static_cast<f64>(values[0]), static_cast<f64>(values[1]),
                      static_cast<f64>(values[2]), static_cast<f64>(values[3]));
        return buffer;
    }
    case PropertyKind::Vec4:
    case PropertyKind::ColorSrgb: {
        const auto* values = static_cast<const f32*>(data);
        std::snprintf(buffer, sizeof(buffer), "%.2f, %.2f, %.2f, %.2f",
                      static_cast<f64>(values[0]), static_cast<f64>(values[1]),
                      static_cast<f64>(values[2]), static_cast<f64>(values[3]));
        return buffer;
    }
    case PropertyKind::Enum: {
        const auto value = *static_cast<const u32*>(data);
        if (property.enum_names != nullptr && value < property.enum_count) {
            return std::string(property.enum_names[value]);
        }
        std::snprintf(buffer, sizeof(buffer), "%u", value);
        return buffer;
    }
    case PropertyKind::String:
        return "String";
    }
    return {};
}

class PropertyMatrixPanel final : public Panel {
public:
    const char* name() const override { return property_matrix_panel_name(); }

    void draw(EditorContext& context) override {
        if (!context.panels.matrix) {
            finish_edit(context);
            return;
        }
        if (!ImGui::Begin(name(), &context.panels.matrix)) {
            finish_edit(context);
            ImGui::End();
            return;
        }

        context.selection.prune(context.scene.registry());
        sync(context);

        const std::vector<Entity>& selection = context.selection.entities();
        if (selection.empty()) {
            finish_edit(context);
            ImGui::TextDisabled("Select entities in the Hierarchy to build a property matrix.");
            ImGui::End();
            return;
        }
        if (!matrix_.valid()) {
            finish_edit(context);
            ImGui::TextWrapped("No matrix: %s", matrix_.readonly_reason().c_str());
            ImGui::End();
            return;
        }

        draw_toolbar();
        ImGui::Separator();
        draw_table(context);
        ImGui::End();
    }

private:
    void finish_edit(EditorContext& context) {
        if (matrix_.editing()) {
            if (matrix_.finish_cell_edit(context.undo)) {
                context.document.mark_dirty();
            }
        }
    }

    void collect_common(EditorContext& context) {
        common_infos_.clear();
        const std::vector<const ReflectedComponentInfo*> common =
            common_components(context.scene.registry(), context.selection.entities());
        for (const ReflectedComponentInfo* info : common) {
            if (info->type_info == nullptr || info->type_info->properties.empty()) {
                continue;
            }
            if (info->type == type_id<NameComponent>()) {
                continue;
            }
            common_infos_.push_back(info);
        }
    }

    ComponentTypeId default_type() const {
        ComponentTypeId best = kInvalidComponentTypeId;
        usize best_properties = 0;
        for (const ReflectedComponentInfo* info : common_infos_) {
            const usize count = info->type_info != nullptr ? info->type_info->properties.size() : 0;
            if (count > best_properties) {
                best = info->type;
                best_properties = count;
            }
        }
        if (best == kInvalidComponentTypeId && !common_infos_.empty()) {
            best = common_infos_.front()->type;
        }
        return best;
    }

    bool in_common(ComponentTypeId type) const {
        return std::any_of(common_infos_.begin(), common_infos_.end(),
                           [type](const ReflectedComponentInfo* info) {
                               return info->type == type;
                           });
    }

    void sync(EditorContext& context) {
        const std::vector<Entity>& selection = context.selection.entities();
        const bool selection_changed = selection != built_entities_;
        if (selection_changed || rebuild_requested_ || !initialized_) {
            finish_edit(context);
            collect_common(context);

            ComponentTypeId chosen = kInvalidComponentTypeId;
            if (in_common(chosen_type_)) {
                chosen = chosen_type_;
            } else if (!selection_changed && in_common(built_type_)) {
                chosen = built_type_;
            } else {
                chosen = default_type();
            }
            matrix_ = PropertyMatrix::build(context.scene.registry(), selection, chosen);
            built_entities_ = selection;
            built_type_ = matrix_.type();
            chosen_type_ = matrix_.type();
            matrix_.set_row_filter(row_filter_);
            matrix_.set_column_filter(column_filter_);
            initialized_ = true;
            rebuild_requested_ = false;
        }
    }

    void draw_toolbar() {
        if (const ReflectedComponentInfo* component = matrix_.component()) {
            ImGui::Text("%zu rows / %s", matrix_.row_count(), component->name.data());
        } else {
            ImGui::Text("%zu rows", matrix_.row_count());
        }
        ImGui::SameLine();
        if (matrix_.editable()) {
            ImGui::TextDisabled("batch edits apply to selected rows");
        } else {
            ImGui::TextColored(ImVec4(0.95f, 0.65f, 0.25f, 1.0f), "%s",
                               matrix_.readonly_reason().c_str());
        }
        if (matrix_.editing()) {
            ImGui::SameLine();
            ImGui::TextDisabled("editing %u target(s)", matrix_.edit_target_count());
        }

        if (common_infos_.size() > 1) {
            ImGui::SetNextItemWidth(190.0f);
            const char* current = matrix_.component() != nullptr
                                      ? matrix_.component()->name.data()
                                      : "<none>";
            if (ImGui::BeginCombo("##matrix_component", current)) {
                for (const ReflectedComponentInfo* info : common_infos_) {
                    const bool selected = info->type == matrix_.type();
                    if (ImGui::Selectable(info->name.data(), selected)) {
                        chosen_type_ = info->type;
                        rebuild_requested_ = true;
                    }
                }
                ImGui::EndCombo();
            }
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(170.0f);
        if (ImGui::InputTextWithHint("##matrix_row_filter", "Filter rows", row_filter_,
                                     sizeof(row_filter_))) {
            matrix_.set_row_filter(row_filter_);
        }
        ImGui::SameLine();
        if (ImGui::Button("All")) {
            matrix_.select_all_visible();
        }
        ImGui::SameLine();
        if (ImGui::Button("None")) {
            matrix_.clear_selection();
        }
        ImGui::SameLine();
        if (ImGui::Button("Columns")) {
            ImGui::OpenPopup("##matrix_columns");
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%zu of %zu selected", matrix_.selected_rows().size(),
                            matrix_.row_count());

        if (ImGui::BeginPopup("##matrix_columns")) {
            ImGui::SetNextItemWidth(220.0f);
            if (ImGui::InputTextWithHint("##matrix_column_filter", "Filter properties",
                                         column_filter_, sizeof(column_filter_))) {
                matrix_.set_column_filter(column_filter_);
            }
            ImGui::Separator();
            for (u32 index = 0; index < matrix_.candidate_count(); ++index) {
                if (!matrix_.candidate_matches(index)) {
                    continue;
                }
                const PropertyInfo& property = matrix_.candidate(index);
                std::string label = std::string(property.name);
                label += "  (";
                label += property.category;
                label += ", ";
                label += property_kind_name(property.kind);
                label += ")";
                bool pinned = matrix_.pinned(index);
                ImGui::PushID(static_cast<int>(index));
                if (ImGui::Checkbox(label.c_str(), &pinned)) {
                    matrix_.toggle_pinned(index);
                }
                ImGui::PopID();
            }
            ImGui::EndPopup();
        }
    }

    void draw_table(EditorContext& context) {
        const std::vector<u32> columns = matrix_.visible_columns();
        const std::vector<u32> rows = matrix_.visible_rows();
        column_labels_.clear();
        column_labels_.reserve(columns.size());
        for (u32 candidate : columns) {
            const PropertyInfo& property = matrix_.candidate(candidate);
            std::string label(property.name);
            if (matrix_.column_mixed(candidate)) {
                label += " —";
            }
            if (!property.units.empty()) {
                label += " (";
                label += property.units;
                label += ")";
            }
            column_labels_.push_back(std::move(label));
        }

        constexpr ImGuiTableFlags flags =
            ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
            ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit;
        const int table_columns = 1 + static_cast<int>(columns.size());
        if (!ImGui::BeginTable("##matrix_grid", table_columns, flags, ImVec2(0.0f, 0.0f))) {
            ImGui::TextWrapped("No columns pinned.");
            return;
        }
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_NoHide |
                                             ImGuiTableColumnFlags_WidthFixed, 170.0f);
        for (usize index = 0; index < columns.size(); ++index) {
            ImGui::TableSetupColumn(column_labels_[index].c_str(),
                                    ImGuiTableColumnFlags_WidthFixed, 175.0f);
        }
        ImGui::TableHeadersRow();

        if (rows.empty()) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("No rows match the filter.");
        }

        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows.size()));
        while (clipper.Step()) {
            for (int position = clipper.DisplayStart; position < clipper.DisplayEnd; ++position) {
                const u32 row_index = rows[static_cast<usize>(position)];
                ImGui::TableNextRow();
                ImGui::PushID(static_cast<int>(row_index));

                ImGui::TableSetColumnIndex(0);
                const bool selected = matrix_.row_selected(row_index);
                const bool can_select = matrix_.row(row_index).has_component;
                if (can_select) {
                    if (ImGui::Selectable(matrix_.row(row_index).name.c_str(), selected,
                                          ImGuiSelectableFlags_SpanAllColumns |
                                              ImGuiSelectableFlags_AllowOverlap,
                                          ImVec2(0.0f, ImGui::GetFrameHeight()))) {
                        matrix_.select_row(row_index, ImGui::GetIO().KeyCtrl,
                                           ImGui::GetIO().KeyShift);
                    }
                } else {
                    ImGui::TextDisabled("%s", matrix_.row(row_index).name.c_str());
                }

                for (usize column_index = 0; column_index < columns.size(); ++column_index) {
                    ImGui::TableSetColumnIndex(static_cast<int>(column_index) + 1);
                    draw_cell(context, row_index, columns[column_index]);
                }
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }

    [[nodiscard]] const void* cell_value(EditorContext& context, u32 row, const PropertyInfo& property) {
        if (matrix_.component() == nullptr || matrix_.component()->get == nullptr) {
            return nullptr;
        }
        void* base = matrix_.component()->get(context.scene.registry(), matrix_.entity(row));
        if (base == nullptr) {
            return nullptr;
        }
        return static_cast<const std::byte*>(base) + property.offset;
    }

    void draw_cell(EditorContext& context, u32 row, u32 candidate) {
        const PropertyInfo& property = matrix_.candidate(candidate);
        const void* value = cell_value(context, row, property);
        if (!matrix_.row(row).has_component || value == nullptr) {
            ImGui::TextDisabled("—");
            return;
        }
        if (!matrix_.editable() || (property.flags & PropertyReadOnly) != 0) {
            ImGui::TextDisabled("%s",
                                format_property_value(*matrix_.component(), property, value,
                                                      context.editor_scene)
                                    .c_str());
            return;
        }
        if (!property_is_trivially_copyable(property.kind)) {
            ImGui::TextDisabled("%s", property_kind_name(property.kind));
            return;
        }
        const u32 size = property_value_size(property.kind);
        std::array<u8, 16> scratch{};
        std::array<u8, 16> original{};
        if (size > scratch.size()) {
            ImGui::TextDisabled("—");
            return;
        }
        std::memcpy(scratch.data(), value, size);
        std::memcpy(original.data(), value, size);

        ImGui::PushID(static_cast<int>(candidate));
        ImGui::SetNextItemWidth(-FLT_MIN);
        const detail::ValueEditResult result = detail::draw_property_control(
            *matrix_.component(), property, scratch.data(), false, 0u, &context.editor_scene);

        if (result.changed) {
            const u32 changed_axes =
                detail::changed_lane_mask(property, original.data(), scratch.data());
            if (changed_axes != 0u) {
                bool mark_dirty = false;
                (void)detail::apply_property_matrix_changed(matrix_, context.undo, row, candidate,
                                                            property, changed_axes, scratch.data(),
                                                            mark_dirty);
                if (mark_dirty) {
                    context.document.mark_dirty();
                }
            }
        }
        if ((result.deactivated || result.discrete) && matrix_.editing() &&
            matrix_.edit_row() == row && matrix_.edit_column() == candidate) {
            finish_edit(context);
        }
        ImGui::PopID();
    }

    PropertyMatrix matrix_;
    std::vector<Entity> built_entities_;
    std::vector<const ReflectedComponentInfo*> common_infos_;
    std::vector<std::string> column_labels_;
    ComponentTypeId built_type_ = kInvalidComponentTypeId;
    ComponentTypeId chosen_type_ = kInvalidComponentTypeId;
    bool rebuild_requested_ = false;
    bool initialized_ = false;
    char row_filter_[128] = {};
    char column_filter_[128] = {};
};

} // namespace

const char* property_matrix_panel_name() {
    return "Property Matrix";
}

std::unique_ptr<Panel> make_property_matrix_panel() {
    return std::make_unique<PropertyMatrixPanel>();
}

} // namespace whale::editor
