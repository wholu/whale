#include "whale/editor/EditorContext.h"

#include "whale/sprout/EditorSession.h"
#include "whale/sprout/Nodes.h"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace whale::editor {
namespace {

const char* kSproutPanelName = "Sprout Forest";

void draw_param(whale::sprout::EditorSession& session, whale::sprout::Node& node,
                const std::string& name, whale::sprout::Param& param) {
    bool changed = false;
    ImGui::PushID(name.c_str());
    switch (param.type) {
    case whale::sprout::Param::Type::Float: {
        f32 value = param.as_float();
        if (ImGui::DragFloat(name.c_str(), &value, 0.02f)) {
            param.value = value;
            changed = true;
        }
        break;
    }
    case whale::sprout::Param::Type::Int: {
        i32 value = param.as_int();
        if (ImGui::DragInt(name.c_str(), &value, 1.0f)) {
            param.value = value;
            changed = true;
        }
        break;
    }
    case whale::sprout::Param::Type::Bool: {
        bool value = param.as_bool();
        if (ImGui::Checkbox(name.c_str(), &value)) {
            param.value = value;
            changed = true;
        }
        break;
    }
    case whale::sprout::Param::Type::String: {
        std::array<char, 256> buffer{};
        const std::string current = param.as_string();
        std::snprintf(buffer.data(), buffer.size(), "%s", current.c_str());
        if (ImGui::InputText(name.c_str(), buffer.data(), buffer.size(),
                             ImGuiInputTextFlags_EnterReturnsTrue)) {
            param.value = std::string(buffer.data());
            changed = true;
        }
        break;
    }
    case whale::sprout::Param::Type::Vec3: {
        Vec3 value = param.as_vec3();
        f32 values[3] = {value.x, value.y, value.z};
        if (ImGui::DragFloat3(name.c_str(), values, 0.05f)) {
            param.value = Vec3{values[0], values[1], values[2]};
            changed = true;
        }
        break;
    }
    case whale::sprout::Param::Type::Vec4: {
        Vec4 value = param.as_vec4();
        f32 values[4] = {value.x, value.y, value.z, value.w};
        if (ImGui::DragFloat4(name.c_str(), values, 0.02f)) {
            param.value = Vec4{values[0], values[1], values[2], values[3]};
            changed = true;
        }
        break;
    }
    case whale::sprout::Param::Type::Vec3List: {
        const auto& list = param.as_vec3_list();
        ImGui::TextDisabled("%s: %zu points", name.c_str(), list.size());
        break;
    }
    }
    ImGui::PopID();
    if (changed) {
        (void)session.set_param(node.id, name, param);
    }
}

class SproutPanel final : public Panel {
public:
    const char* name() const override { return sprout_panel_name(); }

    void draw(EditorContext& context) override {
        if (!context.panels.sprout) {
            return;
        }
        if (!ImGui::Begin(name(), &context.panels.sprout, ImGuiWindowFlags_NoCollapse)) {
            ImGui::End();
            return;
        }
        whale::sprout::EditorSession* session = context.sprout;
        if (session == nullptr) {
            ImGui::TextDisabled("Sprout authoring is not available in this host.");
            ImGui::End();
            return;
        }

        ImGui::TextWrapped("Typed point-graph authoring. Generate rebuilds the preview with "
                           "the current seed; Save/Load use the versioned .sprout.json format.");
        ImGui::Separator();

        // Node list + add/remove.
        const float list_height = std::max(120.0f, ImGui::GetTextLineHeightWithSpacing() * 8.0f);
        if (ImGui::BeginChild("sprout_nodes", ImVec2(0.0f, list_height), true)) {
            const std::vector<std::string> labels = session->node_labels();
            for (usize index = 0; index < session->graph().nodes.size(); ++index) {
                const whale::sprout::Node& node = session->graph().nodes[index];
                const bool selected = node.id == session->selected();
                if (ImGui::Selectable(labels[index].c_str(), selected)) {
                    session->select(node.id);
                }
            }
        }
        ImGui::EndChild();

        const std::vector<whale::sprout::NodeInfo>& infos = whale::sprout::node_infos();
        std::vector<const char*> node_types;
        node_types.reserve(infos.size());
        for (const whale::sprout::NodeInfo& info : infos) {
            node_types.push_back(info.label);
        }
        // Member, not a function-local static: the choice belongs to this panel instance.
        ImGui::Combo("##sprout_add_kind", &add_kind_, node_types.data(),
                     static_cast<int>(node_types.size()));
        ImGui::SameLine();
        if (ImGui::Button("Add node")) {
            (void)session->add_node(infos[static_cast<usize>(add_kind_)].kind);
            context.status = "Sprout: added node";
        }
        ImGui::SameLine();
        if (ImGui::Button("Remove")) {
            (void)session->remove_selected();
            context.status = "Sprout: removed node";
        }

        if (whale::sprout::Node* node = session->selected_node(); node != nullptr) {
            ImGui::Separator();
            ImGui::Text("Node #%u  %s", node->id, node->name.c_str());
            bool enabled = node->enabled;
            if (ImGui::Checkbox("Enabled", &enabled)) {
                (void)session->set_enabled(node->id, enabled);
            }
            const whale::sprout::NodeInfo* info = whale::sprout::node_info(node->kind);
            ImGui::TextDisabled("%s / %s", info != nullptr ? info->id : "unknown",
                                info != nullptr ? info->category : "");

            // Input slots: a combo of every node id plus None.
            if (ImGui::TreeNode("Inputs")) {
                for (usize slot = 0; slot < node->inputs.size(); ++slot) {
                    const whale::sprout::NodeId current = node->inputs[slot];
                    std::string preview = current == whale::sprout::kInvalidNode
                                              ? "None"
                                              : "#" + std::to_string(current);
                    if (ImGui::BeginCombo(("input " + std::to_string(slot)).c_str(),
                                          preview.c_str())) {
                        if (ImGui::Selectable("None", current == whale::sprout::kInvalidNode)) {
                            (void)session->disconnect(node->id, static_cast<u32>(slot));
                        }
                        for (const whale::sprout::Node& candidate : session->graph().nodes) {
                            if (candidate.id == node->id) {
                                continue;
                            }
                            const std::string label = "#" + std::to_string(candidate.id) + " " +
                                                      candidate.name;
                            if (ImGui::Selectable(label.c_str(), current == candidate.id)) {
                                (void)session->connect(candidate.id, node->id,
                                                       static_cast<u32>(slot));
                            }
                        }
                        ImGui::EndCombo();
                    }
                }
                ImGui::TreePop();
            }

            if (ImGui::TreeNodeEx("Parameters", ImGuiTreeNodeFlags_DefaultOpen)) {
                for (auto& [param_name, param] : node->params) {
                    draw_param(*session, *node, param_name, param);
                }
                ImGui::TreePop();
            }
        }

        ImGui::Separator();
        if (ImGui::Button("Generate", ImVec2(120.0f, 0.0f))) {
            session->generate();
            context.status = "Sprout: " + session->status();
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear", ImVec2(100.0f, 0.0f))) {
            session->clear_preview();
            context.status = "Sprout: cleared";
        }
        ImGui::SameLine();
        if (ImGui::Button("Save", ImVec2(80.0f, 0.0f))) {
            std::string error;
            if (session->save(save_path_, &error)) {
                context.status = std::string("Sprout: saved ") + save_path_;
            } else {
                context.status = "Sprout: " + error;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Load", ImVec2(80.0f, 0.0f))) {
            std::string error;
            if (session->load(save_path_, &error)) {
                context.status = std::string("Sprout: loaded ") + save_path_;
            } else {
                context.status = "Sprout: " + error;
            }
        }
        ImGui::InputText("Path", save_path_, sizeof(save_path_));

        ImGui::Separator();
        ImGui::TextWrapped("%s", session->status().c_str());
        ImGui::Text("Seed %llu", static_cast<unsigned long long>(session->context().seed));
        const whale::sprout::ExecutionResult& preview = session->preview();
        if (const whale::sprout::InstanceSet* instances = whale::sprout::value_instances(preview.value);
            instances != nullptr) {
            ImGui::Text("Preview: %zu instances", instances->size());
        } else if (const whale::sprout::PointCloud* points = whale::sprout::value_points(preview.value);
                   points != nullptr) {
            ImGui::Text("Preview: %zu points", points->size());
        } else {
            ImGui::TextDisabled("Preview: empty");
        }
        ImGui::Text("Executed %llu nodes, %llu cache hits, %.2f ms",
                    static_cast<unsigned long long>(preview.stats.nodes_executed),
                    static_cast<unsigned long long>(preview.stats.cache_hits),
                    preview.stats.milliseconds);
        ImGui::TextDisabled("Bounds: drag parameters then Generate");
        ImGui::End();
    }

private:
    char save_path_[512] = "assets/sprout/forest.sprout.json";
    int add_kind_ = 0;
};

} // namespace

const char* sprout_panel_name() {
    return kSproutPanelName;
}

std::unique_ptr<Panel> make_sprout_panel() {
    return std::make_unique<SproutPanel>();
}

} // namespace whale::editor
