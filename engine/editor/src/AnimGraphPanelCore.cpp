// AnimGraphPanelCore.cpp - the panel core: construction, the panel name and the per-frame draw.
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

    AnimGraphPanel::AnimGraphPanel() {
        document_ = AnimGraphDocument::make_empty();
        document_.set_name("Untitled");
        std::snprintf(path_buffer_, sizeof(path_buffer_), "%s", ".whale/anim_graph.whaleanim");
    }

    void AnimGraphPanel::draw(EditorContext& context) {
        if (!context.panels.anim_graph) {
            return;
        }
        if (!ImGui::Begin(name(), &context.panels.anim_graph)) {
            ImGui::End();
            return;
        }

        if (graph_dirty_ && auto_compile_ && preview_.has_source()) {
            recompile(context);
        }
        const f32 delta = std::min(ImGui::GetIO().DeltaTime, 0.1f);
        if (preview_.advance(delta, pose_)) {
            pose_valid_ = true;
        }
        frame_snapshot_ = document_.save_json();

        draw_toolbar(context);
        ImGui::Separator();
        draw_source_row(context);
        ImGui::Separator();

        const ImVec2 available = ImGui::GetContentRegionAvail();
        const f32 upper = std::max(240.0f, available.x - 280.0f);
        const f32 split = std::clamp(available.x * 0.62f, 240.0f, upper);
        ImGui::BeginChild("##anim_canvas_host", ImVec2(split, 0.0f), ImGuiChildFlags_None);
        draw_canvas(context);
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##anim_details_host", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
        draw_details(context);
        ImGui::EndChild();

        ImGui::End();
    }


} // namespace whale::editor
