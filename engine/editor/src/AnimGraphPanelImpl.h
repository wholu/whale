#pragma once

// The animation-graph panel implementation, split out of
// engine/editor/src/AnimGraphPanel.cpp by the module-layout split lane.
//
// The class keeps its declarations and data members here; every member body
// lives in the concern units beside it (AnimGraphPanel{Document,Canvas,Details}.cpp),
// and the shared helpers live in AnimGraphPanelSupport.h.

#include "whale/editor/EditorContext.h"

#include "whale/animation/Pose.h"
#include "whale/core/Log.h"
#include "whale/editor/AnimGraphDocument.h"
// The inline definitions of `anim_default_title`, `AnimGraphNode::display_title` and
// `AnimGraphDocument::restore` live in this internal header; without it the units that only
// include the public declaration fail to link.
#include "AnimGraphDocumentSupport.h"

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

namespace whale::editor {

class AnimGraphPanel final : public Panel {
public:
    AnimGraphPanel();

    const char* name() const override { return anim_graph_panel_name(); }

    void draw(EditorContext& context) override;

private:
    void touch_graph();

    void record_undo();

    void undo();

    void redo();

    void recompile(EditorContext& context);

    bool load_source(EditorContext& context, const std::filesystem::path& path);

    void new_document(EditorContext& context);

    void draw_toolbar(EditorContext& context);

    void open_file(EditorContext& context);

    void save_file();

    void draw_source_row(EditorContext& context);

    void draw_canvas(EditorContext& context);

    void frame_all(const ImVec2& canvas_size);

    void draw_details(EditorContext& context);

    bool clip_combo(const char* label, std::string& value);

    void draw_node_details(EditorContext& context);

    void draw_mask_editor(AnimGraphNode* node);

    void draw_state_machine_editor(AnimGraphNode& node);

    static const char* compare_label(anim::CompareOp compare);

    void draw_parameters(EditorContext& context);

    void draw_preview(EditorContext& context);

    void draw_skeleton(ImDrawList* draw, ImVec2 minimum, ImVec2 maximum, const anim::Pose& pose,
                       EditorContext& context) {
        const anim::Skeleton& skeleton = preview_.skeleton();
        const usize bones = std::min<usize>(skeleton.bone_count(), pose.local.size());
        if (bones == 0) {
            return;
        }
        std::vector<Mat4> globals(bones, Mat4::identity());
        std::vector<Vec3> positions(bones);
        for (usize index = 0; index < bones; ++index) {
            const anim::BoneIndex parent = skeleton.bone(index).parent;
            globals[index] = parent < index ? globals[parent] * pose.local[index].matrix()
                                            : pose.local[index].matrix();
            positions[index] = globals[index].transform_point(Vec3{0.0f, 0.0f, 0.0f});
        }
        f32 min_x = positions[0].x;
        f32 max_x = positions[0].x;
        f32 min_y = positions[0].y;
        f32 max_y = positions[0].y;
        for (const Vec3& position : positions) {
            min_x = std::min(min_x, position.x);
            max_x = std::max(max_x, position.x);
            min_y = std::min(min_y, position.y);
            max_y = std::max(max_y, position.y);
        }
        const f32 width = std::max(0.2f, max_x - min_x);
        const f32 height = std::max(0.2f, max_y - min_y);
        const f32 margin = 20.0f;
        const f32 scale = std::max(
            0.01f, std::min((maximum.x - minimum.x - margin * 2.0f) / width,
                            (maximum.y - minimum.y - margin * 2.0f) / height));
        const f32 center_x = (minimum.x + maximum.x) * 0.5f - (min_x + max_x) * 0.5f * scale;
        const f32 center_y = (minimum.y + maximum.y) * 0.5f + (min_y + max_y) * 0.5f * scale;
        const auto project = [&](const Vec3& position) {
            return ImVec2(center_x + position.x * scale, center_y - position.y * scale);
        };
        for (usize index = 0; index < bones; ++index) {
            const anim::BoneIndex parent = skeleton.bone(index).parent;
            if (parent >= index) {
                continue;
            }
            draw->AddLine(project(positions[parent]), project(positions[index]),
                          IM_COL32(120, 210, 160, 230), 2.5f);
        }
        for (usize index = 0; index < bones; ++index) {
            draw->AddCircleFilled(project(positions[index]), 3.2f,
                                  IM_COL32(225, 210, 120, 255));
        }
        draw->AddText(ImVec2(minimum.x + 8.0f, minimum.y + 6.0f), IM_COL32(190, 190, 200, 255),
                      preview_.skeleton().bone_count() > 0 ? "skeleton preview" : "preview");
        (void)context;
    }

    void draw_diagnostics();

    AnimGraphDocument document_;
    AnimGraphPreview preview_;
    anim::Pose pose_;
    bool pose_valid_ = false;

    std::filesystem::path file_path_;
    char path_buffer_[512] = {};
    bool dirty_ = false;
    bool graph_dirty_ = true;
    bool auto_compile_ = true;
    std::string status_;
    std::string compile_error_;

    u64 selected_node_ = 0;
    u64 drag_node_ = 0;
    u64 link_from_ = 0;
    ImVec2 drag_offset_{0.0f, 0.0f};
    ImVec2 add_position_{0.0f, 0.0f};
    ImVec2 pan_{20.0f, 20.0f};
    f32 zoom_ = 1.0f;
    bool panning_ = false;
    bool preview_selected_ = false;
    std::string frame_snapshot_;

    std::vector<std::string> undo_;
    std::vector<std::string> redo_;

    int mask_bone_ = 0;
    bool mask_include_root_ = true;
    std::unordered_map<std::string, f32> live_floats_;
    std::unordered_map<std::string, bool> live_bools_;
};

} // namespace whale::editor
