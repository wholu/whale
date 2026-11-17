// AnimGraphPanelCanvas.cpp - the node canvas: interaction, links, panning and framing.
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

    void AnimGraphPanel::draw_canvas(EditorContext& context) {
        (void)context;
        ImGui::TextDisabled("Drag headers to move, drag out pins to wire, right-click to add");
        ImGui::SameLine();
        ImGui::TextDisabled("| zoom %.2fx", static_cast<f64>(zoom_));
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset view")) {
            pan_ = ImVec2(20.0f, 20.0f);
            zoom_ = 1.0f;
        }
        ImGui::SameLine();
        bool frame_requested = false;
        if (ImGui::SmallButton("Frame all")) {
            frame_requested = true;
        }
        const ImVec2 canvas_size = ImGui::GetContentRegionAvail();
        if (frame_requested) {
            frame_all(canvas_size);
        }
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##anim_canvas_input", canvas_size,
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                                   ImGuiButtonFlags_MouseButtonMiddle);
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 minimum = origin;
        const ImVec2 maximum{origin.x + canvas_size.x, origin.y + canvas_size.y};
        draw->AddRectFilled(minimum, maximum, IM_COL32(26, 26, 31, 255));

        const ImGuiIO& io = ImGui::GetIO();
        if (hovered && io.MouseWheel != 0.0f) {
            const ImVec2 before{(io.MousePos.x - minimum.x - pan_.x) / zoom_,
                                (io.MousePos.y - minimum.y - pan_.y) / zoom_};
            zoom_ = std::clamp(zoom_ * (1.0f + io.MouseWheel * 0.12f), 0.35f, 2.5f);
            pan_.x = io.MousePos.x - minimum.x - before.x * zoom_;
            pan_.y = io.MousePos.y - minimum.y - before.y * zoom_;
        }

        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
            panning_ = true;
        }
        if (panning_) {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
                pan_.x += io.MouseDelta.x;
                pan_.y += io.MouseDelta.y;
            } else {
                panning_ = false;
            }
        }

 // Background grid.
        const f32 grid = 32.0f * zoom_;
        const f32 offset_x = std::fmod(pan_.x, grid);
        const f32 offset_y = std::fmod(pan_.y, grid);
        for (f32 x = minimum.x + offset_x; x < maximum.x; x += grid) {
            draw->AddLine(ImVec2(x, minimum.y), ImVec2(x, maximum.y), IM_COL32(40, 40, 46, 255));
        }
        for (f32 y = minimum.y + offset_y; y < maximum.y; y += grid) {
            draw->AddLine(ImVec2(minimum.x, y), ImVec2(maximum.x, y), IM_COL32(40, 40, 46, 255));
        }

 // Edges.
        for (const AnimGraphEdge& edge : document_.edges()) {
            const AnimGraphNode* source = document_.find_node(edge.from);
            const AnimGraphNode* target = document_.find_node(edge.to);
            if (source == nullptr || target == nullptr) {
                continue;
            }
            const AnimPinInfo* source_pin = nullptr;
            for (const AnimPinInfo& pin : anim_node_pins(source->kind)) {
                if (!pin.input) {
                    source_pin = &pin;
                    break;
                }
            }
            const AnimPinInfo* target_pin = nullptr;
            for (const AnimPinInfo& pin : anim_node_pins(target->kind)) {
                if (pin.input && edge.to_pin == pin.name) {
                    target_pin = &pin;
                    break;
                }
            }
            if (source_pin == nullptr || target_pin == nullptr) {
                continue;
            }
            const ImVec2 from_graph = pin_graph_position(*source, *source_pin);
            const ImVec2 to_graph = pin_graph_position(*target, *target_pin);
            const ImVec2 from{origin.x + pan_.x + from_graph.x * zoom_,
                              origin.y + pan_.y + from_graph.y * zoom_};
            const ImVec2 to{origin.x + pan_.x + to_graph.x * zoom_,
                            origin.y + pan_.y + to_graph.y * zoom_};
            const f32 bend = std::max(36.0f, std::fabs(to.x - from.x) * 0.5f);
            draw->AddBezierCubic(from, ImVec2(from.x + bend, from.y), ImVec2(to.x - bend, to.y), to,
                                 IM_COL32(160, 160, 170, 220), 2.0f * zoom_);
        }

        if (link_from_ != 0) {
            const AnimGraphNode* source = document_.find_node(link_from_);
            if (source != nullptr) {
                for (const AnimPinInfo& pin : anim_node_pins(source->kind)) {
                    if (pin.input) {
                        continue;
                    }
                    const ImVec2 graph = pin_graph_position(*source, pin);
                    const ImVec2 from{origin.x + pan_.x + graph.x * zoom_,
                                      origin.y + pan_.y + graph.y * zoom_};
                    draw->AddBezierCubic(from, ImVec2(from.x + 50.0f * zoom_, from.y),
                                         ImVec2(io.MousePos.x - 50.0f, io.MousePos.y), io.MousePos,
                                         IM_COL32(240, 220, 90, 255), 2.0f);
                    break;
                }
            }
        }

 // Nodes.
        for (const AnimGraphNode& node : document_.nodes()) {
            const ImVec2 size = node_size(node);
            const ImVec2 top_left{origin.x + pan_.x + node.x * zoom_,
                                  origin.y + pan_.y + node.y * zoom_};
            const ImVec2 bottom_right{top_left.x + size.x * zoom_,
                                      top_left.y + size.y * zoom_};
            draw->AddRectFilled(top_left, bottom_right, node_color(node.kind), 6.0f * zoom_);
            draw->AddRectFilled(top_left, ImVec2(bottom_right.x, top_left.y + kNodeHeader * zoom_),
                                IM_COL32(255, 255, 255, 22), 6.0f * zoom_,
                                ImDrawFlags_RoundCornersTop);
            const bool selected = node.id == selected_node_;
            draw->AddRect(top_left, bottom_right,
                          selected ? IM_COL32(250, 214, 90, 255) : IM_COL32(0, 0, 0, 180),
                          selected ? 6.0f * zoom_ : 4.0f * zoom_, 0, selected ? 2.5f : 1.0f);

            ImFont* font = ImGui::GetFont();
            const f32 text_size = std::max(10.0f, ImGui::GetFontSize() * zoom_ * 0.92f);
            const ImVec2 title_pos{top_left.x + 8.0f * zoom_, top_left.y + 5.0f * zoom_};
            draw->AddText(font, text_size, title_pos, IM_COL32(240, 240, 245, 255),
                          node.display_title().c_str());

            for (const AnimPinInfo& pin : anim_node_pins(node.kind)) {
                const ImVec2 graph = pin_graph_position(node, pin);
                const ImVec2 screen{origin.x + pan_.x + graph.x * zoom_,
                                    origin.y + pan_.y + graph.y * zoom_};
                draw->AddCircleFilled(screen, kPinRadius * zoom_, pin_color(pin.input));
                draw->AddCircle(screen, kPinRadius * zoom_, IM_COL32(20, 20, 24, 255), 0, 1.2f);
                const f32 label_size = std::max(9.0f, ImGui::GetFontSize() * zoom_ * 0.78f);
                const ImVec2 label_pos{
                    pin.input ? screen.x + 9.0f * zoom_
                              : screen.x - 9.0f * zoom_ -
                                    ImGui::CalcTextSize(pin.name).x * (label_size / ImGui::GetFontSize()),
                    screen.y - label_size * 0.55f};
                draw->AddText(font, label_size, label_pos, IM_COL32(220, 224, 232, 230), pin.name);
            }
        }

        const PinHit pin_hit = hovered ? hit_pin(document_, io.MousePos, origin, pan_, zoom_) : PinHit{};
        const NodeHit node_hit =
            hovered ? hit_node(document_, io.MousePos, origin, pan_, zoom_) : NodeHit{};

        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (pin_hit.valid) {
                selected_node_ = pin_hit.node;
                if (pin_hit.output) {
                    link_from_ = pin_hit.node;
                    status_ = "Drag to an input pin";
                } else if (link_from_ != 0) {
                    std::string reason;
                    if (document_.can_connect(link_from_, pin_hit.node, pin_hit.pin, &reason)) {
                        record_undo();
                        if (document_.connect(link_from_, pin_hit.node, pin_hit.pin)) {
                            touch_graph();
                            status_ = "Connected";
                        }
                    } else {
                        status_ = reason;
                    }
                    link_from_ = 0;
                } else {
                    if (const AnimGraphEdge* edge =
                            document_.input_edge(pin_hit.node, pin_hit.pin);
                        edge != nullptr) {
                        record_undo();
                        (void)document_.disconnect_input(pin_hit.node, pin_hit.pin);
                        touch_graph();
                        status_ = "Disconnected input";
                    }
                }
            } else if (node_hit.valid) {
                selected_node_ = node_hit.node;
                if (node_hit.header) {
                    record_undo();
                    drag_node_ = node_hit.node;
                    const AnimGraphNode* node = document_.find_node(node_hit.node);
                    if (node != nullptr) {
                        const ImVec2 mouse_graph{(io.MousePos.x - origin.x - pan_.x) / zoom_,
                                                 (io.MousePos.y - origin.y - pan_.y) / zoom_};
                        drag_offset_ = ImVec2(mouse_graph.x - node->x, mouse_graph.y - node->y);
                    }
                }
            } else {
                selected_node_ = 0;
                link_from_ = 0;
            }
        }

        if (drag_node_ != 0) {
            const AnimGraphNode* node = document_.find_node(drag_node_);
            if (node != nullptr && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const ImVec2 mouse_graph{(io.MousePos.x - origin.x - pan_.x) / zoom_,
                                         (io.MousePos.y - origin.y - pan_.y) / zoom_};
                const f32 raw_x = mouse_graph.x - drag_offset_.x;
                const f32 raw_y = mouse_graph.y - drag_offset_.y;
 // (pin-aligned node drag snap):

 // default OFF: when off, the original unsnapped coordinates are
 // passed to move_node, so v1 drag positions are byte-identical.
 // Whale has single-node selection, no comment nodes and no
 // culled-widget state; grid step is the panel's 32 (not the reference's
 // GridSnapSize). record_undo/dirty_/touch_graph semantics are
 // unchanged, and no wire/ABI/serialized format changes.
                if (anim_node_snap_enabled()) {
                    const AnimNodeSnapResult snapped = snap_dragged_node_position(
                        raw_x, raw_y, *node, document_, selected_node_, 32.0f,
                        pan_.x, pan_.y, zoom_);
                    document_.move_node(drag_node_, snapped.x, snapped.y);
                } else {
                    document_.move_node(drag_node_, raw_x, raw_y);
                }
                dirty_ = true;
            }
            if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                drag_node_ = 0;
            }
        }

        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && !node_hit.valid &&
            !pin_hit.valid) {
            add_position_ = ImVec2((io.MousePos.x - origin.x - pan_.x) / zoom_,
                                   (io.MousePos.y - origin.y - pan_.y) / zoom_);
            ImGui::OpenPopup("Add Animation Node");
        }
        if (ImGui::BeginPopup("Add Animation Node")) {
            const AnimNodeKind kinds[] = {AnimNodeKind::Clip,     AnimNodeKind::Sequence,
                                          AnimNodeKind::Blend1D,  AnimNodeKind::Layered,
                                          AnimNodeKind::Additive, AnimNodeKind::StateMachine};
            for (const AnimNodeKind kind : kinds) {
                if (ImGui::MenuItem(anim_default_title(kind))) {
                    record_undo();
                    const u64 created = document_.add_node(kind, add_position_.x, add_position_.y);
                    selected_node_ = created;
                    touch_graph();
                }
            }
            ImGui::EndPopup();
        }

        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
            !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Delete) &&
            selected_node_ != 0) {
            record_undo();
            if (document_.remove_node(selected_node_)) {
                selected_node_ = 0;
                touch_graph();
                status_ = "Deleted node";
            }
        }

    }

    void AnimGraphPanel::frame_all(const ImVec2& canvas_size) {
        if (document_.nodes().empty()) {
            return;
        }
        f32 min_x = document_.nodes().front().x;
        f32 min_y = document_.nodes().front().y;
        f32 max_x = min_x;
        f32 max_y = min_y;
        for (const AnimGraphNode& node : document_.nodes()) {
            const ImVec2 size = node_size(node);
            min_x = std::min(min_x, node.x);
            min_y = std::min(min_y, node.y);
            max_x = std::max(max_x, node.x + size.x);
            max_y = std::max(max_y, node.y + size.y);
        }
        const f32 width = std::max(1.0f, max_x - min_x);
        const f32 height = std::max(1.0f, max_y - min_y);
        zoom_ = std::clamp(std::min((canvas_size.x - 60.0f) / width,
                                    (canvas_size.y - 60.0f) / height),
                           0.35f, 1.4f);
        pan_.x = (canvas_size.x - width * zoom_) * 0.5f - min_x * zoom_;
        pan_.y = (canvas_size.y - height * zoom_) * 0.5f - min_y * zoom_;
    }


} // namespace whale::editor
