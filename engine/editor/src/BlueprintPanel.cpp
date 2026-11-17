#include "whale/editor/EditorContext.h"
#include "whale/editor/BlueprintSession.h"

#include "imgui.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {
namespace {

// Blueprint-lite graph, debugger and hot reload
// ---------------------------------------------------------------------------
constexpr f32 kBlueprintNodeWidth = 212.0f;
constexpr f32 kBlueprintTitleHeight = 28.0f;
constexpr f32 kBlueprintPinHeight = 18.0f;

struct BlueprintPinHit {
    blueprint::Node* node = nullptr;
    blueprint::Pin* pin = nullptr;
};

ImU32 pin_color(blueprint::PinType type) {
    switch (type) {
    case blueprint::PinType::Exec:
        return IM_COL32(238, 238, 238, 255);
    case blueprint::PinType::Bool:
        return IM_COL32(220, 92, 92, 255);
    case blueprint::PinType::Int:
        return IM_COL32(90, 200, 220, 255);
    case blueprint::PinType::Float:
        return IM_COL32(120, 210, 130, 255);
    case blueprint::PinType::String:
        return IM_COL32(220, 190, 90, 255);
    }
    return IM_COL32(200, 200, 200, 255);
}

ImU32 node_color(blueprint::NodeKind kind) {
    switch (kind) {
    case blueprint::NodeKind::Event:
        return IM_COL32(142, 46, 52, 255);
    case blueprint::NodeKind::FunctionEntry:
        return IM_COL32(98, 60, 132, 255);
    case blueprint::NodeKind::FunctionResult:
        return IM_COL32(72, 74, 120, 255);
    case blueprint::NodeKind::Branch:
        return IM_COL32(48, 76, 120, 255);
    case blueprint::NodeKind::Sequence:
        return IM_COL32(46, 96, 96, 255);
    case blueprint::NodeKind::Compare:
    case blueprint::NodeKind::Arithmetic:
        return IM_COL32(56, 84, 100, 255);
    case blueprint::NodeKind::Call:
        return IM_COL32(116, 78, 42, 255);
    case blueprint::NodeKind::VariableGet:
    case blueprint::NodeKind::VariableSet:
        return IM_COL32(52, 96, 62, 255);
    case blueprint::NodeKind::Literal:
        return IM_COL32(74, 74, 78, 255);
    }
    return IM_COL32(70, 70, 74, 255);
}

ImVec2 blueprint_node_size(const blueprint::Node& node) {
    const f32 pins = static_cast<f32>(std::max<usize>(node.pins.size(), 1));
    return {kBlueprintNodeWidth, kBlueprintTitleHeight + pins * kBlueprintPinHeight + 12.0f};
}

class BlueprintPanel final : public Panel {
public:
    const char* name() const override { return blueprint_panel_name(); }

    void draw(EditorContext& context) override {
        if (!context.panels.blueprint) {
            return;
        }
        if (!ImGui::Begin(name(), &context.panels.blueprint)) {
            ImGui::End();
            return;
        }
        if (context.blueprint == nullptr) {
            ImGui::TextUnformatted("Blueprint runtime is not attached to this editor context.");
            ImGui::End();
            return;
        }
        BlueprintSession& session = *context.blueprint;

        draw_toolbar(session);
        ImGui::Separator();
        const ImVec2 available = ImGui::GetContentRegionAvail();
        const f32 debug_width = std::max(300.0f, available.x * 0.32f);
        const f32 graph_width = std::max(320.0f, available.x - debug_width - 8.0f);
        draw_canvas(session, ImVec2(graph_width, 0.0f));
        ImGui::SameLine();
        draw_debugger(session, ImVec2(0.0f, 0.0f));
        ImGui::End();
    }

private:
    void draw_toolbar(BlueprintSession& session) {
        if (ImGui::Button("BeginPlay")) {
            session.begin_play();
        }
        ImGui::SameLine();
        if (ImGui::Button("Tick")) {
            session.tick(1.0f / 60.0f);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!session.paused());
        if (ImGui::Button("Continue")) {
            session.resume(false);
        }
        ImGui::SameLine();
        if (ImGui::Button("Step")) {
            session.resume(true);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Pause All")) {
            session.debugger().pause_all();
            session.set_status("Pause all armed");
        }
        ImGui::SameLine();
        if (ImGui::Button("Compile")) {
            (void)session.compile();
        }
        ImGui::SameLine();
        if (ImGui::Button("Hot Reload +1")) {
            session.bump_gold_default();
        }
        ImGui::SameLine();
        if (ImGui::Button("Save")) {
            std::string error;
            if (!session.save(&error)) {
                session.set_status(error);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Load")) {
            std::string error;
            if (!session.load(&error)) {
                session.set_status(error.empty() ? "Load failed" : error);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Add")) {
            ImGui::OpenPopup("##bp_add");
        }
        ImGui::SameLine();
        if (ImGui::Button("Frame All")) {
            fit_requested_ = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("Delete Node")) {
            delete_selected(session);
        }
        if (ImGui::BeginPopup("##bp_add")) {
            add_menu(session);
            ImGui::EndPopup();
        }
        ImGui::Text("%s%s", session.status().c_str(), session.dirty() ? "  *" : "");
        ImGui::SameLine();
        const blueprint::Graph& graph = session.graph();
        const blueprint::BlueprintAsset* asset =
            session.runtime().find_asset(session.asset_id());
        ImGui::TextDisabled("| %s  %zu nodes  %zu links  %zu vars  gen %u",
                            graph.kind == blueprint::GraphKind::Event ? "event graph"
                                                                      : "function graph",
                            graph.nodes.size(), graph.links.size(), graph.variables.size(),
                            asset != nullptr ? asset->generation : 0u);
    }

    void add_menu(BlueprintSession& session) {
        blueprint::Graph& graph = session.graph();
        if (ImGui::MenuItem("Branch")) {
            select_new(session, blueprint::add_branch(graph, add_position_.x, add_position_.y).id);
        }
        if (ImGui::MenuItem("Sequence (2)")) {
            select_new(session,
                       blueprint::add_sequence(graph, 2, add_position_.x, add_position_.y).id);
        }
        if (ImGui::MenuItem("Compare Int >")) {
            select_new(session, blueprint::add_compare(graph, blueprint::CompareOp::Greater,
                                                       blueprint::PinType::Int, add_position_.x,
                                                       add_position_.y)
                                   .id);
        }
        if (ImGui::MenuItem("Arithmetic Int -")) {
            select_new(session, blueprint::add_arithmetic(graph, blueprint::ArithmeticOp::Subtract,
                                                          blueprint::PinType::Int,
                                                          add_position_.x, add_position_.y)
                                   .id);
        }
        if (ImGui::MenuItem("Literal 0")) {
            select_new(session, blueprint::add_literal(graph, blueprint::Literal::of_int(0),
                                                       add_position_.x, add_position_.y)
                                   .id);
        }
        if (ImGui::MenuItem("Call door.open")) {
            select_new(session, blueprint::add_call(graph, "door.open",
                                                    {blueprint::PinType::Float},
                                                    blueprint::PinType::Exec, false,
                                                    add_position_.x, add_position_.y)
                                   .id);
        }
        blueprint::Guid gold = blueprint::kInvalidGuid;
        for (const blueprint::Variable& variable : graph.variables) {
            if (variable.name == "Gold") {
                gold = variable.id;
            }
        }
        if (gold != blueprint::kInvalidGuid) {
            if (ImGui::MenuItem("Get Gold")) {
                select_new(session,
                           blueprint::add_variable_get(graph, gold, add_position_.x, add_position_.y)
                               .id);
            }
            if (ImGui::MenuItem("Set Gold")) {
                select_new(session,
                           blueprint::add_variable_set(graph, gold, add_position_.x, add_position_.y)
                               .id);
            }
        }
        if (ImGui::MenuItem("Custom Event OnUsed")) {
            select_new(session, blueprint::add_event_node(graph, blueprint::EventKind::Custom,
                                                          "OnUsed", add_position_.x, add_position_.y)
                                   .id);
        }
    }

    void select_new(BlueprintSession& session, blueprint::Guid id) {
        session.select_node(id);
        session.mark_dirty();
        add_position_.x += 30.0f;
        add_position_.y += 30.0f;
    }

    void delete_selected(BlueprintSession& session) {
        const blueprint::Guid selected = session.selected_node();
        if (selected == blueprint::kInvalidGuid) {
            return;
        }
        if (session.graph().remove_node(selected)) {
            session.select_node(blueprint::kInvalidGuid);
            session.mark_dirty();
            session.set_status("Deleted node (compile to apply)");
        }
    }

    void fit_graph(const blueprint::Graph& graph, ImVec2 size) {
        if (graph.nodes.empty() || size.x <= 1.0f || size.y <= 1.0f) {
            zoom_ = 1.0f;
            pan_ = ImVec2(24.0f, 24.0f);
            return;
        }
        f32 min_x = graph.nodes.front().x;
        f32 min_y = graph.nodes.front().y;
        f32 max_x = min_x;
        f32 max_y = min_y;
        for (const blueprint::Node& node : graph.nodes) {
            const ImVec2 node_size = blueprint_node_size(node);
            min_x = std::min(min_x, node.x);
            min_y = std::min(min_y, node.y);
            max_x = std::max(max_x, node.x + node_size.x);
            max_y = std::max(max_y, node.y + node_size.y);
        }
        const f32 width = std::max(1.0f, max_x - min_x);
        const f32 height = std::max(1.0f, max_y - min_y);
        zoom_ = std::clamp(std::min((size.x - 36.0f) / width, (size.y - 36.0f) / height), 0.35f,
                           1.2f);
        pan_ = ImVec2(18.0f / zoom_ - min_x, 18.0f / zoom_ - min_y);
        fitted_ = true;
        fit_requested_ = false;
    }

    ImVec2 node_min(const blueprint::Node& node, ImVec2 origin) const {
        return ImVec2(origin.x + (node.x + pan_.x) * zoom_, origin.y + (node.y + pan_.y) * zoom_);
    }

    ImVec2 node_max(const blueprint::Node& node, ImVec2 origin) const {
        const ImVec2 size = blueprint_node_size(node);
        const ImVec2 min = node_min(node, origin);
        return ImVec2(min.x + size.x * zoom_, min.y + size.y * zoom_);
    }

    ImVec2 pin_position(const blueprint::Node& node, const blueprint::Pin& pin, ImVec2 origin) const {
        usize row = 0;
        for (usize index = 0; index < node.pins.size(); ++index) {
            if (node.pins[index].id == pin.id) {
                row = index;
                break;
            }
        }
        const ImVec2 min = node_min(node, origin);
        const ImVec2 max = node_max(node, origin);
        const f32 y = min.y + (kBlueprintTitleHeight + 6.0f +
                               static_cast<f32>(row) * kBlueprintPinHeight + 9.0f) *
                                  zoom_;
        return ImVec2(pin.direction == blueprint::PinDirection::Input ? min.x : max.x, y);
    }

    blueprint::Node* node_at(blueprint::Graph& graph, ImVec2 origin, ImVec2 mouse) const {
        for (auto it = graph.nodes.rbegin(); it != graph.nodes.rend(); ++it) {
            const ImVec2 min = node_min(*it, origin);
            const ImVec2 max = node_max(*it, origin);
            if (mouse.x >= min.x && mouse.y >= min.y && mouse.x <= max.x && mouse.y <= max.y) {
                return &*it;
            }
        }
        return nullptr;
    }

    BlueprintPinHit pin_at(blueprint::Graph& graph, ImVec2 origin, ImVec2 mouse) const {
        BlueprintPinHit hit;
        for (blueprint::Node& node : graph.nodes) {
            const ImVec2 min = node_min(node, origin);
            const ImVec2 max = node_max(node, origin);
            if (mouse.x < min.x - 8.0f || mouse.y < min.y || mouse.x > max.x + 8.0f ||
                mouse.y > max.y) {
                continue;
            }
            for (blueprint::Pin& pin : node.pins) {
                const ImVec2 center = pin_position(node, pin, origin);
                const f32 radius = 7.0f * std::max(zoom_, 0.6f);
                const f32 dx = mouse.x - center.x;
                const f32 dy = mouse.y - center.y;
                if (dx * dx + dy * dy <= radius * radius) {
                    hit.node = &node;
                    hit.pin = &pin;
                    return hit;
                }
            }
        }
        return hit;
    }

    void draw_canvas(BlueprintSession& session, ImVec2 size) {
        if (!ImGui::BeginChild("##bp_canvas", size, ImGuiChildFlags_Borders)) {
            ImGui::EndChild();
            return;
        }
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 canvas = ImGui::GetContentRegionAvail();
        if (fit_requested_ || !fitted_) {
            fit_graph(session.graph(), canvas);
        }
        ImGui::InvisibleButton("##bp_interact", canvas,
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                                   ImGuiButtonFlags_MouseButtonMiddle);
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        blueprint::Graph& graph = session.graph();
        add_position_ = ImVec2((mouse.x - origin.x) / zoom_ - pan_.x,
                               (mouse.y - origin.y) / zoom_ - pan_.y);
        add_position_.x = std::max(add_position_.x, 10.0f);
        add_position_.y = std::max(add_position_.y, 10.0f);

        if (hovered && ImGui::GetIO().MouseWheel != 0.0f) {
            const ImVec2 before((mouse.x - origin.x) / zoom_ - pan_.x,
                                (mouse.y - origin.y) / zoom_ - pan_.y);
            zoom_ = std::clamp(zoom_ * std::pow(1.1f, ImGui::GetIO().MouseWheel), 0.35f, 2.0f);
            pan_ = ImVec2((mouse.x - origin.x) / zoom_ - before.x,
                          (mouse.y - origin.y) / zoom_ - before.y);
        }

        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hovered) {
            const BlueprintPinHit hit = pin_at(graph, origin, mouse);
            if (hit.pin != nullptr && hit.pin->direction == blueprint::PinDirection::Output) {
                link_source_ = hit.pin->id;
                link_dragging_ = true;
                session.select_node(hit.node->id);
            } else if (blueprint::Node* node = node_at(graph, origin, mouse)) {
                session.select_node(node->id);
                dragging_node_ = true;
                drag_node_ = node->id;
                drag_offset_ = ImVec2((mouse.x - origin.x) / zoom_ - pan_.x - node->x,
                                      (mouse.y - origin.y) / zoom_ - pan_.y - node->y);
            } else {
                session.select_node(blueprint::kInvalidGuid);
            }
        }
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Left) && dragging_node_) {
            if (blueprint::Node* node = graph.find_node(drag_node_)) {
                const f32 x = (mouse.x - origin.x) / zoom_ - pan_.x - drag_offset_.x;
                const f32 y = (mouse.y - origin.y) / zoom_ - pan_.y - drag_offset_.y;
                if (x != node->x || y != node->y) {
                    node->x = x;
                    node->y = y;
                    session.mark_dirty();
                }
            }
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            if (link_dragging_) {
                const BlueprintPinHit hit = pin_at(graph, origin, mouse);
                if (hit.pin != nullptr && hit.pin->direction == blueprint::PinDirection::Input &&
                    link_source_ != blueprint::kInvalidGuid) {
                    std::string error;
                    if (!graph.connect(link_source_, hit.pin->id, &error)) {
                        session.set_status(error);
                    } else {
                        session.mark_dirty();
                        session.set_status("Linked pins (compile to apply)");
                    }
                }
                link_dragging_ = false;
                link_source_ = blueprint::kInvalidGuid;
            }
            dragging_node_ = false;
        }
        if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
            const ImVec2 delta = ImGui::GetIO().MouseDelta;
            pan_.x += delta.x / zoom_;
            pan_.y += delta.y / zoom_;
        }
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            if (blueprint::Node* node = node_at(graph, origin, mouse)) {
                context_node_ = node->id;
                session.select_node(node->id);
                ImGui::OpenPopup("##bp_node_menu");
            } else {
                ImGui::OpenPopup("##bp_canvas_menu");
            }
        }
        if (hovered && ImGui::IsKeyPressed(ImGuiKey_Delete)) {
            delete_selected(session);
        }

        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(origin, ImVec2(origin.x + canvas.x, origin.y + canvas.y), true);
        draw->AddRectFilled(origin, ImVec2(origin.x + canvas.x, origin.y + canvas.y),
                            IM_COL32(24, 25, 28, 255));
        const f32 grid = 32.0f * zoom_;
        const f32 start_x = std::fmod(origin.x + pan_.x * zoom_, grid);
        const f32 start_y = std::fmod(origin.y + pan_.y * zoom_, grid);
        for (f32 x = origin.x + start_x; x < origin.x + canvas.x; x += grid) {
            draw->AddLine(ImVec2(x, origin.y), ImVec2(x, origin.y + canvas.y),
                          IM_COL32(255, 255, 255, 14));
        }
        for (f32 y = origin.y + start_y; y < origin.y + canvas.y; y += grid) {
            draw->AddLine(ImVec2(origin.x, y), ImVec2(origin.x + canvas.x, y),
                          IM_COL32(255, 255, 255, 14));
        }

        const blueprint::DebuggerState& debug = session.debugger().state();
        const bool debug_paused = session.debugger().paused();
        for (const blueprint::Link& link : graph.links) {
            const blueprint::Pin* source = graph.find_pin(link.from_pin);
            const blueprint::Pin* target = graph.find_pin(link.to_pin);
            if (source == nullptr || target == nullptr) {
                continue;
            }
            const blueprint::Node* source_node = graph.find_node(source->node);
            const blueprint::Node* target_node = graph.find_node(target->node);
            if (source_node == nullptr || target_node == nullptr) {
                continue;
            }
            const ImVec2 start = pin_position(*source_node, *source, origin);
            const ImVec2 end = pin_position(*target_node, *target, origin);
            const bool on_current =
                debug_paused && (source_node->id == debug.node || target_node->id == debug.node);
            const bool on_previous = debug_paused && (source_node->id == debug.previous_node ||
                                                      target_node->id == debug.previous_node);
            const ImU32 color = on_current ? IM_COL32(120, 255, 150, 255)
                                           : on_previous ? IM_COL32(240, 170, 80, 255)
                                                         : pin_color(source->type);
            const f32 thickness = on_current ? 3.0f : (on_previous ? 2.2f : 1.6f);
            const f32 curve = std::max(40.0f * zoom_, std::fabs(end.x - start.x) * 0.5f);
            draw->AddBezierCubic(start, ImVec2(start.x + curve, start.y),
                                 ImVec2(end.x - curve, end.y), end, color, thickness);
        }

        ImFont* font = ImGui::GetFont();
        const f32 font_size = std::max(10.0f, ImGui::GetFontSize() * zoom_);
        for (blueprint::Node& node : graph.nodes) {
            const ImVec2 min = node_min(node, origin);
            const ImVec2 max = node_max(node, origin);
            const bool selected = node.id == session.selected_node();
            const bool current = debug_paused && node.id == debug.node;
            const bool previous = debug_paused && node.id == debug.previous_node;
            const f32 rounding = 6.0f * zoom_;
            draw->AddRectFilled(ImVec2(min.x + 2.0f, min.y + 3.0f),
                                ImVec2(max.x + 2.0f, max.y + 3.0f), IM_COL32(0, 0, 0, 80),
                                rounding);
            draw->AddRectFilled(min, max, IM_COL32(42, 43, 47, 255), rounding);
            draw->AddRectFilled(min, ImVec2(max.x, min.y + kBlueprintTitleHeight * zoom_),
                                node_color(node.kind), rounding,
                                ImDrawFlags_RoundCornersTop);
            draw->AddRect(min, max,
                          current ? IM_COL32(120, 255, 150, 255)
                                  : selected ? IM_COL32(250, 210, 90, 255)
                                             : previous ? IM_COL32(240, 170, 80, 190)
                                                        : IM_COL32(18, 18, 20, 255),
                          rounding, 0, current ? 3.0f : 1.5f);
            const std::string title =
                node.name.empty() ? std::string(blueprint::node_kind_name(node.kind)) : node.name;
            draw->AddText(font, font_size, ImVec2(min.x + 8.0f * zoom_, min.y + 5.0f * zoom_),
                          IM_COL32(245, 245, 245, 255), title.c_str());
            if (session.debugger().has_node_breakpoint(node.id)) {
                draw->AddCircleFilled(ImVec2(max.x - 10.0f * zoom_, min.y + 10.0f * zoom_),
                                      4.5f * zoom_, IM_COL32(230, 60, 60, 255));
            }
            if (current) {
                draw->AddText(font, font_size * 0.8f,
                              ImVec2(min.x + 8.0f * zoom_,
                                     min.y + (kBlueprintTitleHeight - 2.0f) * zoom_),
                              IM_COL32(190, 255, 200, 255), "executing");
            }
            for (const blueprint::Pin& pin : node.pins) {
                const ImVec2 center = pin_position(node, pin, origin);
                const f32 radius = 4.0f * std::max(zoom_, 0.6f);
                if (pin.type == blueprint::PinType::Exec) {
                    const ImVec2 a(center.x, center.y - radius - 1.0f);
                    const ImVec2 b(center.x, center.y + radius + 1.0f);
                    const ImVec2 c(pin.direction == blueprint::PinDirection::Input
                                       ? center.x + radius + 1.0f
                                       : center.x - radius - 1.0f,
                                   center.y);
                    draw->AddTriangleFilled(a, b, c, pin_color(pin.type));
                } else {
                    draw->AddCircleFilled(center, radius, pin_color(pin.type));
                }
                const ImVec2 text_size =
                    font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, pin.name.c_str());
                const f32 text_x = pin.direction == blueprint::PinDirection::Input
                                       ? min.x + 12.0f * zoom_
                                       : max.x - text_size.x - 12.0f * zoom_;
                draw->AddText(font, font_size, ImVec2(text_x, center.y - font_size * 0.5f),
                              IM_COL32(220, 220, 225, 255), pin.name.c_str());
            }
        }

        if (link_dragging_) {
            const blueprint::Pin* source = graph.find_pin(link_source_);
            if (source != nullptr) {
                if (const blueprint::Node* node = graph.find_node(source->node)) {
                    const ImVec2 start = pin_position(*node, *source, origin);
                    const f32 curve = std::max(40.0f * zoom_, std::fabs(mouse.x - start.x) * 0.5f);
                    draw->AddBezierCubic(start, ImVec2(start.x + curve, start.y),
                                         ImVec2(mouse.x - curve, mouse.y), mouse,
                                         IM_COL32(240, 220, 120, 230), 2.0f);
                }
            }
        }
        draw->PopClipRect();

        if (ImGui::BeginPopup("##bp_node_menu")) {
            const blueprint::Node* node = graph.find_node(context_node_);
            ImGui::TextDisabled("%s", node != nullptr ? node->name.c_str() : "node");
            if (node != nullptr && ImGui::MenuItem("Toggle breakpoint")) {
                session.debugger().toggle_node_breakpoint(node->id);
                session.set_status(session.debugger().has_node_breakpoint(node->id)
                                       ? "Breakpoint set"
                                       : "Breakpoint cleared");
            }
            if (node != nullptr && ImGui::MenuItem("Delete node")) {
                session.select_node(node->id);
                delete_selected(session);
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("##bp_canvas_menu")) {
            add_menu(session);
            ImGui::EndPopup();
        }
        ImGui::EndChild();
    }

    void draw_debugger(BlueprintSession& session, ImVec2 size) {
        if (!ImGui::BeginChild("##bp_debugger", size, ImGuiChildFlags_Borders)) {
            ImGui::EndChild();
            return;
        }
        blueprint::Debugger& debugger = session.debugger();
        const blueprint::DebuggerState& state = debugger.state();
        ImGui::TextUnformatted("VM debugger");
        bool enabled = debugger.enabled();
        if (ImGui::Checkbox("Enabled", &enabled)) {
            debugger.set_enabled(enabled);
        }
        ImGui::SameLine();
        if (debugger.paused()) {
            ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.3f, 1.0f), "PAUSED: %s",
                               state.status.c_str());
        } else {
            ImGui::TextDisabled("running");
        }
        ImGui::Text("entry %s  pc %u  ops %u",
                    state.entry_name.empty() ? "-" : state.entry_name.c_str(), state.pc,
                    state.instructions);
        ImGui::Text("node %016llx  prev %016llx", static_cast<unsigned long long>(state.node),
                    static_cast<unsigned long long>(state.previous_node));
        ImGui::Text("open %d  closed %d  dt %.4f", session.open_calls(), session.closed_calls(),
                    session.last_delta());
        ImGui::Separator();

        if (ImGui::BeginTable("##bp_vars", 2,
                              ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Variable");
            ImGui::TableSetupColumn("Value");
            ImGui::TableHeadersRow();
            for (const BlueprintVariableRow& row : session.variables()) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted(row.name.c_str());
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(row.value.c_str());
                ImGui::SameLine();
                ImGui::TextDisabled("%s", row.type.c_str());
            }
            ImGui::EndTable();
        }

        ImGui::Separator();
        ImGui::TextUnformatted("Watch");
        ImGui::SetNextItemWidth(-70.0f);
        const bool submitted =
            ImGui::InputTextWithHint("##bp_watch", "variable name", watch_input_,
                                     sizeof(watch_input_), ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if ((ImGui::Button("Add##watch") || submitted) && watch_input_[0] != '\0') {
            debugger.add_watch(watch_input_);
            watch_input_[0] = '\0';
        }
        const std::vector<std::string> watch_names = debugger.watch_names();
        for (const std::string& name : watch_names) {
            ImGui::PushID(name.c_str());
            ImGui::TextUnformatted(name.c_str());
            ImGui::SameLine();
            bool found = false;
            std::string value = "<run to sample>";
            for (const blueprint::WatchView& watch : state.watches) {
                if (watch.expression == name) {
                    found = watch.found;
                    value = watch.value;
                }
            }
            ImGui::TextColored(found ? ImVec4(0.6f, 0.9f, 0.6f, 1.0f)
                                     : ImVec4(0.6f, 0.6f, 0.6f, 1.0f),
                               "= %s", value.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) {
                debugger.remove_watch(name);
            }
            ImGui::PopID();
        }

        ImGui::Separator();
        ImGui::TextUnformatted("Breakpoints");
        for (const blueprint::Node& node : session.graph().nodes) {
            if (!debugger.has_node_breakpoint(node.id)) {
                continue;
            }
            ImGui::PushID(static_cast<int>(node.id));
            if (ImGui::SmallButton("x")) {
                debugger.set_node_breakpoint(node.id, false);
            }
            ImGui::SameLine();
            if (ImGui::Selectable(node.name.empty() ? "node" : node.name.c_str(),
                                  node.id == session.selected_node())) {
                session.select_node(node.id);
            }
            ImGui::PopID();
        }
        if (debugger.node_breakpoint_count() == 0) {
            ImGui::TextDisabled("none (right-click a node)");
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear")) {
            debugger.clear_breakpoints();
        }

        ImGui::Separator();
        if (!session.diagnostics().empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.4f, 1.0f), "%zu diagnostic(s)",
                               session.diagnostics().size());
            if (ImGui::BeginChild("##bp_diag", ImVec2(0.0f, 76.0f), ImGuiChildFlags_Borders)) {
                for (const blueprint::Diagnostic& diagnostic : session.diagnostics()) {
                    ImGui::TextWrapped("[%s] %s",
                                       blueprint::diagnostic_severity_name(diagnostic.severity),
                                       diagnostic.message.c_str());
                }
            }
            ImGui::EndChild();
        }
        const blueprint::ReloadReport& reload = session.last_reload();
        if (reload.ok) {
            ImGui::Text("reload #%llu -> #%llu  preserved %u  reset %u",
                        static_cast<unsigned long long>(reload.old_hash),
                        static_cast<unsigned long long>(reload.new_hash), reload.preserved_values,
                        reload.reset_values);
            for (const std::string& warning : reload.warnings) {
                ImGui::TextWrapped("warn: %s", warning.c_str());
            }
        }
        // Opt-in only: the legacy readout above is byte-identical when off.
        if (session.compile_readiness_enabled()) {
            const blueprint::CompileReadiness state = session.compile_readiness();
            const blueprint::CompileReadinessCounts counts =
                session.runtime().compile_state_summary().counts;
            const std::string_view name = blueprint::compile_readiness_name(state);
            ImGui::TextDisabled("compile readiness: %.*s | up-to-date %u stale %u failed %u excluded %u",
                                static_cast<int>(name.size()), name.data(), counts.up_to_date,
                                counts.stale, counts.failed, counts.excluded);
        }
        ImGui::EndChild();
    }

    ImVec2 pan_{24.0f, 24.0f};
    f32 zoom_ = 1.0f;
    bool fitted_ = false;
    bool fit_requested_ = true;
    bool dragging_node_ = false;
    blueprint::Guid drag_node_ = blueprint::kInvalidGuid;
    ImVec2 drag_offset_{0.0f, 0.0f};
    blueprint::Guid link_source_ = blueprint::kInvalidGuid;
    bool link_dragging_ = false;
    blueprint::Guid context_node_ = blueprint::kInvalidGuid;
    ImVec2 add_position_{420.0f, 320.0f};
    char watch_input_[64] = {};
};

} // namespace

std::unique_ptr<Panel> make_blueprint_panel() {
    return std::make_unique<BlueprintPanel>();
}

} // namespace whale::editor
