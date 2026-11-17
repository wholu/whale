#include "whale/editor/EditorContext.h"

#include "whale/editor/EditorScene.h"
#include "whale/editor/Gizmo.h"
#include "whale/editor/Landscape.h"
#include "whale/editor/MotionEditor.h"
#include "whale/editor/Picking.h"
#include "whale/editor/PlaySession.h"
#include "whale/editor/SceneEdit.h"
#include "whale/editor/ViewportRenderer.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "ViewportInput.h"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace whale::editor {
namespace {

class ViewportPanel final : public Panel {
public:
    const char* name() const override { return viewport_panel_name(); }

    void draw(EditorContext& context) override {
        if (!context.panels.viewport) {
            return;
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        const bool open = ImGui::Begin(name(), &context.panels.viewport,
                                       ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        if (!open) {
            ImGui::End();
            return;
        }

        draw_toolbar(context);

        const ImVec2 available = ImGui::GetContentRegionAvail();
        const ImGuiIO& io = ImGui::GetIO();
        const f32 dpi = io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f;
        const u32 pixel_width = static_cast<u32>(
            std::lround(static_cast<f64>(std::max(1.0f, available.x * dpi))));
        const u32 pixel_height = static_cast<u32>(
            std::lround(static_cast<f64>(std::max(1.0f, available.y * dpi))));
        context.viewport_width = pixel_width;
        context.viewport_height = pixel_height;

        if (context.viewport_texture != 0 && available.x > 1.0f && available.y > 1.0f) {
            ImGui::Image(static_cast<ImTextureID>(context.viewport_texture), available);
            const ImVec2 image_min = ImGui::GetItemRectMin();
            const ImVec2 image_size = ImGui::GetItemRectSize();
            context.viewport_hovered = ImGui::IsItemHovered();
            context.viewport_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
            accept_drop(context);
            navigate(context);
 // M13 viewport interaction block (gizmo hit test, scene picking, PIE badge).
 // Keep camera navigation above and picking/gizmo below this line when
 // reconciling with M12.1's viewport input changes.
            interact(context, image_min, image_size);
            draw_motion_overlay(context, image_min, image_size);
        } else {
            ImGui::Dummy(ImVec2(std::max(available.x, 1.0f), std::max(available.y, 1.0f)));
            const ImVec2 min = ImGui::GetItemRectMin();
            const ImVec2 max = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddRectFilled(min, max, IM_COL32(18, 20, 23, 255));
            ImGui::GetWindowDrawList()->AddText(
                ImVec2(min.x + 12.0f, min.y + 12.0f), IM_COL32(140, 146, 158, 255),
                "Viewport target is being created...");
            context.viewport_hovered = false;
        }
        ImGui::End();
    }

private:
 // Compact live overlay on the scene viewport. The panel preview owns the
 // full cost/candidate list; this keeps the running state visible while
 // authoring the world in the same tab group.
    void draw_motion_overlay(EditorContext& context, const ImVec2& image_min,
                             const ImVec2& image_size) {
        if (context.motion == nullptr || !context.panels.motion) {
            return;
        }
        const MotionDebugView& debug = context.motion->debug();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 origin{image_min.x + 14.0f, image_min.y + 14.0f};
        const f32 width = std::min(350.0f, image_size.x - 28.0f);
        const f32 height = 104.0f;
        draw->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height),
                            IM_COL32(12, 15, 20, 190), 4.0f);
        char buffer[256];
        std::snprintf(buffer, sizeof(buffer),
                      "MM  cost %.4f   search %.3f ms\n"
                      "candidates %u / considered %u / filtered %u\n"
                      "chosen %s  frame %u  x%.2f\n"
                      "top: %s",
                      static_cast<f64>(debug.pose_cost), static_cast<f64>(debug.search_ms),
                      debug.candidate_count, debug.considered, debug.filtered,
                      debug.chosen_clip_name.empty() ? "<none>" : debug.chosen_clip_name.c_str(),
                      static_cast<unsigned>(debug.chosen_sample), static_cast<f64>(debug.play_rate),
                      debug.top.empty() ? "<none>" : debug.top.front().clip_name.c_str());
        draw->AddText(nullptr, 0.0f, ImVec2(origin.x + 10.0f, origin.y + 8.0f),
                      IM_COL32(225, 235, 245, 255), buffer);
    }

    void draw_toolbar(EditorContext& context) {
 // Do not force the Y cursor: in a docked window ImGui's window coordinates include
 // the tab bar, so SetCursorPosY(6) would draw the toolbar underneath the tabs and
 // clip it. The first item is already placed at the content start.
        ImGui::SetCursorPosX(8.0f);
        ImGui::TextUnformatted("Perspective");
        ImGui::SameLine();

        PlaySession* session = context.play.session;
        const bool can_play = session != nullptr && !session->playing();
        ImGui::BeginDisabled(!can_play);
        if (ImGui::SmallButton(session != nullptr && session->paused() ? "Resume" : "Play")) {
            if (!session->active()) {
 // M12.1 recovery copy: PIE never edits the document, but a crash while
 // playing still needs the last authored state on disk.
                std::string autosave_error;
                (void)context.document.autosave_before_pie(&autosave_error);
            }
            session->play();
        }
        ImGui::EndDisabled();
        if (!can_play && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(session != nullptr ? "Already playing." : "Play-in-editor is unavailable.");
        }
        ImGui::SameLine();
        const bool can_pause = session != nullptr && session->playing();
        ImGui::BeginDisabled(!can_pause);
        if (ImGui::SmallButton("Pause")) {
            session->pause();
        }
        ImGui::EndDisabled();
        if (!can_pause && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Pause is available while playing.");
        }
        ImGui::SameLine();
        const bool can_step = session != nullptr && !session->playing();
        ImGui::BeginDisabled(!can_step);
        if (ImGui::SmallButton("Step")) {
            session->step();
        }
        ImGui::EndDisabled();
        if (!can_step && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Pause playback before stepping one frame.");
        }
        ImGui::SameLine();
        const bool can_stop = session != nullptr && session->active();
        ImGui::BeginDisabled(!can_stop);
        if (ImGui::SmallButton("Stop")) {
            session->stop();
        }
        ImGui::EndDisabled();
        if (!can_stop && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Stop returns to the edit world.");
        }
        ImGui::SameLine();
        f32 time_scale = session != nullptr ? session->time_scale() : context.play.time_scale;
        ImGui::SetNextItemWidth(72.0f);
        if (ImGui::DragFloat("##time_scale", &time_scale, 0.01f, 0.05f, 4.0f, "x%.2f")) {
            if (session != nullptr) {
                session->set_time_scale(time_scale);
            } else {
                context.play.time_scale = time_scale;
            }
        }
        const char* status = session == nullptr ? "Offline"
                             : session->playing() ? "Playing"
                             : session->paused() ? "Paused"
                                                 : "Stopped";
        const ImVec4 status_color = session != nullptr && session->playing()
                                       ? ImVec4(0.35f, 0.82f, 0.55f, 1.0f)
                                   : session != nullptr && session->paused()
                                       ? ImVec4(0.94f, 0.72f, 0.30f, 1.0f)
                                       : ImVec4(0.58f, 0.62f, 0.68f, 1.0f);
        ImGui::SameLine();
        ImGui::TextColored(status_color, "%s", status);
 // Second toolbar row: gizmo controls. The viewport dock is ~910 logical px at
 // 1600x900, so PIE and transform tools cannot share one row without clipping.
        ImGui::NewLine();
        ImGui::SetCursorPosX(8.0f);
        ImGui::TextDisabled("Gizmo");
        ImGui::SameLine();
        ImGui::BeginDisabled(context.play.session != nullptr && context.play.session->active());
        if (ImGui::SmallButton("Move")) {
            gizmo_.mode = GizmoMode::Translate;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Rotate")) {
            gizmo_.mode = GizmoMode::Rotate;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Scale")) {
            gizmo_.mode = GizmoMode::Scale;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(gizmo_.space == GizmoSpace::World ? "World" : "Local")) {
            gizmo_.space = gizmo_.space == GizmoSpace::World ? GizmoSpace::Local : GizmoSpace::World;
        }
        ImGui::SameLine();
        ImGui::Checkbox("Snap", &snap_latched_);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::SmallButton("?");
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Viewport navigation: hold RMB to look, MMB to pan, use the wheel to dolly, and WASD/QE to fly.");
        }
 // Finish the toolbar line so GetContentRegionAvail() measures the image area.
        ImGui::NewLine();
    }

    void navigate(EditorContext& context) {
        ImGuiIO& io = ImGui::GetIO();
        ViewportInputFrame frame;
        frame.hovered = context.viewport_hovered;
        frame.focused = context.viewport_focused;
        frame.rmb_down = ImGui::IsMouseDown(ImGuiMouseButton_Right);
        frame.mmb_down = ImGui::IsMouseDown(ImGuiMouseButton_Middle);
        frame.escape_pressed = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        frame.focus_lost = io.AppFocusLost;
        frame.text_input = io.WantTextInput;

 // Window relative-mode deltas are authoritative while RMB capture is active;
 // ImGui's absolute MouseDelta is used for the first captured frame and for pan.
        f32 look_x = io.MouseDelta.x;
        f32 look_y = io.MouseDelta.y;
        const bool captured = context.mouse_captured != nullptr && context.mouse_captured();
        if (captured && context.mouse_delta != nullptr) {
            f32 relative_x = 0.0f;
            f32 relative_y = 0.0f;
            context.mouse_delta(relative_x, relative_y);
            look_x = relative_x;
            look_y = relative_y;
        }
 // While PIE owns the world, viewport input belongs to the game world. Drop any
 // editor camera capture before returning so gameplay input cannot also fly the
 // camera, and so the relative-mode mouse does not stay captured.
        const PlaySession* session = context.play.session;
        if (session != nullptr && session->active()) {
            if (input_state_.looking || input_state_.panning) {
                input_state_.looking = false;
                input_state_.panning = false;
                if (context.set_mouse_capture != nullptr) {
                    context.set_mouse_capture(false);
                }
            }
            return;
        }
        frame.look_dx = look_x;
        frame.look_dy = look_y;
        frame.pan_dx = look_x;
        frame.pan_dy = look_y;
        frame.wheel = io.MouseWheel;
        frame.move_forward = ImGui::IsKeyDown(ImGuiKey_W);
        frame.move_back = ImGui::IsKeyDown(ImGuiKey_S);
        frame.move_left = ImGui::IsKeyDown(ImGuiKey_A);
        frame.move_right = ImGui::IsKeyDown(ImGuiKey_D);
        frame.move_up = ImGui::IsKeyDown(ImGuiKey_E);
        frame.move_down = ImGui::IsKeyDown(ImGuiKey_Q);
        frame.fast = io.KeyShift;
        frame.delta_time = static_cast<f32>(io.DeltaTime);

        const ViewportInputActions actions = update_viewport_input(input_state_, frame);
        if (context.set_mouse_capture != nullptr && captured != actions.capture_mouse) {
            context.set_mouse_capture(actions.capture_mouse);
        }

        if (actions.look_dx != 0.0f || actions.look_dy != 0.0f) {
            context.camera.look(actions.look_dx, actions.look_dy);
        }
        if (actions.pan_x != 0.0f || actions.pan_y != 0.0f) {
            context.camera.move({actions.pan_x, actions.pan_y, 0.0f}, 1.0f);
        }
        if (actions.dolly != 0.0f) {
            context.camera.move({0.0f, 0.0f, 1.0f}, actions.dolly);
        }
        if (length_squared(actions.fly_local) > 0.0f) {
            context.camera.move(actions.fly_local, actions.fly_distance);
        }
    }

 // M13: viewport picking, gizmo interaction and the PIE badge. Kept in one block so
 // the M12.1 viewport-input changes can be reconciled by moving only the calls.
    void interact(EditorContext& context, const ImVec2& image_min, const ImVec2& image_size) {
        if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
 // A modal owns the foreground; do not paint gizmo handles over it.
            return;
        }
        const ImGuiIO& io = ImGui::GetIO();
        const Vec2 size{image_size.x, image_size.y};
        if (size.x <= 1.0f || size.y <= 1.0f) {
            return;
        }
        const Vec2 mouse{io.MousePos.x - image_min.x, io.MousePos.y - image_min.y};
        const PlaySession* session = context.play.session;
        const bool play_active = session != nullptr && session->active();

 // E6: landscape edit mode owns the viewport left button. Brush preview rings are
 // drawn on the foreground list; the terrain mesh itself is an R7 renderer feature.
        if (context.landscape != nullptr && !play_active) {
            if (!context.landscape->editing() && landscape_painting_) {
                (void)context.landscape->end_stroke();
                landscape_painting_ = false;
            }
            if (context.landscape->editing()) {
                draw_landscape_tool(context, image_min, size, mouse);
                return;
            }
        }

        if (!play_active && (context.viewport_hovered || context.viewport_focused)) {
            apply_tool_shortcuts(io);
        }
        gizmo_.snap_enabled = snap_latched_ || io.KeyCtrl;
        const bool was_dragging = gizmo_.dragging();
        gizmo_.update(context.scene, context.camera, context.selection.active(), mouse, size,
                      context.viewport_hovered, context.viewport_focused, context.undo, play_active);
 // The gizmo records its own transform undo entry; M12.1's document still needs
 // to learn that the authored scene changed so Save/close prompts fire.
        if (was_dragging && !gizmo_.dragging()) {
            context.document.mark_dirty();
        }

        ImDrawList* foreground = ImGui::GetForegroundDrawList();
        gizmo_.draw(*foreground, Vec2{image_min.x, image_min.y}, size);
        draw_play_badge(context, image_min, size);

        if (!context.viewport_hovered || play_active || io.WantTextInput) {
            return;
        }
        if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left) || gizmo_.consumes_mouse()) {
            return;
        }

        context.scene.transforms().resolve_all();
        const Ray ray = camera_ray(context.camera, mouse, size);
        const auto bounds_for = [this, &context](Entity entity) { return pick_bounds(context, entity); };
 // under the opt-in gate use the detailed first-blocking-hit
 // query (world point/normal + ignore set). The empty span is the pass-through
 // ignore case; Whale has no the reference Actor/Component split yet. Gate-off keeps the
 // exact legacy call and selection semantics.
        const PickHit hit = detailed_pick_enabled()
                                ? pick_nearest_detailed(context.scene.registry(), ray, bounds_for, {})
                                : pick_nearest(context.scene.registry(), ray, bounds_for);
        const bool frame_requested = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        if (!hit.hit()) {
            if (!io.KeyCtrl && !io.KeyShift) {
                context.selection.clear();
                context.status = "Selection cleared";
            }
            return;
        }

        if (io.KeyCtrl) {
            context.selection.toggle(hit.entity);
        } else if (io.KeyShift) {
            context.selection.add(hit.entity);
        } else {
            context.selection.set(hit.entity);
        }
        if (frame_requested) {
            const AABB bounds = pick_bounds(context, hit.entity);
            context.selection.set(hit.entity);
            frame_camera(context.camera, bounds);
            orbit_target_ = bounds.center();
            context.status = "Framed selected entity";
        }
    }

    [[nodiscard]] AABB pick_bounds(EditorContext& context, Entity entity) const {
        if (!context.scene.registry().valid(entity) ||
            !context.scene.registry().has<TransformComponent>(entity) ||
            context.scene.registry().has<HiddenTag>(entity)) {
            return AABB{};
        }
        const Mat4 world = context.scene.transforms().world_matrix(entity);
        const RenderableComponent* renderable =
            context.scene.registry().try_get<RenderableComponent>(entity);
        const AABB local = renderable != nullptr
                               ? context.editor_scene.mesh_bounds(renderable->mesh)
                               : AABB::from_center_extents(Vec3::zero(), {0.5f, 0.5f, 0.5f});
        return world_pick_bounds(local, world);
    }

    void apply_tool_shortcuts(const ImGuiIO& io) {
        if (io.WantTextInput || io.KeyCtrl || io.KeyAlt) {
            return;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_1, false)) {
            gizmo_.mode = GizmoMode::Translate;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_2, false)) {
            gizmo_.mode = GizmoMode::Rotate;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_3, false)) {
            gizmo_.mode = GizmoMode::Scale;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_X, false)) {
            gizmo_.space = gizmo_.space == GizmoSpace::World ? GizmoSpace::Local : GizmoSpace::World;
        }
    }

    void draw_play_badge(EditorContext& context, const ImVec2& image_min, const Vec2& size) {
        const PlaySession* session = context.play.session;
        if (session == nullptr || !session->active()) {
            return;
        }
        ImDrawList* draw_list = ImGui::GetForegroundDrawList();
        draw_list->PushClipRect(image_min, ImVec2(image_min.x + size.x, image_min.y + size.y), true);
        const char* label = session->playing() ? "PLAYING" : "PAUSED";
        char text[96] = {};
        std::snprintf(text, sizeof(text), "%s  %.2fs  x%.2f", label,
                      static_cast<double>(session->play_time()), static_cast<f64>(session->time_scale()));
        const ImVec2 text_size = ImGui::CalcTextSize(text);
        const ImVec2 origin{image_min.x + 12.0f, image_min.y + 12.0f};
        const ImU32 background =
            session->playing() ? IM_COL32(176, 52, 44, 210) : IM_COL32(176, 138, 44, 210);
        draw_list->AddRectFilled(origin, ImVec2(origin.x + text_size.x + 16.0f, origin.y + text_size.y + 8.0f),
                                 background, 4.0f);
        draw_list->AddText(ImVec2(origin.x + 8.0f, origin.y + 4.0f), IM_COL32(255, 255, 255, 255), text);
        draw_list->PopClipRect();
    }

    void accept_drop(EditorContext& context) {
        if (!ImGui::BeginDragDropTarget()) {
            return;
        }
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kAssetPayloadType)) {
            if (payload->DataSize == static_cast<int>(sizeof(AssetDragPayload))) {
                AssetDragPayload data{};
                std::memcpy(&data, payload->Data, sizeof(data));
                if (data.version == kAssetPayloadVersion &&
                    AssetDatabase::classify(data.path) == AssetKind::Gltf) {
                    const Vec3 position = drop_position(context);
                    context.history.begin("Spawn glTF");
                    const Entity entity =
                        context.editor_scene.spawn_gltf(std::filesystem::path(data.path), position);
                    if (entity != kInvalidEntity) {
                        (void)context.history.commit();
                        context.document.mark_dirty();
                        context.selection.set(entity);
                    } else {
                        context.history.cancel();
                    }
                } else {
                    ImGui::SetTooltip("M12 can only spawn glTF meshes.");
                }
            }
        }
        ImGui::EndDragDropTarget();
    }

    void draw_landscape_tool(EditorContext& context, const ImVec2& image_min, const Vec2& size,
                             const Vec2& mouse) {
        LandscapeEditor& editor = *context.landscape;
        const ImGuiIO& io = ImGui::GetIO();
        const bool hovered = context.viewport_hovered && !io.WantTextInput;
        const Ray ray = camera_ray(context.camera, mouse, size);
        if (hovered) {
            editor.update_preview(ray);
        }

        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (editor.update_preview(ray) && editor.begin_stroke()) {
                landscape_painting_ = true;
                editor.apply_stroke(ray);
            }
        } else if (landscape_painting_ && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (hovered) {
                editor.apply_stroke(ray);
            }
        }
        if (landscape_painting_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const bool recorded = editor.end_stroke();
            landscape_painting_ = false;
            if (recorded) {
                context.status = std::string("Landscape ") +
                                 landscape_tool_name(editor.brush().tool) + " stroke";
            }
        }

        draw_brush_rings(context, image_min, size);
    }

    void draw_brush_rings(EditorContext& context, const ImVec2& image_min, const Vec2& size) {
        const LandscapeBrushPreview& preview = context.landscape->preview();
        if (!preview.valid) {
            return;
        }
        ImDrawList* foreground = ImGui::GetForegroundDrawList();
        const f32 aspect = size.x / size.y;
        const Mat4 view_projection = context.camera.view_projection(aspect);
        const auto draw_ring = [&](const std::vector<Vec3>& ring, ImU32 color, f32 thickness) {
            bool has_previous = false;
            ImVec2 previous{};
            for (const Vec3& world : ring) {
                const std::optional<ScreenPoint> projected =
                    project_to_screen(view_projection, world, size);
                if (!projected.has_value()) {
                    has_previous = false;
                    continue;
                }
                const ImVec2 point{image_min.x + projected->position.x,
                                   image_min.y + projected->position.y};
                if (has_previous) {
                    foreground->AddLine(previous, point, color, thickness);
                }
                previous = point;
                has_previous = true;
            }
        };
        draw_ring(preview.outer_ring, IM_COL32(255, 210, 90, 235), 2.0f);
        draw_ring(preview.inner_ring, IM_COL32(255, 210, 90, 110), 1.5f);
        const std::optional<ScreenPoint> center =
            project_to_screen(view_projection, preview.center, size);
        if (center.has_value()) {
            foreground->AddCircleFilled(
                ImVec2{image_min.x + center->position.x, image_min.y + center->position.y}, 4.0f,
                IM_COL32(255, 230, 120, 255));
        }
    }

    ViewportInputState input_state_;
    bool landscape_painting_ = false;

    Vec3 drop_position(EditorContext& context) {
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 size = ImGui::GetItemRectSize();
        const ImGuiIO& io = ImGui::GetIO();
        if (size.x <= 0.0f || size.y <= 0.0f) {
            return context.camera.position() + context.camera.forward() * 5.0f;
        }
        const f32 u = std::clamp((io.MousePos.x - min.x) / size.x, 0.0f, 1.0f);
        const f32 v = std::clamp((io.MousePos.y - min.y) / size.y, 0.0f, 1.0f);
        const f32 aspect = size.x / size.y;
        const Mat4 inverse = (context.camera.projection(aspect) * context.camera.view()).inverse();
        Vec4 near_clip = inverse * Vec4(2.0f * u - 1.0f, 1.0f - 2.0f * v, 0.0f, 1.0f);
        Vec4 far_clip = inverse * Vec4(2.0f * u - 1.0f, 1.0f - 2.0f * v, 1.0f, 1.0f);
        const f32 near_w = near_clip.w;
        const f32 far_w = far_clip.w;
        if (std::abs(near_w) < 1.0e-6f || std::abs(far_w) < 1.0e-6f) {
            return context.camera.position() + context.camera.forward() * 5.0f;
        }
        near_clip = Vec4(near_clip.x / near_w, near_clip.y / near_w, near_clip.z / near_w, 1.0f);
        far_clip = Vec4(far_clip.x / far_w, far_clip.y / far_w, far_clip.z / far_w, 1.0f);
        const Vec3 origin{near_clip.x, near_clip.y, near_clip.z};
        const Vec3 direction = normalize(Vec3{far_clip.x, far_clip.y, far_clip.z} - origin);
        if (std::abs(direction.y) > 1.0e-4f) {
            const f32 t = -origin.y / direction.y;
            if (t > 0.0f && t < 100.0f) {
                Vec3 point = origin + direction * t;
                point.y = 0.5f;
                return point;
            }
        }
        return context.camera.position() + context.camera.forward() * 5.0f;
    }

    Gizmo gizmo_;
    bool snap_latched_ = false;
 // Framing pivot kept for a future orbit control; the renderer camera has no
 // orbit target yet, so frame_camera() only slides along the view axis.
    Vec3 orbit_target_{};
};

} // namespace

std::unique_ptr<Panel> make_viewport_panel() {
    return std::make_unique<ViewportPanel>();
}

} // namespace whale::editor