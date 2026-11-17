#include "whale/editor/EditorContext.h"

#include "whale/editor/MaterialEditor.h"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace whale::editor {
namespace {

constexpr f32 kNodeWidth = 176.0f;
constexpr f32 kNodeHeader = 26.0f;
constexpr f32 kPinSpacing = 20.0f;
constexpr f32 kNodePadding = 12.0f;

ImU32 pin_color(MaterialPinType type) {
    switch (type) {
    case MaterialPinType::Float:
        return IM_COL32(160, 220, 160, 255);
    case MaterialPinType::Float2:
        return IM_COL32(120, 210, 210, 255);
    case MaterialPinType::Float3:
        return IM_COL32(120, 170, 240, 255);
    case MaterialPinType::Float4:
        return IM_COL32(200, 150, 240, 255);
    case MaterialPinType::Texture:
        return IM_COL32(240, 190, 120, 255);
    case MaterialPinType::StaticBool:
        return IM_COL32(240, 130, 130, 255);
    }
    return IM_COL32_WHITE;
}

ImU32 category_color(MaterialNodeCategory category) {
    switch (category) {
    case MaterialNodeCategory::Output:
        return IM_COL32(180, 90, 70, 255);
    case MaterialNodeCategory::Constants:
        return IM_COL32(110, 100, 70, 255);
    case MaterialNodeCategory::Parameters:
        return IM_COL32(70, 110, 100, 255);
    case MaterialNodeCategory::Inputs:
        return IM_COL32(70, 90, 130, 255);
    case MaterialNodeCategory::Math:
        return IM_COL32(85, 85, 100, 255);
    case MaterialNodeCategory::Vector:
        return IM_COL32(75, 95, 120, 255);
    case MaterialNodeCategory::Utility:
        return IM_COL32(100, 80, 110, 255);
    }
    return IM_COL32(85, 85, 85, 255);
}

ImVec4 to_imvec4(Vec4 value) {
    return ImVec4(value.x, value.y, value.z, value.w);
}

Vec4 from_imvec4(const ImVec4& value) {
    return Vec4(value.x, value.y, value.z, value.w);
}

f32 node_height(const MaterialNode& node) {
    usize inputs = 0;
    usize outputs = 0;
    for (const MaterialPin& pin : node.pins) {
        (pin.input ? inputs : outputs)++;
    }
    const usize rows = std::max<usize>({inputs, outputs, 1});
    return kNodeHeader + kNodePadding * 2.0f + static_cast<f32>(rows) * kPinSpacing;
}

ImVec2 graph_to_screen(const ImVec2& origin, Vec2 pan, f32 zoom, Vec2 position) {
    return ImVec2(origin.x + (position.x + pan.x) * zoom, origin.y + (position.y + pan.y) * zoom);
}

Vec2 screen_to_graph(const ImVec2& origin, Vec2 pan, f32 zoom, const ImVec2& screen) {
    return Vec2((screen.x - origin.x) / zoom - pan.x, (screen.y - origin.y) / zoom - pan.y);
}

struct PinScreen {
    ImVec2 position{};
    bool found = false;
};

PinScreen pin_screen(const ImVec2& origin, Vec2 pan, f32 zoom, const MaterialNode& node,
                     MaterialGuid pin) {
    f32 input_index = 0.0f;
    f32 output_index = 0.0f;
    for (const MaterialPin& candidate : node.pins) {
        const f32 row = candidate.input ? input_index++ : output_index++;
        if (candidate.id == pin) {
            const Vec2 position =
                Vec2(node.position.x + (candidate.input ? 0.0f : kNodeWidth),
                     node.position.y + kNodeHeader + kNodePadding + row * kPinSpacing);
            return PinScreen{graph_to_screen(origin, pan, zoom, position), true};
        }
    }
    return {};
}

struct CanvasHit {
    MaterialGuid node = kInvalidMaterialGuid;
    MaterialGuid pin = kInvalidMaterialGuid;
    bool input = false;
    bool found() const { return node != kInvalidMaterialGuid; }
};

CanvasHit hit_test(const MaterialGraph& graph, const ImVec2& origin, Vec2 pan, f32 zoom,
                   const ImVec2& mouse) {
    const Vec2 point = screen_to_graph(origin, pan, zoom, mouse);
    CanvasHit hit;
    const f32 pin_radius = 9.0f / std::max(zoom, 0.25f);
    for (auto node_it = graph.nodes().rbegin(); node_it != graph.nodes().rend(); ++node_it) {
        const MaterialNode& node = *node_it;
        if (node.kind == MaterialNodeKind::Comment) {
            continue;
        }
        const f32 height = node_height(node);
        const bool inside = point.x >= node.position.x && point.x <= node.position.x + kNodeWidth &&
                            point.y >= node.position.y && point.y <= node.position.y + height;
        if (!inside) {
            continue;
        }
        f32 input_index = 0.0f;
        f32 output_index = 0.0f;
        for (const MaterialPin& pin : node.pins) {
            const f32 row = pin.input ? input_index++ : output_index++;
            const Vec2 pin_position =
                Vec2(node.position.x + (pin.input ? 0.0f : kNodeWidth),
                     node.position.y + kNodeHeader + kNodePadding + row * kPinSpacing);
            const f32 dx = point.x - pin_position.x;
            const f32 dy = point.y - pin_position.y;
            if (dx * dx + dy * dy <= pin_radius * pin_radius) {
                hit.node = node.id;
                hit.pin = pin.id;
                hit.input = pin.input;
                return hit;
            }
        }
        hit.node = node.id;
        return hit;
    }
    return hit;
}

const MaterialDiagnostic* diagnostic_for(const MaterialCompileResult& result, MaterialGuid node,
                                         MaterialDiagnosticSeverity severity) {
    for (const MaterialDiagnostic& diagnostic : result.diagnostics) {
        if (diagnostic.node == node && diagnostic.severity == severity) {
            return &diagnostic;
        }
    }
    return nullptr;
}

class MaterialPanel final : public Panel {
public:
    const char* name() const override { return material_panel_name(); }

    void draw(EditorContext& context) override {
        if (!context.panels.material) {
            return;
        }
        if (!ImGui::Begin(name(), &context.panels.material, ImGuiWindowFlags_MenuBar)) {
            ImGui::End();
            return;
        }
        if (context.material == nullptr) {
            ImGui::TextDisabled("Material editor state is not bound to this host.");
            ImGui::End();
            return;
        }
        MaterialEditorState& editor = *context.material;
        editor.set_clock(context.time_seconds);
        sync_buffers(editor);
        draw_menu(editor, context);
        draw_toolbar(editor);

        const f32 available = ImGui::GetContentRegionAvail().x;
        ImGui::BeginChild("##material_library", ImVec2(std::min(210.0f, available * 0.22f), 0.0f),
                          ImGuiChildFlags_Borders);
        draw_library(editor);
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##material_details", ImVec2(std::min(330.0f, available * 0.3f), 0.0f),
                          ImGuiChildFlags_Borders);
        draw_details(editor, context);
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##material_canvas", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        draw_canvas(editor);
        ImGui::EndChild();
        ImGui::End();
    }

private:
    void sync_buffers(MaterialEditorState& editor) {
        if (!name_editing_ &&
            editor.graph().name != std::string(name_buffer_, std::strlen(name_buffer_))) {
            std::snprintf(name_buffer_, sizeof(name_buffer_), "%s", editor.graph().name.c_str());
        }
        if (!path_editing_) {
            const std::string current(path_buffer_, std::strlen(path_buffer_));
            if (!editor.path().empty() && editor.path().string() != current) {
                std::snprintf(path_buffer_, sizeof(path_buffer_), "%s",
                              editor.path().string().c_str());
            }
        }
        if (edit_node_ != editor.focused_node()) {
            edit_node_ = editor.focused_node();
            if (const MaterialNode* node = editor.graph().find_node(edit_node_);
                node != nullptr) {
                std::snprintf(param_buffer_, sizeof(param_buffer_), "%s", node->parameter.c_str());
                std::snprintf(texture_buffer_, sizeof(texture_buffer_), "%s", node->texture.c_str());
                std::snprintf(title_buffer_, sizeof(title_buffer_), "%s",
                              node->title.empty()
                                  ? material_node_definition(node->kind)->name
                                  : node->title.c_str());
            }
        }
    }

    void draw_menu(MaterialEditorState& editor, EditorContext& context) {
        if (!ImGui::BeginMenuBar()) {
            return;
        }
        if (ImGui::BeginMenu("Material")) {
            if (ImGui::MenuItem("New Material")) {
                editor.new_material("New Material", context.time_seconds);
            }
            if (ImGui::MenuItem("Author Toon Material")) {
                editor.author_toon_material("Toon Material", context.time_seconds);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Compile")) {
                editor.request_compile(context.time_seconds, true);
            }
            if (ImGui::MenuItem("Save", "Ctrl+S", false, !editor.path().empty())) {
                std::string error;
                if (!editor.save_material(&error)) {
                    editor.set_status("Save failed: " + error);
                }
            }
            if (ImGui::MenuItem("Save As...")) {
                save_to_buffer(editor);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Load From Path")) {
                load_from_buffer(editor, context.time_seconds);
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Edit")) {
            const std::string undo_label =
                editor.can_undo() ? "Undo " + std::string(editor.undo_name()) : "Undo";
            const std::string redo_label =
                editor.can_redo() ? "Redo " + std::string(editor.redo_name()) : "Redo";
            if (ImGui::MenuItem(undo_label.c_str(), "Ctrl+Z", false, editor.can_undo())) {
                (void)editor.undo(context.time_seconds);
            }
            if (ImGui::MenuItem(redo_label.c_str(), "Ctrl+Y", false, editor.can_redo())) {
                (void)editor.redo(context.time_seconds);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Copy", "Ctrl+C", false, !editor.selection().empty())) {
                (void)editor.copy_selection();
            }
            if (ImGui::MenuItem("Paste", "Ctrl+V")) {
                (void)editor.paste_clipboard(Vec2(24.0f, 24.0f), context.time_seconds);
            }
            if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, !editor.selection().empty())) {
                (void)editor.duplicate_selection(context.time_seconds);
            }
            if (ImGui::MenuItem("Select All", "Ctrl+A")) {
                editor.select_all();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Delete", "Del", false, !editor.selection().empty())) {
                (void)editor.delete_selection(context.time_seconds);
            }
            ImGui::EndMenu();
        }
        ImGui::EndMenuBar();
    }

    void draw_toolbar(MaterialEditorState& editor) {
        if (ImGui::Button("New")) {
            editor.new_material("New Material", editor.clock_now());
        }
        ImGui::SameLine();
        if (ImGui::Button("Toon")) {
            editor.author_toon_material("Toon Material", editor.clock_now());
        }
        ImGui::SameLine();
        if (ImGui::Button("Compile")) {
            editor.request_compile(editor.clock_now(), true);
        }
        ImGui::SameLine();
        if (ImGui::Button("Save")) {
            save_to_buffer(editor);
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(140.0f);
        if (ImGui::InputText("Name", name_buffer_, sizeof(name_buffer_))) {
            name_editing_ = true;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            name_editing_ = false;
            if (std::strlen(name_buffer_) > 0) {
                editor.set_name(name_buffer_);
            }
        } else if (ImGui::IsItemDeactivated()) {
            name_editing_ = false;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputText("##path", path_buffer_, sizeof(path_buffer_))) {
            path_editing_ = true;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            path_editing_ = false;
        } else if (ImGui::IsItemDeactivated()) {
            path_editing_ = false;
        }
        // Compile status strip.
        const MaterialCompileStatus status = editor.compile_status();
        ImVec4 color(0.7f, 0.7f, 0.7f, 1.0f);
        const char* label = "Idle";
        switch (status) {
        case MaterialCompileStatus::Idle:
            label = "Idle";
            break;
        case MaterialCompileStatus::Pending:
            label = "Compiling...";
            color = ImVec4(0.9f, 0.8f, 0.3f, 1.0f);
            break;
        case MaterialCompileStatus::Ready:
            label = editor.stale() ? "Stale (last good kept)" : "Compiled";
            color = editor.stale() ? ImVec4(0.95f, 0.6f, 0.2f, 1.0f)
                                   : ImVec4(0.4f, 0.9f, 0.5f, 1.0f);
            break;
        case MaterialCompileStatus::Failed:
            label = "Failed (last good kept)";
            color = ImVec4(0.95f, 0.35f, 0.3f, 1.0f);
            break;
        }
        ImGui::TextColored(color, "%s", label);
        if (editor.dirty()) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.9f, 0.8f, 0.3f, 1.0f), "*");
        }
        if (!editor.last_result().stages.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("| %s | %u params | key %016llx",
                                editor.last_good_result().stages.front().language.c_str(),
                                static_cast<unsigned>(editor.last_good_result().parameters.size()),
                                static_cast<unsigned long long>(
                                    editor.last_good_result().permutation_key));
        }
    }

    void add_node_at_view(MaterialEditorState& editor, MaterialNodeKind kind) {
        const Vec2 position(120.0f - editor.view_pan().x, 80.0f - editor.view_pan().y);
        MaterialGuid created = kInvalidMaterialGuid;
        if (editor.add_node(kind, position, editor.clock_now(), &created)) {
            editor.select_node(created);
        }
    }

    void draw_library(MaterialEditorState& editor) {
        ImGui::TextUnformatted("Node Library");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##search", "Search nodes", search_buffer_, sizeof(search_buffer_));
        std::string filter(search_buffer_);
        std::transform(filter.begin(), filter.end(), filter.begin(),
                       [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
        const MaterialNodeCategory categories[] = {
            MaterialNodeCategory::Output,     MaterialNodeCategory::Constants,
            MaterialNodeCategory::Parameters, MaterialNodeCategory::Inputs,
            MaterialNodeCategory::Math,       MaterialNodeCategory::Vector,
            MaterialNodeCategory::Utility,
        };
        for (const MaterialNodeCategory category : categories) {
            if (!ImGui::CollapsingHeader(material_node_category_name(category),
                                         ImGuiTreeNodeFlags_DefaultOpen)) {
                continue;
            }
            for (const MaterialNodeDef& def : material_node_library()) {
                if (def.category != category) {
                    continue;
                }
                std::string lowered(def.name);
                std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                               [](unsigned char character) {
                                   return static_cast<char>(std::tolower(character));
                               });
                if (!filter.empty() && lowered.find(filter) == std::string::npos) {
                    continue;
                }
                const bool output_exists = def.kind == MaterialNodeKind::Output &&
                                           editor.graph().output_node() != nullptr;
                ImGui::BeginDisabled(output_exists);
                if (ImGui::Selectable(def.name)) {
                    add_node_at_view(editor, def.kind);
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", def.description);
                }
            }
        }
    }

    void draw_details(MaterialEditorState& editor, EditorContext& context) {
        const MaterialNode* node = editor.graph().find_node(editor.focused_node());
        const MaterialNodeDef* def =
            node != nullptr ? material_node_definition(node->kind) : nullptr;

        ImGui::TextUnformatted("Details");
        ImGui::Separator();
        if (node != nullptr && def != nullptr) {
            ImGui::TextDisabled("%s", material_node_kind_name(node->kind));
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputText("##title", title_buffer_, sizeof(title_buffer_))) {
                // The title is committed below so typing does not spam undo entries.
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                editor.edit("Rename Node", [&](MaterialGraph& graph) {
                    (void)graph.rename_node(node->id, title_buffer_);
                });
            }
            if (def->has_parameter_name) {
                ImGui::TextUnformatted("Parameter");
                ImGui::SetNextItemWidth(-1.0f);
                ImGui::InputText("##param", param_buffer_, sizeof(param_buffer_));
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    (void)editor.set_parameter(node->id, param_buffer_);
                }
            }
            if (def->has_texture) {
                ImGui::TextUnformatted("Texture");
                ImGui::SetNextItemWidth(-1.0f);
                ImGui::InputText("##texture", texture_buffer_, sizeof(texture_buffer_));
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    (void)editor.set_texture(node->id, texture_buffer_);
                }
            }
            if (def->has_switch) {
                bool value = node->switch_default;
                if (ImGui::Checkbox("Default", &value)) {
                    (void)editor.set_switch_default(node->id, value, context.time_seconds);
                }
                bool overridden = false;
                for (const auto& [name, switch_value] : editor.switch_overrides()) {
                    if (name == node->parameter) {
                        overridden = true;
                        (void)switch_value;
                    }
                }
                ImGui::SameLine();
                ImGui::TextDisabled(overridden ? "(permutation override active)" : "(graph default)");
            }
            if (def->has_value || node->kind == MaterialNodeKind::CollectionScalar ||
                node->kind == MaterialNodeKind::CollectionVector) {
                if (node->kind == MaterialNodeKind::ColorConstant ||
                    node->kind == MaterialNodeKind::VectorConstant ||
                    node->kind == MaterialNodeKind::VectorParameter ||
                    node->kind == MaterialNodeKind::CollectionVector) {
                    ImVec4 value = to_imvec4(node->value);
                    if (ImGui::ColorEdit4("Value", &value.x,
                                          ImGuiColorEditFlags_Float |
                                              ImGuiColorEditFlags_AlphaBar)) {
                        (void)editor.set_value(node->id, from_imvec4(value), context.time_seconds);
                    }
                } else {
                    f32 value = node->value.x;
                    if (ImGui::DragFloat("Value", &value, 0.01f)) {
                        (void)editor.set_value(node->id, Vec4(value, 0.0f, 0.0f, 0.0f),
                                               context.time_seconds);
                    }
                }
            }
            if (node->kind == MaterialNodeKind::Comment) {
                ImGui::TextWrapped("%s", node->comment.c_str());
            }
            Vec2 position = node->position;
            if (ImGui::DragFloat2("Position", &position.x, 1.0f)) {
                (void)editor.move_node(node->id, position, context.time_seconds);
            }
        } else {
            ImGui::TextDisabled("Select a node to edit its properties.");
        }

        ImGui::Separator();
        ImGui::TextUnformatted("Preview");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##preview_mesh",
                              MaterialEditorState::preview_mesh_name(editor.preview_mesh()))) {
            for (u32 index = 0; index < MaterialEditorState::kPreviewMeshCount; ++index) {
                const bool selected = editor.preview_mesh() == index;
                if (ImGui::Selectable(MaterialEditorState::preview_mesh_name(index), selected)) {
                    editor.set_preview_mesh(index);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::TextDisabled("Transient override; never saved.");

        ImGui::Separator();
        if (ImGui::CollapsingHeader("Parameters", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (editor.last_good_result().parameters.empty()) {
                ImGui::TextDisabled("No compiled parameters yet.");
            }
            for (const MaterialParameterLayout& parameter : editor.last_good_result().parameters) {
                ImGui::Text("%s", parameter.name.c_str());
                ImGui::SameLine();
                ImGui::TextDisabled("%s #%u", material_parameter_type_name(parameter.type),
                                    parameter.slot);
                if (parameter.type == MaterialParameterType::Scalar) {
                    ImGui::SameLine();
                    ImGui::Text("%.2f", static_cast<f64>(parameter.default_value.x));
                } else if (parameter.type == MaterialParameterType::Vector) {
                    ImGui::SameLine();
                    ImGui::ColorButton("##swatch", to_imvec4(parameter.default_value),
                                       ImGuiColorEditFlags_NoTooltip, ImVec2(18.0f, 18.0f));
                } else if (parameter.type == MaterialParameterType::Texture) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s",
                                        parameter.default_texture.empty()
                                            ? "(none)"
                                            : parameter.default_texture.c_str());
                } else {
                    ImGui::SameLine();
                    ImGui::TextDisabled(parameter.default_value.x != 0.0f ? "true" : "false");
                }
            }
        }

        if (ImGui::CollapsingHeader("Instances")) {
            // Full ancestry, including descendants of a Final level; the per-field
            // "from ..." label below reports the effective (final-filtered) source.
            const std::vector<std::string> chain =
                editor.library().chain_names(editor.library_material());
            for (const std::string& name_in_chain : chain) {
                ImGui::BulletText("%s", name_in_chain.c_str());
            }
            if (ImGui::Button("New Instance")) {
                std::string error;
                const asset::AssetId instance = editor.library().add_instance(
                    "Instance " + std::to_string(editor.library().instances().size() + 1),
                    editor.library_material(), &error);
                if (instance != asset::AssetId{}) {
                    editor.set_status("Created material instance");
                } else {
                    editor.set_status("Instance failed: " + error);
                }
            }
            for (const MaterialLibrary::InstanceEntry& entry : editor.library().instances()) {
                ImGui::TextDisabled("%s", entry.instance.name.c_str());
                // Opt-in final scope. Toggling only flips a stored flag: the effective chain
                // is re-derived from parent ids on the next resolve, descendants are not
                // reloaded, and their overrides remain stored for toggle-back.
                ImGui::SameLine();
                bool is_final = entry.instance.is_final;
                const std::string final_id = "Final##" + std::to_string(entry.id.hi) + ":" +
                                             std::to_string(entry.id.lo);
                if (ImGui::Checkbox(final_id.c_str(), &is_final)) {
                    if (MaterialLibrary::InstanceEntry* mutable_entry =
                            editor.library().find_instance(entry.id);
                        mutable_entry != nullptr) {
                        mutable_entry->instance.is_final = is_final;
                        editor.set_status(is_final ? "Marked instance final"
                                                   : "Cleared instance final scope");
                        // Effective switch values changed without touching any override.
                        editor.request_compile(context.time_seconds, true);
                    }
                }
                const MaterialResolvedValue resolved =
                    editor.library().resolve_scalar(entry.id, "Roughness");
                if (resolved.found) {
                    ImGui::SameLine();
                    f32 value = resolved.value.x;
                    ImGui::SetNextItemWidth(90.0f);
                    if (ImGui::DragFloat(("##inst" + entry.instance.name).c_str(), &value, 0.01f,
                                         0.0f, 1.0f)) {
                        if (MaterialLibrary::InstanceEntry* mutable_entry =
                                editor.library().find_instance(entry.id);
                            mutable_entry != nullptr) {
                            (void)mutable_entry->instance.set_scalar("Roughness", value);
                        }
                    }
                    ImGui::SameLine();
                    ImGui::TextDisabled("from %s", resolved.source.c_str());
                }
            }
        }

        if (ImGui::CollapsingHeader("Collections")) {
            if (ImGui::Button("New Collection")) {
                (void)editor.collections().upsert("Collection " +
                                                  std::to_string(editor.collections().collections().size() + 1));
            }
            for (MaterialCollection& collection : editor.collections().collections()) {
                ImGui::Text("%s v%u", collection.name.c_str(), collection.version);
                for (MaterialCollectionEntry& entry : collection.entries) {
                    if (entry.type == MaterialParameterType::Scalar) {
                        f32 value = entry.value.x;
                        ImGui::SetNextItemWidth(100.0f);
                        if (ImGui::DragFloat(("##coll" + collection.name + entry.name).c_str(),
                                             &value, 0.01f)) {
                            (void)collection.set_scalar(entry.name, value);
                            editor.request_compile(context.time_seconds, true);
                        }
                    }
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", entry.name.c_str());
                }
            }
        }

        ImGui::Separator();
        ImGui::TextUnformatted("Diagnostics");
        const MaterialCompileResult& result = editor.last_result();
        if (result.diagnostics.empty()) {
            ImGui::TextDisabled("No diagnostics.");
        }
        u32 shown = 0;
        for (const MaterialDiagnostic& diagnostic : result.diagnostics) {
            if (shown++ >= 24) {
                ImGui::TextDisabled("...");
                break;
            }
            ImVec4 color(0.7f, 0.7f, 0.7f, 1.0f);
            if (diagnostic.severity == MaterialDiagnosticSeverity::Error) {
                color = ImVec4(0.95f, 0.4f, 0.35f, 1.0f);
            } else if (diagnostic.severity == MaterialDiagnosticSeverity::Warning) {
                color = ImVec4(0.95f, 0.8f, 0.3f, 1.0f);
            }
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            const std::string label = diagnostic.code + "  " + diagnostic.message;
            if (ImGui::Selectable(label.c_str())) {
                editor.focus_node(diagnostic.node);
                editor.set_status(diagnostic.message);
            }
            ImGui::PopStyleColor();
            if (diagnostic.node != kInvalidMaterialGuid && ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Focus node %llu",
                                  static_cast<unsigned long long>(diagnostic.node));
            }
        }
        ImGui::Separator();
        ImGui::TextWrapped("%s", editor.status().c_str());
        if (editor.last_good_result().success) {
            ImGui::TextDisabled("source hash %016llx",
                                static_cast<unsigned long long>(
                                    editor.last_good_result().source_hash.lo));
        }
    }

    void draw_canvas(MaterialEditorState& editor) {
        const ImVec2 size = ImGui::GetContentRegionAvail();
        if (size.x < 32.0f || size.y < 32.0f) {
            return;
        }
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##material_canvas_click",
                               size, ImGuiButtonFlags_MouseButtonLeft |
                                        ImGuiButtonFlags_MouseButtonRight |
                                        ImGuiButtonFlags_MouseButtonMiddle);
        const bool hovered = ImGui::IsItemHovered();
        ImGuiIO& io = ImGui::GetIO();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);

        Vec2 pan = editor.view_pan();
        const f32 zoom = editor.view_zoom();
        if (hovered && io.MouseWheel != 0.0f) {
            const Vec2 before = screen_to_graph(origin, pan, zoom, io.MousePos);
            const f32 next_zoom = std::clamp(zoom * (io.MouseWheel > 0.0f ? 1.1f : 0.9f), 0.25f,
                                             2.5f);
            editor.set_view_zoom(next_zoom);
            pan = Vec2((io.MousePos.x - origin.x) / next_zoom - before.x,
                       (io.MousePos.y - origin.y) / next_zoom - before.y);
            editor.set_view_pan(pan);
        }
        if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
            pan += Vec2(io.MouseDelta.x / zoom, io.MouseDelta.y / zoom);
            editor.set_view_pan(pan);
        }

        // Grid.
        const f32 grid = 32.0f * zoom;
        for (f32 x = std::fmod(pan.x * zoom, grid); x < size.x; x += grid) {
            draw->AddLine(ImVec2(origin.x + x, origin.y),
                          ImVec2(origin.x + x, origin.y + size.y), IM_COL32(55, 55, 62, 255));
        }
        for (f32 y = std::fmod(pan.y * zoom, grid); y < size.y; y += grid) {
            draw->AddLine(ImVec2(origin.x, origin.y + y),
                          ImVec2(origin.x + size.x, origin.y + y), IM_COL32(55, 55, 62, 255));
        }

        // Wires below nodes.
        for (const MaterialEdge& edge : editor.graph().edges()) {
            const MaterialNode* from = editor.graph().find_node(edge.from_node);
            const MaterialNode* to = editor.graph().find_node(edge.to_node);
            if (from == nullptr || to == nullptr) {
                continue;
            }
            const PinScreen a = pin_screen(origin, pan, zoom, *from, edge.from_pin);
            const PinScreen b = pin_screen(origin, pan, zoom, *to, edge.to_pin);
            if (!a.found || !b.found) {
                continue;
            }
            const f32 handle = std::max(24.0f, std::abs(b.position.x - a.position.x) * 0.5f) * zoom;
            ImU32 color = IM_COL32(180, 180, 190, 220);
            if (const MaterialPin* pin = from->find_pin(edge.from_pin); pin != nullptr) {
                color = pin_color(pin->type);
            }
            draw->AddBezierCubic(a.position, ImVec2(a.position.x + handle, a.position.y),
                                 ImVec2(b.position.x - handle, b.position.y), b.position, color,
                                 std::clamp(2.4f * zoom, 1.0f, 4.0f));
        }
        if (link_pending_) {
            if (const MaterialNode* from = editor.graph().find_node(link_node_);
                from != nullptr) {
                const PinScreen a = pin_screen(origin, pan, zoom, *from, link_pin_);
                if (a.found) {
                    draw->AddBezierCubic(a.position, ImVec2(a.position.x + 30.0f, a.position.y),
                                         io.MousePos, io.MousePos,
                                         IM_COL32(255, 240, 150, 230), 2.0f);
                }
            }
        }

        // Nodes.
        for (const MaterialNode& node : editor.graph().nodes()) {
            const MaterialNodeDef* def = material_node_definition(node.kind);
            if (def == nullptr) {
                continue;
            }
            const ImVec2 min = graph_to_screen(origin, pan, zoom, node.position);
            const ImVec2 max(min.x + kNodeWidth * zoom, min.y + node_height(node) * zoom);
            const bool selected = editor.is_selected(node.id) ||
                                  editor.focused_node() == node.id;
            const ImU32 header = category_color(def->category);
            draw->AddRectFilled(min, max, IM_COL32(38, 38, 44, 245), 6.0f * zoom);
            draw->AddRectFilled(min, ImVec2(max.x, min.y + kNodeHeader * zoom), header,
                                6.0f * zoom, ImDrawFlags_RoundCornersTop);
            draw->AddRect(min, max, selected ? IM_COL32(240, 210, 130, 255)
                                             : IM_COL32(20, 20, 24, 255),
                          6.0f * zoom, 0, selected ? 2.4f : 1.0f);
            const MaterialDiagnostic* error =
                diagnostic_for(editor.last_result(), node.id, MaterialDiagnosticSeverity::Error);
            if (error != nullptr) {
                draw->AddRect(ImVec2(min.x - 2.0f, min.y - 2.0f),
                              ImVec2(max.x + 2.0f, max.y + 2.0f), IM_COL32(240, 80, 70, 255),
                              7.0f * zoom, 0, 2.0f);
            } else if (diagnostic_for(editor.last_result(), node.id,
                                      MaterialDiagnosticSeverity::Warning) != nullptr) {
                draw->AddRect(ImVec2(min.x - 2.0f, min.y - 2.0f),
                              ImVec2(max.x + 2.0f, max.y + 2.0f), IM_COL32(240, 200, 70, 255),
                              7.0f * zoom, 0, 1.5f);
            }
            ImFont* font = ImGui::GetFont();
            const f32 font_size = std::clamp(13.0f * zoom, 9.0f, 26.0f);
            const std::string title =
                node.title.empty() ? std::string(def->name) : node.title;
            draw->AddText(font, font_size, ImVec2(min.x + 8.0f * zoom, min.y + 5.0f * zoom),
                          IM_COL32(235, 235, 240, 255), title.c_str());
            f32 input_index = 0.0f;
            f32 output_index = 0.0f;
            for (const MaterialPin& pin : node.pins) {
                const f32 row = pin.input ? input_index++ : output_index++;
                const ImVec2 pin_position =
                    graph_to_screen(origin, pan, zoom,
                                    Vec2(node.position.x + (pin.input ? 0.0f : kNodeWidth),
                                         node.position.y + kNodeHeader + kNodePadding +
                                             row * kPinSpacing));
                const f32 radius = std::clamp(4.0f * zoom, 2.0f, 7.0f);
                draw->AddCircleFilled(pin_position, radius, pin_color(pin.type));
                draw->AddCircle(pin_position, radius, IM_COL32(15, 15, 18, 255), 0,
                                1.0f);
                if (zoom > 0.55f) {
                    const ImVec2 text_position =
                        pin.input ? ImVec2(pin_position.x + 9.0f * zoom,
                                           pin_position.y - font_size * 0.5f)
                                  : ImVec2(pin_position.x - 9.0f * zoom -
                                               ImGui::CalcTextSize(pin.name.c_str()).x *
                                                   (font_size / ImGui::GetFontSize()),
                                           pin_position.y - font_size * 0.5f);
                    draw->AddText(font, std::clamp(11.0f * zoom, 8.0f, 20.0f), text_position,
                                  IM_COL32(200, 200, 205, 255), pin.name.c_str());
                }
            }
        }

        // Interaction.
        const CanvasHit hit = hit_test(editor.graph(), origin, pan, zoom, io.MousePos);
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (hit.pin != kInvalidMaterialGuid) {
                if (!link_pending_) {
                    if (!hit.input) {
                        link_pending_ = true;
                        link_node_ = hit.node;
                        link_pin_ = hit.pin;
                    }
                } else if (hit.input && hit.node != link_node_) {
                    (void)editor.connect(link_node_, link_pin_, hit.node, hit.pin,
                                         editor.clock_now());
                    link_pending_ = false;
                } else {
                    link_pending_ = false;
                }
            } else if (hit.node != kInvalidMaterialGuid) {
                editor.select_node(hit.node, io.KeyCtrl);
                dragging_ = true;
                drag_last_mouse_ = io.MousePos;
            } else {
                if (!io.KeyCtrl) {
                    editor.clear_selection();
                }
                box_selecting_ = true;
                box_start_ = io.MousePos;
                link_pending_ = false;
            }
        }
        if (dragging_ && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const Vec2 delta((io.MousePos.x - drag_last_mouse_.x) / zoom,
                             (io.MousePos.y - drag_last_mouse_.y) / zoom);
            if (delta.x != 0.0f || delta.y != 0.0f) {
                for (const MaterialGuid node_id : editor.selection()) {
                    if (const MaterialNode* node = editor.graph().find_node(node_id);
                        node != nullptr) {
                        (void)editor.move_node(node_id, node->position + delta,
                                               editor.clock_now());
                    }
                }
                drag_last_mouse_ = io.MousePos;
            }
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            dragging_ = false;
            if (box_selecting_) {
                const ImVec2 a(std::min(box_start_.x, io.MousePos.x),
                               std::min(box_start_.y, io.MousePos.y));
                const ImVec2 b(std::max(box_start_.x, io.MousePos.x),
                               std::max(box_start_.y, io.MousePos.y));
                for (const MaterialNode& node : editor.graph().nodes()) {
                    const ImVec2 min = graph_to_screen(origin, pan, zoom, node.position);
                    const ImVec2 max(min.x + kNodeWidth * zoom,
                                     min.y + node_height(node) * zoom);
                    if (max.x >= a.x && min.x <= b.x && max.y >= a.y && min.y <= b.y) {
                        editor.select_node(node.id, true);
                    }
                }
                box_selecting_ = false;
            }
        }
        if (box_selecting_) {
            draw->AddRectFilled(box_start_, io.MousePos, IM_COL32(120, 160, 240, 40));
            draw->AddRect(box_start_, io.MousePos, IM_COL32(120, 160, 240, 200));
        }

        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            menu_graph_pos_ = screen_to_graph(origin, pan, zoom, io.MousePos);
            context_node_ = hit.node;
            if (hit.node != kInvalidMaterialGuid) {
                ImGui::OpenPopup("##material_node_menu");
            } else {
                ImGui::OpenPopup("##material_canvas_menu");
            }
        }
        if (ImGui::BeginPopup("##material_canvas_menu")) {
            ImGui::TextDisabled("Add Node");
            ImGui::Separator();
            for (const MaterialNodeDef& def : material_node_library()) {
                if (def.kind == MaterialNodeKind::Output && editor.graph().output_node() != nullptr) {
                    continue;
                }
                if (ImGui::MenuItem(def.name)) {
                    MaterialGuid created = kInvalidMaterialGuid;
                    if (editor.add_node(def.kind, menu_graph_pos_, editor.clock_now(), &created)) {
                        editor.select_node(created);
                    }
                }
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("##material_node_menu")) {
            if (ImGui::MenuItem("Focus")) {
                editor.focus_node(context_node_);
            }
            if (ImGui::MenuItem("Duplicate")) {
                editor.select_node(context_node_);
                (void)editor.duplicate_selection(editor.clock_now());
            }
            if (ImGui::MenuItem("Copy")) {
                editor.select_node(context_node_);
                (void)editor.copy_selection();
            }
            if (ImGui::MenuItem("Delete")) {
                editor.select_node(context_node_);
                (void)editor.delete_selection(editor.clock_now());
            }
            ImGui::EndPopup();
        }

        if (hovered) {
            if (ImGui::IsKeyPressed(ImGuiKey_Delete)) {
                (void)editor.delete_selection(editor.clock_now());
            }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C)) {
                (void)editor.copy_selection();
            }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V)) {
                (void)editor.paste_clipboard(Vec2(24.0f, 24.0f), editor.clock_now());
            }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D)) {
                (void)editor.duplicate_selection(editor.clock_now());
            }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A)) {
                editor.select_all();
            }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z)) {
                (void)editor.undo(editor.clock_now());
            }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y)) {
                (void)editor.redo(editor.clock_now());
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                link_pending_ = false;
            }
        }
        draw->PopClipRect();
    }

    void save_to_buffer(MaterialEditorState& editor) {
        std::filesystem::path path(path_buffer_);
        if (path.empty()) {
            std::string filename = editor.graph().name;
            for (char& character : filename) {
                if (!std::isalnum(static_cast<unsigned char>(character)) && character != '_' &&
                    character != '-') {
                    character = '_';
                }
            }
            path = std::filesystem::path("assets") / "materials" / (filename + ".whalemat");
            std::snprintf(path_buffer_, sizeof(path_buffer_), "%s", path.string().c_str());
        }
        std::string error;
        if (!editor.save_material(path, &error)) {
            editor.set_status("Save failed: " + error);
        }
    }

    void load_from_buffer(MaterialEditorState& editor, f64 now) {
        std::string error;
        if (!editor.load_material(path_buffer_, now, &error)) {
            editor.set_status("Load failed: " + error);
        }
    }

    char name_buffer_[128] = {};
    char path_buffer_[512] = {};
    char param_buffer_[128] = {};
    char texture_buffer_[256] = {};
    char title_buffer_[128] = {};
    char search_buffer_[96] = {};
    bool name_editing_ = false;
    bool path_editing_ = false;
    MaterialGuid edit_node_ = kInvalidMaterialGuid;
    MaterialGuid context_node_ = kInvalidMaterialGuid;
    Vec2 menu_graph_pos_{};
    bool dragging_ = false;
    bool box_selecting_ = false;
    ImVec2 drag_last_mouse_{};
    ImVec2 box_start_{};
    bool link_pending_ = false;
    MaterialGuid link_node_ = kInvalidMaterialGuid;
    MaterialGuid link_pin_ = kInvalidMaterialGuid;
};

} // namespace

const char* material_panel_name() {
    return "Material Editor";
}

std::unique_ptr<Panel> make_material_panel() {
    return std::make_unique<MaterialPanel>();
}

} // namespace whale::editor
