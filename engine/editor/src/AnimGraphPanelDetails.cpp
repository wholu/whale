// AnimGraphPanelDetails.cpp - the inspector, mask and state-machine editors, parameters, preview and diagnostics.
//
// Split out of engine/editor/src/AnimGraphPanel.cpp by the module-layout split
// lane. The member bodies moved verbatim; the class now lives in
// AnimGraphPanelImpl.h and the shared helpers in AnimGraphPanelSupport.h.

#include "whale/editor/EditorContext.h"

#include "whale/animation/Pose.h"
#include "whale/core/Log.h"
#include "whale/editor/AnimGraphDocument.h"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// The class and the shared helpers live in headers that open and close `namespace whale::editor`
// themselves, so both includes stay outside any namespace: re-opening `whale::editor` nested inside
// itself breaks the definition of `AnimGraphPanel::` members.
#include "AnimGraphPanelImpl.h"
#include "AnimGraphPanelSupport.h"

namespace whale::editor {

    void AnimGraphPanel::draw_details(EditorContext& context) {
        if (ImGui::BeginTabBar("##anim_tabs")) {
            if (ImGui::BeginTabItem("Node")) {
                draw_node_details(context);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Parameters")) {
                draw_parameters(context);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Preview")) {
                draw_preview(context);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Diagnostics")) {
                draw_diagnostics();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }

    bool AnimGraphPanel::clip_combo(const char* label, std::string& value) {
        bool changed = false;
        const std::vector<std::string>& names = preview_.clip_names();
        if (names.empty()) {
            char buffer[128] = {};
            std::snprintf(buffer, sizeof(buffer), "%s", value.c_str());
            if (ImGui::InputText(label, buffer, sizeof(buffer))) {
                value = buffer;
                changed = true;
            }
            return changed;
        }
        if (ImGui::BeginCombo(label, value.empty() ? "<clip>" : value.c_str())) {
            for (const std::string& candidate : names) {
                const bool selected = candidate == value;
                if (ImGui::Selectable(candidate.c_str(), selected)) {
                    value = candidate;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        return changed;
    }

    void AnimGraphPanel::draw_node_details(EditorContext& context) {
        AnimGraphNode* node = document_.find_node(selected_node_);
        if (node == nullptr) {
            ImGui::TextDisabled("Select a node on the canvas.");
            ImGui::Spacing();
            ImGui::TextWrapped("Right-click the canvas to add a Clip, Sequence, Blend 1D, "
                               "Layered, Additive, or State Machine node.");
            return;
        }
        ImGui::PushID(static_cast<int>(node->id));
        ImGui::Text("%s  #%llu", anim_default_title(node->kind),
                    static_cast<unsigned long long>(node->id));
        char title[128] = {};
        std::snprintf(title, sizeof(title), "%s", node->title.c_str());
        if (ImGui::InputText("Title", title, sizeof(title))) {
            node->title = title;
            dirty_ = true;
        }
        if (ImGui::IsItemActivated()) {
            record_undo();
        }

        const auto track = [this](bool changed) {
            if (changed) {
                record_undo();
                touch_graph();
            }
        };

        switch (node->kind) {
        case AnimNodeKind::Clip: {
            track(clip_combo("Clip", node->clip));
            track(ImGui::DragFloat("Play rate", &node->play_rate, 0.01f, -8.0f, 8.0f, "%.2f"));
            track(ImGui::Checkbox("Loop", &node->loop));
            break;
        }
        case AnimNodeKind::Sequence: {
            for (usize index = 0; index < node->clips.size(); ++index) {
                ImGui::PushID(static_cast<int>(index));
                track(clip_combo("##clip", node->clips[index]));
                ImGui::SameLine();
                if (ImGui::SmallButton("X")) {
                    record_undo();
                    node->clips.erase(node->clips.begin() + static_cast<isize>(index));
                    touch_graph();
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
            if (ImGui::SmallButton("Add clip")) {
                record_undo();
                node->clips.push_back(preview_.clip_names().empty()
                                          ? std::string{}
                                          : preview_.clip_names().front());
                touch_graph();
            }
            track(ImGui::DragFloat("Play rate", &node->play_rate, 0.01f, -8.0f, 8.0f, "%.2f"));
            track(ImGui::Checkbox("Loop", &node->loop));
            break;
        }
        case AnimNodeKind::Blend1D: {
            track(ImGui::DragFloat("Position", &node->position, 0.01f, -10.0f, 10.0f, "%.3f"));
            for (usize index = 0; index < node->samples.size(); ++index) {
                ImGui::PushID(static_cast<int>(index));
                ImGui::SetNextItemWidth(70.0f);
                track(ImGui::DragFloat("##position", &node->samples[index].position, 0.01f, -10.0f,
                                       10.0f, "%.2f"));
                ImGui::SameLine();
                track(clip_combo("##clip", node->samples[index].clip));
                ImGui::SameLine();
                if (ImGui::SmallButton("X")) {
                    record_undo();
                    node->samples.erase(node->samples.begin() + static_cast<isize>(index));
                    touch_graph();
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
            if (ImGui::SmallButton("Add sample")) {
                record_undo();
                const f32 position = node->samples.empty() ? 0.0f : node->samples.back().position + 1.0f;
                node->samples.push_back(
                    {position, preview_.clip_names().empty() ? std::string{}
                                                             : preview_.clip_names().front()});
                touch_graph();
            }
            track(ImGui::DragFloat("Play rate", &node->play_rate, 0.01f, -8.0f, 8.0f, "%.2f"));
            track(ImGui::Checkbox("Loop", &node->loop));
            break;
        }
        case AnimNodeKind::Layered: {
            track(ImGui::SliderFloat("Alpha", &node->alpha, 0.0f, 1.0f, "%.3f"));
            draw_mask_editor(node);
            break;
        }
        case AnimNodeKind::Additive: {
            track(ImGui::SliderFloat("Alpha", &node->alpha, 0.0f, 1.0f, "%.3f"));
            ImGui::TextWrapped("Additive input is applied as a delta relative to the bind pose.");
            break;
        }
        case AnimNodeKind::StateMachine: {
            draw_state_machine_editor(*node);
            break;
        }
        case AnimNodeKind::Output: {
            ImGui::TextDisabled("Final pose consumed by the preview and runtime.");
            break;
        }
        }

        ImGui::Separator();
        ImGui::TextDisabled("Incoming wires");
        for (const AnimPinInfo& pin : anim_node_pins(node->kind)) {
            if (!pin.input) {
                continue;
            }
            const AnimGraphEdge* edge = document_.input_edge(node->id, pin.name);
            ImGui::Text("%s:", pin.name);
            ImGui::SameLine();
            if (edge == nullptr) {
                ImGui::TextDisabled("unconnected");
            } else {
                const AnimGraphNode* source = document_.find_node(edge->from);
                ImGui::Text("%s #%llu", source != nullptr ? anim_default_title(source->kind) : "?",
                            static_cast<unsigned long long>(edge->from));
                ImGui::SameLine();
                if (ImGui::SmallButton("Disconnect")) {
                    record_undo();
                    (void)document_.disconnect_input(node->id, pin.name);
                    touch_graph();
                }
            }
        }

        if (node->kind != AnimNodeKind::Output) {
            ImGui::Separator();
            if (ImGui::Button("Delete node")) {
                record_undo();
                if (document_.remove_node(node->id)) {
                    selected_node_ = 0;
                    touch_graph();
                }
            }
        }
        ImGui::PopID();
        (void)context;
    }

    void AnimGraphPanel::draw_mask_editor(AnimGraphNode* node) {
        if (!preview_.has_source()) {
            ImGui::TextDisabled("Load a source to edit the per-bone mask.");
            return;
        }
        const usize bones = preview_.skeleton().bone_count();
        if (ImGui::CollapsingHeader("Bone mask")) {
            if (ImGui::Button("All")) {
                record_undo();
                node->mask.assign(bones, 1.0f);
                touch_graph();
            }
            ImGui::SameLine();
            if (ImGui::Button("None")) {
                record_undo();
                node->mask.assign(bones, 0.0f);
                touch_graph();
            }
            ImGui::SameLine();
            if (ImGui::Button("Clear (all 1)")) {
                record_undo();
                node->mask.clear();
                touch_graph();
            }
            ImGui::SetNextItemWidth(90.0f);
            ImGui::DragInt("Subtree bone", &mask_bone_, 0.1f, 0,
                           static_cast<int>(bones > 0 ? bones - 1 : 0));
            ImGui::SameLine();
            ImGui::Checkbox("Include root", &mask_include_root_);
            if (ImGui::Button("Apply subtree mask")) {
                record_undo();
                node->mask.assign(bones, 0.0f);
                anim::fill_bone_mask(std::span<f32>(node->mask.data(), node->mask.size()), 0.0f);
                anim::set_subtree_mask(preview_.skeleton(),
                                       static_cast<anim::BoneIndex>(mask_bone_), 1.0f,
                                       std::span<f32>(node->mask.data(), node->mask.size()),
                                       mask_include_root_);
                touch_graph();
            }
            if (!node->mask.empty()) {
                f32 minimum = node->mask.front();
                f32 maximum = node->mask.front();
                for (const f32 value : node->mask) {
                    minimum = std::min(minimum, value);
                    maximum = std::max(maximum, value);
                }
                ImGui::TextDisabled("%zu weights, range %.2f .. %.2f", node->mask.size(),
                                    static_cast<f64>(minimum), static_cast<f64>(maximum));
            }
        }
    }

    void AnimGraphPanel::draw_state_machine_editor(AnimGraphNode& node) {
        if (ImGui::CollapsingHeader("States", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (ImGui::BeginTable("##sm_states", 5,
                                  ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                      ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Name");
                ImGui::TableSetupColumn("Clip");
                ImGui::TableSetupColumn("Speed");
                ImGui::TableSetupColumn("Loop");
                ImGui::TableSetupColumn("");
                ImGui::TableHeadersRow();
                for (usize index = 0; index < node.states.size(); ++index) {
                    AnimState& state = node.states[index];
                    ImGui::PushID(static_cast<int>(index));
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    char name[64] = {};
                    std::snprintf(name, sizeof(name), "%s", state.name.c_str());
                    if (ImGui::InputText("##name", name, sizeof(name))) {
                        state.name = name;
                        touch_graph();
                    }
                    if (ImGui::IsItemActivated()) {
                        record_undo();
                    }
                    ImGui::TableSetColumnIndex(1);
                    if (clip_combo("##clip", state.clip)) {
                        touch_graph();
                    }
                    ImGui::TableSetColumnIndex(2);
                    if (ImGui::DragFloat("##speed", &state.speed, 0.01f, -8.0f, 8.0f, "%.2f")) {
                        touch_graph();
                    }
                    if (ImGui::IsItemActivated()) {
                        record_undo();
                    }
                    ImGui::TableSetColumnIndex(3);
                    if (ImGui::Checkbox("##loop", &state.loop)) {
                        touch_graph();
                    }
                    ImGui::TableSetColumnIndex(4);
                    if (ImGui::SmallButton("X")) {
                        record_undo();
                        node.states.erase(node.states.begin() + static_cast<isize>(index));
                        if (node.default_state >= node.states.size() && !node.states.empty()) {
                            node.default_state = static_cast<u16>(node.states.size() - 1);
                        }
                        touch_graph();
                        ImGui::PopID();
                        break;
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            if (ImGui::SmallButton("Add state")) {
                record_undo();
                node.states.push_back({"State " + std::to_string(node.states.size()),
                                       preview_.clip_names().empty() ? std::string{}
                                                                     : preview_.clip_names().front(),
                                       1.0f, true});
                touch_graph();
            }
            ImGui::SameLine();
            int default_state = static_cast<int>(node.default_state);
            ImGui::SetNextItemWidth(140.0f);
            if (ImGui::DragInt("Default", &default_state, 0.1f, 0,
                               static_cast<int>(node.states.empty() ? 0 : node.states.size() - 1))) {
                node.default_state = static_cast<u16>(default_state);
                touch_graph();
            }
        }

        if (ImGui::CollapsingHeader("Transitions", ImGuiTreeNodeFlags_DefaultOpen)) {
            std::vector<const char*> state_names;
            state_names.reserve(node.states.size());
            for (const AnimState& state : node.states) {
                state_names.push_back(state.name.c_str());
            }
            for (usize index = 0; index < node.transitions.size(); ++index) {
                AnimTransition& transition = node.transitions[index];
                ImGui::PushID(static_cast<int>(index));
                const std::string header = transition.from + " -> " + transition.to + "##" +
                                           std::to_string(index);
                if (ImGui::CollapsingHeader(header.c_str())) {
                    const auto combo_state = [&](const char* label, std::string& value) {
                        bool changed = false;
                        const char* preview = value.empty() ? "<state>" : value.c_str();
                        if (ImGui::BeginCombo(label, preview)) {
                            for (const char* state_name : state_names) {
                                if (ImGui::Selectable(state_name, value == state_name)) {
                                    value = state_name;
                                    changed = true;
                                }
                            }
                            ImGui::EndCombo();
                        }
                        return changed;
                    };
                    if (combo_state("From", transition.from)) {
                        touch_graph();
                    }
                    if (combo_state("To", transition.to)) {
                        touch_graph();
                    }
                    if (ImGui::DragFloat("Blend duration", &transition.duration, 0.01f, 0.0f, 5.0f,
                                         "%.3f")) {
                        touch_graph();
                    }
                    if (ImGui::IsItemActivated()) {
                        record_undo();
                    }
                    int priority = static_cast<int>(transition.priority);
                    if (ImGui::DragInt("Priority", &priority, 0.1f, 0, 255)) {
                        transition.priority = static_cast<u32>(priority);
                        touch_graph();
                    }
                    if (ImGui::IsItemActivated()) {
                        record_undo();
                    }
                    if (ImGui::Checkbox("Consume trigger", &transition.consume_trigger)) {
                        touch_graph();
                    }
                    if (ImGui::Checkbox("Exit time", &transition.has_exit_time)) {
                        touch_graph();
                    }
                    if (transition.has_exit_time) {
                        if (ImGui::DragFloat("Exit time", &transition.exit_time, 0.01f, 0.0f, 30.0f,
                                             "%.3f")) {
                            touch_graph();
                        }
                        if (ImGui::IsItemActivated()) {
                            record_undo();
                        }
                    }
                    if (ImGui::Checkbox("Reset target", &transition.reset_target)) {
                        touch_graph();
                    }

                    ImGui::TextDisabled("Conditions");
                    for (usize condition_index = 0;
                         condition_index < transition.conditions.size(); ++condition_index) {
                        AnimCondition& condition = transition.conditions[condition_index];
                        ImGui::PushID(static_cast<int>(condition_index));
                        if (!document_.parameters().empty()) {
                            const char* preview = condition.parameter.empty()
                                                      ? "<parameter>"
                                                      : condition.parameter.c_str();
                            ImGui::SetNextItemWidth(130.0f);
                            if (ImGui::BeginCombo("##parameter", preview)) {
                                for (const AnimParameter& parameter : document_.parameters()) {
                                    if (ImGui::Selectable(parameter.name.c_str(),
                                                          condition.parameter == parameter.name)) {
                                        condition.parameter = parameter.name;
                                        touch_graph();
                                    }
                                }
                                ImGui::EndCombo();
                            }
                        }
                        ImGui::SameLine();
                        ImGui::SetNextItemWidth(110.0f);
                        if (ImGui::BeginCombo("##compare", compare_label(condition.compare))) {
                            const anim::CompareOp options[] = {
                                anim::CompareOp::Greater, anim::CompareOp::GreaterEqual,
                                anim::CompareOp::Less,    anim::CompareOp::LessEqual,
                                anim::CompareOp::Equal,   anim::CompareOp::NotEqual};
                            for (const anim::CompareOp option : options) {
                                if (ImGui::Selectable(compare_label(option),
                                                      condition.compare == option)) {
                                    condition.compare = option;
                                    touch_graph();
                                }
                            }
                            ImGui::EndCombo();
                        }
                        ImGui::SameLine();
                        ImGui::SetNextItemWidth(70.0f);
                        if (ImGui::DragFloat("##value", &condition.value, 0.01f, -100.0f, 100.0f,
                                             "%.2f")) {
                            touch_graph();
                        }
                        if (ImGui::IsItemActivated()) {
                            record_undo();
                        }
                        ImGui::SameLine();
                        if (ImGui::SmallButton("X")) {
                            record_undo();
                            transition.conditions.erase(
                                transition.conditions.begin() + static_cast<isize>(condition_index));
                            touch_graph();
                            ImGui::PopID();
                            break;
                        }
                        ImGui::PopID();
                    }
                    if (ImGui::SmallButton("Add condition")) {
                        record_undo();
                        transition.conditions.push_back(
                            {document_.parameters().empty() ? std::string{}
                                                            : document_.parameters().front().name,
                             anim::CompareOp::GreaterEqual, 1.0f});
                        touch_graph();
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Delete transition")) {
                        record_undo();
                        node.transitions.erase(node.transitions.begin() +
                                               static_cast<isize>(index));
                        touch_graph();
                        ImGui::PopID();
                        break;
                    }
                }
                ImGui::PopID();
            }
            if (ImGui::SmallButton("Add transition")) {
                record_undo();
                AnimTransition transition;
                if (!node.states.empty()) {
                    transition.from = node.states.front().name;
                    transition.to = node.states.back().name;
                }
                node.transitions.push_back(std::move(transition));
                touch_graph();
            }
        }
    }

    const char* AnimGraphPanel::compare_label(anim::CompareOp compare) {
        switch (compare) {
        case anim::CompareOp::Greater:
            return ">";
        case anim::CompareOp::GreaterEqual:
            return ">=";
        case anim::CompareOp::Less:
            return "<";
        case anim::CompareOp::LessEqual:
            return "<=";
        case anim::CompareOp::Equal:
            return "==";
        case anim::CompareOp::NotEqual:
            return "!=";
        }
        return "==";
    }

    void AnimGraphPanel::draw_parameters(EditorContext& context) {
        ImGui::TextDisabled("Graph parameters drive state-machine conditions.");
        for (usize index = 0; index < document_.parameters().size(); ++index) {
            AnimParameter& parameter = document_.parameters()[index];
            ImGui::PushID(static_cast<int>(index));
            char name[64] = {};
            std::snprintf(name, sizeof(name), "%s", parameter.name.c_str());
            ImGui::SetNextItemWidth(130.0f);
            if (ImGui::InputText("##name", name, sizeof(name))) {
                parameter.name = name;
                touch_graph();
            }
            if (ImGui::IsItemActivated()) {
                record_undo();
            }
            ImGui::SameLine();
            const char* type_name = parameter.type == anim::ParameterType::Float
                                        ? "float"
                                        : (parameter.type == anim::ParameterType::Bool ? "bool"
                                                                                       : "trigger");
            ImGui::SetNextItemWidth(80.0f);
            if (ImGui::BeginCombo("##type", type_name)) {
                if (ImGui::Selectable("float", parameter.type == anim::ParameterType::Float)) {
                    parameter.type = anim::ParameterType::Float;
                    touch_graph();
                }
                if (ImGui::Selectable("bool", parameter.type == anim::ParameterType::Bool)) {
                    parameter.type = anim::ParameterType::Bool;
                    touch_graph();
                }
                if (ImGui::Selectable("trigger", parameter.type == anim::ParameterType::Trigger)) {
                    parameter.type = anim::ParameterType::Trigger;
                    touch_graph();
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            switch (parameter.type) {
            case anim::ParameterType::Float: {
                ImGui::SetNextItemWidth(90.0f);
                if (ImGui::DragFloat("##default", &parameter.default_float, 0.01f, -100.0f, 100.0f,
                                     "%.2f")) {
                    touch_graph();
                    live_floats_[parameter.name] = parameter.default_float;
                    preview_.set_float(parameter.name, parameter.default_float);
                }
                if (ImGui::IsItemActivated()) {
                    record_undo();
                }
                break;
            }
            case anim::ParameterType::Bool:
                if (ImGui::Checkbox("##default", &parameter.default_bool)) {
                    touch_graph();
                    live_bools_[parameter.name] = parameter.default_bool;
                    preview_.set_bool(parameter.name, parameter.default_bool);
                }
                break;
            case anim::ParameterType::Trigger:
                ImGui::TextDisabled("trigger");
                break;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) {
                record_undo();
                document_.parameters().erase(document_.parameters().begin() +
                                             static_cast<isize>(index));
                touch_graph();
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        if (ImGui::Button("Add float")) {
            record_undo();
            document_.parameters().push_back({"Float", anim::ParameterType::Float, 0.0f, false});
            touch_graph();
        }
        ImGui::SameLine();
        if (ImGui::Button("Add bool")) {
            record_undo();
            document_.parameters().push_back({"Bool", anim::ParameterType::Bool, 0.0f, false});
            touch_graph();
        }
        ImGui::SameLine();
        if (ImGui::Button("Add trigger")) {
            record_undo();
            document_.parameters().push_back({"Trigger", anim::ParameterType::Trigger, 0.0f, false});
            touch_graph();
        }

        ImGui::Separator();
        ImGui::TextDisabled("Live values");
        if (preview_.compiled()) {
            for (const AnimParameter& parameter : document_.parameters()) {
                if (parameter.name.empty()) {
                    continue;
                }
                ImGui::PushID(parameter.name.c_str());
                if (parameter.type == anim::ParameterType::Float) {
                    f32 value = preview_.parameters().get_float(anim::hash_name(parameter.name));
                    ImGui::SetNextItemWidth(140.0f);
                    if (ImGui::DragFloat(parameter.name.c_str(), &value, 0.01f, -100.0f, 100.0f,
                                         "%.2f")) {
                        live_floats_[parameter.name] = value;
                        preview_.set_float(parameter.name, value);
                    }
                } else if (parameter.type == anim::ParameterType::Bool) {
                    bool value = preview_.parameters().get_bool(anim::hash_name(parameter.name));
                    if (ImGui::Checkbox(parameter.name.c_str(), &value)) {
                        live_bools_[parameter.name] = value;
                        preview_.set_bool(parameter.name, value);
                    }
                } else {
                    if (ImGui::Button(("Fire " + parameter.name).c_str())) {
                        preview_.set_trigger(parameter.name);
                    }
                }
                ImGui::PopID();
            }
            if (ImGui::SmallButton("Reset live values")) {
                live_floats_.clear();
                live_bools_.clear();
                if (preview_.has_source()) {
                    recompile(context);
                }
            }
        } else {
            ImGui::TextDisabled("Compile with a source loaded to edit live values.");
        }
    }

    void AnimGraphPanel::draw_preview(EditorContext& context) {
        if (!preview_.has_source() || !preview_.compiled()) {
            ImGui::TextWrapped("Load a glTF source and compile to preview the graph.");
            return;
        }
        if (ImGui::Button(preview_.playing() ? "Pause" : "Play")) {
            preview_.set_playing(!preview_.playing());
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset time")) {
            preview_.reset_time();
        }
        ImGui::SameLine();
        f32 speed = preview_.time_scale();
        ImGui::SetNextItemWidth(160.0f);
        if (ImGui::DragFloat("Speed", &speed, 0.01f, 0.0f, 4.0f, "%.2fx")) {
            preview_.set_time_scale(speed);
        }
        const f32 length = preview_length(preview_);
        f32 time = preview_.time();
        ImGui::SetNextItemWidth(220.0f);
        if (ImGui::SliderFloat("Time", &time, 0.0f, length, "%.2f s")) {
            preview_.set_time(time);
        }
        ImGui::Checkbox("Show selected node", &preview_selected_);

        const anim::Pose* displayed = pose_valid_ ? &pose_ : nullptr;
        if (preview_selected_) {
            if (const anim::Pose* node_pose =
                    preview_.compiled_graph().node_pose(selected_node_);
                node_pose != nullptr) {
                displayed = node_pose;
            }
        }
        const ImVec2 size = ImGui::GetContentRegionAvail();
        const ImVec2 minimum = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(std::max(size.x, 80.0f), std::max(size.y, 120.0f)));
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(minimum, ImVec2(minimum.x + size.x, minimum.y + size.y),
                            IM_COL32(20, 20, 24, 255), 4.0f);
        if (displayed == nullptr || displayed->local.size() == 0) {
            draw->AddText(ImVec2(minimum.x + 12.0f, minimum.y + 12.0f),
                          IM_COL32(200, 200, 210, 255), "No pose yet");
            return;
        }
        draw_skeleton(draw, minimum, ImVec2(minimum.x + size.x, minimum.y + size.y), *displayed,
                      context);
        ImGui::TextDisabled("%zu bones, %.2f s", preview_.skeleton().bone_count(),
                            static_cast<f64>(preview_.time()));
    }

    void AnimGraphPanel::draw_diagnostics() {
        const std::vector<AnimGraphDiagnostic>& diagnostics = preview_.diagnostics();
        if (diagnostics.empty()) {
            ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.6f, 1.0f), "No diagnostics.");
            return;
        }
        for (const AnimGraphDiagnostic& diagnostic : diagnostics) {
            const bool error = diagnostic.severity == AnimGraphDiagnostic::Severity::Error;
            const ImVec4 color = error ? ImVec4(1.0f, 0.5f, 0.4f, 1.0f)
                                       : ImVec4(0.95f, 0.8f, 0.35f, 1.0f);
            ImGui::PushID(static_cast<int>(&diagnostic - diagnostics.data()));
            if (ImGui::Selectable(
                    (std::string(error ? "ERROR  " : "WARN   ") + diagnostic.message).c_str())) {
                if (diagnostic.node != 0) {
                    selected_node_ = diagnostic.node;
                    status_ = "Focused node " + std::to_string(diagnostic.node);
                }
            }
            ImGui::SameLine();
            ImGui::TextColored(color, "node %llu%s%s",
                               static_cast<unsigned long long>(diagnostic.node),
                               diagnostic.pin.empty() ? "" : "  pin ", diagnostic.pin.c_str());
            ImGui::PopID();
        }
    }


} // namespace whale::editor
