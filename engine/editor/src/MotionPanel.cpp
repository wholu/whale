#include "whale/editor/EditorContext.h"

#include "whale/animation/Pose.h"
#include "whale/editor/MotionEditor.h"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace whale::editor {
namespace {

[[nodiscard]] ImU32 tag_color(u32 mask) {
    if ((mask & anim::kMotionTagMirror) != 0) {
        return IM_COL32(90, 160, 220, 255);
    }
    if ((mask & anim::kMotionTagIdle) != 0) {
        return IM_COL32(150, 150, 160, 255);
    }
    if ((mask & anim::kMotionTagRun) != 0 || (mask & anim::kMotionTagSprint) != 0) {
        return IM_COL32(230, 140, 70, 255);
    }
    if ((mask & anim::kMotionTagWalk) != 0) {
        return IM_COL32(110, 200, 130, 255);
    }
    if ((mask & anim::kMotionTagTurn) != 0) {
        return IM_COL32(210, 110, 190, 255);
    }
    return IM_COL32(180, 180, 180, 255);
}

[[nodiscard]] Vec3 yaw_rotate(const Vec3& value, f32 yaw) {
    const f32 cosine = std::cos(yaw);
    const f32 sine = std::sin(yaw);
    return {value.x * cosine + value.z * sine, value.y, -value.x * sine + value.z * cosine};
}

class MotionPanel final : public Panel {
public:
    const char* name() const override { return motion_panel_name(); }

    void draw(EditorContext& context) override {
        if (!context.panels.motion) {
            return;
        }
        MotionEditorSession* session = context.motion;
        if (session == nullptr) {
            return;
        }
        if (focus_once_) {
            ImGui::SetNextWindowFocus();
            focus_once_ = false;
        }
        if (!ImGui::Begin(name(), &context.panels.motion)) {
            ImGui::End();
            return;
        }
        if (!initialized_) {
            initialized_ = true;
            if (!context.assets.root().empty()) {
                const std::string character = (context.assets.root() / "character.gltf").string();
                std::snprintf(gltf_path_, sizeof(gltf_path_), "%s", character.c_str());
            }
        }

        const ImVec2 available = ImGui::GetContentRegionAvail();
        const f32 controls_width = std::clamp(available.x * 0.42f, 360.0f, 520.0f);
        ImGui::BeginChild("##mm_controls", ImVec2(controls_width, 0.0f), ImGuiChildFlags_None);
        draw_controls(context, *session);
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##mm_preview", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
        draw_preview(*session);
        ImGui::EndChild();
        ImGui::End();
    }

private:
    void draw_controls(EditorContext& context, MotionEditorSession& session) {
        const std::string status = status_.empty() ? context.status : status_;
        ImGui::TextUnformatted("Motion matching database");
        ImGui::SameLine();
        ImGui::TextDisabled("%s", status.c_str());
        if (!error_.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(240, 120, 120, 255));
            ImGui::TextWrapped("%s", error_.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::Separator();

        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputText("##mm_gltf", gltf_path_, sizeof(gltf_path_));
        if (ImGui::Button("Load demo")) {
            run([&]() {
                if (!session.load_demo(gltf_path_, &error_)) {
                    return false;
                }
                return session.bake({}, &error_);
            });
            status_ = "Loaded demo library";
        }
        ImGui::SameLine();
        if (ImGui::Button("Load glTF")) {
            run([&]() { return session.load_gltf(gltf_path_, &error_); });
        }
        ImGui::SameLine();
        if (ImGui::Button("Rebake")) {
            run([&]() { return session.bake({}, &error_); });
            status_ = "Rebaked";
        }
        ImGui::SameLine();
        if (ImGui::Button("Save bake")) {
            run([&]() { return session.save_bake(bake_directory_, "motion", &error_); });
            status_ = "Saved .kmm + manifest";
        }
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputText("##mm_bake_dir", bake_directory_, sizeof(bake_directory_));

        const anim::MotionBuildManifest& manifest = session.manifest();
        ImGui::TextDisabled("%u poses, %u unique, %u assets (%u mirrored), %u dims",
                            manifest.pose_count, manifest.unique_value_count, manifest.asset_count,
                            manifest.mirrored_asset_count, manifest.dimension_count);
        ImGui::TextDisabled("bake %.2f ms   search %.3f ms   top-N %u", session.last_bake_ms(),
                            session.debug().search_ms, session.top_candidates());
        if (session.database().valid()) {
            ImGui::SameLine();
            ImGui::TextColored(session.dirty() ? ImVec4(0.9f, 0.75f, 0.3f, 1.0f)
                                               : ImVec4(0.4f, 0.85f, 0.45f, 1.0f),
                               session.dirty() ? "dirty" : "baked");
        } else {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.9f, 0.65f, 0.3f, 1.0f), "unbaked");
        }

        if (ImGui::CollapsingHeader("Clips", ImGuiTreeNodeFlags_DefaultOpen)) {
            const std::vector<MotionClipRow>& rows = session.rows();
            if (ImGui::BeginTable("##mm_clips", 4,
                                  ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                      ImGuiTableFlags_ScrollY,
                                  ImVec2(0.0f, 132.0f))) {
                ImGui::TableSetupColumn("clip", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("tags", ImGuiTableColumnFlags_WidthFixed, 54.0f);
                ImGui::TableSetupColumn("mirror", ImGuiTableColumnFlags_WidthFixed, 44.0f);
                ImGui::TableSetupColumn("sec", ImGuiTableColumnFlags_WidthFixed, 42.0f);
                ImGui::TableHeadersRow();
                for (usize index = 0; index < rows.size(); ++index) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    const ImVec4 color = ImGui::ColorConvertU32ToFloat4(tag_color(rows[index].tag_mask));
                    ImGui::TextColored(color, "%s", rows[index].name.c_str());
                    ImGui::TableNextColumn();
                    const std::string tags = anim::motion_tag_list(rows[index].tag_mask);
                    ImGui::TextDisabled("%s", tags.c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled("%s", rows[index].mirror_variant ? "yes" : "-");
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled("%.2f", static_cast<f64>(rows[index].duration));
                }
                ImGui::EndTable();
            }
        }

        if (ImGui::CollapsingHeader("Cost weights and features", ImGuiTreeNodeFlags_DefaultOpen)) {
            MotionCostPreset preset = session.preset();
            bool changed = false;
            changed |= ImGui::SliderFloat("Trajectory", &preset.trajectory_weight, 0.0f, 4.0f, "%.2f");
            changed |= ImGui::SliderFloat("Pose", &preset.pose_weight, 0.0f, 4.0f, "%.2f");
            changed |= ImGui::SliderFloat("Foot", &preset.foot_weight, 0.0f, 4.0f, "%.2f");
            changed |= ImGui::SliderFloat("Velocity", &preset.velocity_weight, 0.0f, 4.0f, "%.2f");
            changed |= ImGui::Checkbox("Trajectory on", &preset.trajectory_enabled);
            ImGui::SameLine();
            changed |= ImGui::Checkbox("Pose on", &preset.pose_enabled);
            ImGui::SameLine();
            changed |= ImGui::Checkbox("Foot on", &preset.foot_enabled);
            ImGui::SameLine();
            changed |= ImGui::Checkbox("Velocity on", &preset.velocity_enabled);
            if (changed) {
                session.set_preset(preset);
            }
        }

        if (ImGui::CollapsingHeader("Search and tuning")) {
            MotionCostPreset preset = session.preset();
            bool changed = false;
            int backend = preset.backend == anim::MotionSearchBackend::KdTree ? 1 : 0;
            const char* backends[] = {"Brute force", "KD-tree"};
            if (ImGui::Combo("Backend", &backend, backends, 2)) {
                preset.backend = backend == 1 ? anim::MotionSearchBackend::KdTree
                                              : anim::MotionSearchBackend::BruteForce;
                changed = true;
            }
            u32 top = session.top_candidates();
            if (ImGui::SliderScalar("Top N", ImGuiDataType_U32, &top, &kTopMin, &kTopMax)) {
                session.set_top_candidates(top);
            }
            int interval = static_cast<int>(preset.search_interval);
            if (ImGui::SliderInt("Search interval", &interval, 0, 8)) {
                preset.search_interval = static_cast<u32>(std::max(interval, 0));
                changed = true;
            }
            changed |= ImGui::SliderFloat("Continuing bias", &preset.continuing_bias, 0.0f, 3.0f, "%.3f");
            changed |= ImGui::SliderFloat("Jump threshold", &preset.jump_threshold, 0.0f, 1.0f, "%.3f");
            changed |= ImGui::SliderFloat("Reselect history", &preset.reselect_history, 0.0f, 1.0f, "%.3f");
            changed |= ImGui::SliderFloat("Max speed error", &preset.max_speed_error, 0.0f, 6.0f, "%.2f");
            if (changed) {
                session.set_preset(preset);
            }
            ImGui::TextDisabled("clip tags: required 0x%x, excluded 0x%x", preset.required_tags,
                                preset.excluded_tags);
        }

        if (ImGui::CollapsingHeader("Preview and playback", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (session.paused()) {
                if (ImGui::Button("Play")) {
                    session.set_paused(false);
                }
            } else if (ImGui::Button("Pause")) {
                session.set_paused(true);
            }
            ImGui::SameLine();
            if (ImGui::Button("Step")) {
                session.step();
            }
            ImGui::SameLine();
            if (ImGui::Button("Reset")) {
                session.reset_preview();
            }
            ImGui::SameLine();
            if (ImGui::Button("Reset camera")) {
                session.reset_preview_camera();
            }

            anim::MotionIntent intent = session.intent();
            bool intent_changed = false;
            intent_changed |= ImGui::SliderFloat("Speed m/s", &intent.desired_velocity.z, -6.0f, 6.0f, "%.2f");
            intent_changed |= ImGui::SliderFloat("Strafe", &intent.desired_velocity.x, -6.0f, 6.0f, "%.2f");
            intent_changed |= ImGui::SliderFloat("Yaw rate", &intent.desired_yaw_rate, -3.14f, 3.14f, "%.2f");
            f32 scale = session.trajectory_scale();
            if (ImGui::SliderFloat("Trajectory scale", &scale, 0.2f, 2.5f, "%.2f")) {
                session.set_trajectory_scale(scale);
            }
            if (intent_changed) {
                session.set_intent(intent);
            }
            ImGui::TextDisabled("WASD steer, Q/E turn, drag to orbit, wheel to zoom, MMB pan");

            const std::vector<anim::Clip>& clips = session.playback_clips();
            if (!clips.empty()) {
                if (scrub_clip_ >= clips.size()) {
                    scrub_clip_ = 0;
                }
                const char* current = clips[scrub_clip_].name.c_str();
                if (ImGui::BeginCombo("Scrub clip", current)) {
                    for (usize index = 0; index < clips.size(); ++index) {
                        const bool selected = index == scrub_clip_;
                        if (ImGui::Selectable(clips[index].name.c_str(), selected)) {
                            scrub_clip_ = static_cast<u16>(index);
                            scrub_time_ = std::min(scrub_time_, clips[index].duration);
                        }
                        if (selected) {
                            ImGui::SetItemDefaultFocus();
                        }
                    }
                    ImGui::EndCombo();
                }
                const f32 length = std::max(clips[scrub_clip_].duration, 0.001f);
                scrub_time_ = std::clamp(scrub_time_, 0.0f, length);
                if (ImGui::SliderFloat("Scrub", &scrub_time_, 0.0f, length, "%.3f s")) {
                    static_cast<void>(session.scrub(scrub_clip_, scrub_time_));
                }
            }
        }

        if (ImGui::CollapsingHeader("Presets")) {
            const std::vector<MotionCostPreset> presets = default_motion_presets();
            if (ImGui::BeginCombo("Preset", presets[static_cast<usize>(preset_index_)].name.c_str())) {
                for (usize index = 0; index < presets.size(); ++index) {
                    if (ImGui::Selectable(presets[index].name.c_str(),
                                          index == static_cast<usize>(preset_index_))) {
                        preset_index_ = static_cast<int>(index);
                        session.set_preset(presets[index]);
                        status_ = "Applied preset";
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputText("##mm_preset_path", preset_path_, sizeof(preset_path_));
            if (ImGui::Button("Save preset")) {
                run([&]() { return session.save_preset(preset_path_, &error_); });
                status_ = "Preset saved";
            }
            ImGui::SameLine();
            if (ImGui::Button("Load preset")) {
                run([&]() { return session.load_preset(preset_path_, &error_); });
                status_ = "Preset loaded";
            }
        }

        if (ImGui::CollapsingHeader("Database and live reload")) {
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputText("##mm_db_path", database_path_, sizeof(database_path_));
            if (ImGui::Button("Load .kmm")) {
                const bool loaded =
                    run([&]() { return session.load_database(database_path_, &error_); });
                status_ = "Database loaded";
                // Gated classification reports its reason in the panel; the
                // gate-off inspection path keeps the legacy status text.
                if (!loaded && motion_reload_guard_enabled()) {
                    status_ = motion_reload_failure_name(motion_reload_last_failure_reason());
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Reload now")) {
                run([&]() { return session.reload_database(&error_); });
            }
            ImGui::SameLine();
            bool live = session.live_reload_enabled();
            if (ImGui::Checkbox("Live", &live)) {
                session.set_live_reload(live);
            }
            ImGui::TextDisabled("path: %s", session.database_path().string().c_str());
        }
    }

    void draw_preview(MotionEditorSession& session) {
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 canvas = ImGui::GetContentRegionAvail();
        const f32 width = std::max(canvas.x, 64.0f);
        const f32 height = std::max(canvas.y, 64.0f);
        ImGui::InvisibleButton("##mm_canvas", ImVec2(width, height),
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
        const bool hovered = ImGui::IsItemHovered();
        ImGuiIO& io = ImGui::GetIO();
        if (hovered) {
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                session.orbit_preview(io.MouseDelta.x * 0.01f, -io.MouseDelta.y * 0.01f);
            }
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
                session.pan_preview(-io.MouseDelta.x * 0.01f, io.MouseDelta.y * 0.01f);
            }
            if (io.MouseWheel != 0.0f) {
                session.zoom_preview(-io.MouseWheel * 0.3f);
            }
            drive_intent(session);
        }

        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 maximum{origin.x + width, origin.y + height};
        draw->AddRectFilled(origin, maximum, IM_COL32(22, 26, 32, 255), 4.0f);
        draw->PushClipRect(origin, maximum, true);

        const f32 aspect = width / height;
        const auto project = [&](const Vec3& world, ImVec2& out) {
            Vec2 point;
            if (!session.project_preview(world, aspect, point)) {
                return false;
            }
            out = {origin.x + point.x * width, origin.y + point.y * height};
            return true;
        };

        // Ground grid around the character. Every metre, two metres emphasised.
        const Vec3 root = session.debug().root_position;
        const f32 yaw = session.debug().root_yaw;
        for (int line = -6; line <= 6; ++line) {
            const f32 offset = static_cast<f32>(line);
            const ImU32 color = line == 0 ? IM_COL32(82, 96, 110, 255) : IM_COL32(46, 54, 64, 255);
            ImVec2 a;
            ImVec2 b;
            if (project(root + yaw_rotate({offset, 0.0f, -6.0f}, yaw), a) &&
                project(root + yaw_rotate({offset, 0.0f, 6.0f}, yaw), b)) {
                draw->AddLine(a, b, color);
            }
            if (project(root + yaw_rotate({-6.0f, 0.0f, offset}, yaw), a) &&
                project(root + yaw_rotate({6.0f, 0.0f, offset}, yaw), b)) {
                draw->AddLine(a, b, color);
            }
        }

        // Character skeleton from the pre-IK player pose, translated by the
        // controller's preview root and yaw.
        draw_character(session, draw, project);

        // Predicted trajectory and the baked horizon marker.
        const MotionDebugView& debug = session.debug();
        ImVec2 previous{};
        bool have_previous = false;
        for (usize index = 0; index < debug.predicted.size(); ++index) {
            ImVec2 point;
            if (!project(debug.predicted[index].position, point)) {
                have_previous = false;
                continue;
            }
            if (have_previous) {
                draw->AddLine(previous, point, IM_COL32(255, 198, 70, 255), 2.0f);
            }
            draw->AddCircleFilled(point, 3.5f, IM_COL32(255, 214, 110, 255));
            previous = point;
            have_previous = true;
        }

        // Chosen frame marker and clip/name cost plate.
        draw_overlay(session, draw, origin, maximum);

        draw->PopClipRect();
        ImGui::SetCursorScreenPos({origin.x, origin.y});
        ImGui::Dummy(ImVec2(width, height));
    }

    void drive_intent(MotionEditorSession& session) {
        ImGuiIO& io = ImGui::GetIO();
        if (io.WantTextInput) {
            return;
        }
        const MotionEditorSession::MotionPreviewCamera& camera = session.preview_camera();
        const Vec3 forward{-std::sin(camera.yaw), 0.0f, -std::cos(camera.yaw)};
        const Vec3 right{forward.z, 0.0f, -forward.x};
        Vec3 velocity{};
        if (ImGui::IsKeyDown(ImGuiKey_W)) {
            velocity = velocity + forward;
        }
        if (ImGui::IsKeyDown(ImGuiKey_S)) {
            velocity = velocity - forward;
        }
        if (ImGui::IsKeyDown(ImGuiKey_D)) {
            velocity = velocity + right;
        }
        if (ImGui::IsKeyDown(ImGuiKey_A)) {
            velocity = velocity - right;
        }
        const f32 speed = std::sqrt(velocity.x * velocity.x + velocity.z * velocity.z);
        if (speed > 0.0f) {
            velocity = velocity * (2.0f / speed);
            session.set_intent_velocity(velocity);
            driving_ = true;
        } else if (driving_) {
            session.set_intent_velocity(Vec3{});
            driving_ = false;
        }
        f32 yaw_rate = 0.0f;
        if (ImGui::IsKeyDown(ImGuiKey_Q)) {
            yaw_rate -= 1.5f;
        }
        if (ImGui::IsKeyDown(ImGuiKey_E)) {
            yaw_rate += 1.5f;
        }
        session.set_intent_yaw_rate(yaw_rate);
    }

    void draw_character(MotionEditorSession& session, ImDrawList* draw,
                        const std::function<bool(const Vec3&, ImVec2&)>& project) {
        const anim::Skeleton& skeleton = session.skeleton();
        if (skeleton.empty()) {
            return;
        }
        const anim::Pose& pose = session.player().pose();
        if (pose.local.size() < skeleton.bone_count()) {
            return;
        }
        Mat4 globals[anim::kMaxBones];
        anim::compose_global(pose, skeleton, std::span<Mat4>(globals, anim::kMaxBones));
        const Vec3 root = session.debug().root_position;
        const f32 yaw = session.debug().root_yaw;
        const anim::BoneIndex root_bone = skeleton.root();
        const Vec3 root_local{globals[root_bone].m[12], globals[root_bone].m[13],
                                    globals[root_bone].m[14]};

        std::vector<ImVec2> points(skeleton.bone_count());
        std::vector<bool> visible(skeleton.bone_count(), false);
        for (anim::BoneIndex bone = 0; bone < skeleton.bone_count(); ++bone) {
            const Vec3 global{globals[bone].m[12], globals[bone].m[13], globals[bone].m[14]};
            const Vec3 local = global - root_local;
            visible[bone] = project(root + yaw_rotate(local, yaw), points[bone]);
        }
        for (anim::BoneIndex bone = 0; bone < skeleton.bone_count(); ++bone) {
            const anim::BoneIndex parent = skeleton.bone(bone).parent;
            if (parent == anim::kInvalidBone || parent >= skeleton.bone_count()) {
                continue;
            }
            if (!visible[bone] || !visible[parent]) {
                continue;
            }
            const f32 thickness = bone == root_bone || parent == root_bone ? 3.0f : 2.0f;
            draw->AddLine(points[parent], points[bone], IM_COL32(126, 204, 255, 255), thickness);
        }
        for (anim::BoneIndex bone = 0; bone < skeleton.bone_count(); ++bone) {
            if (visible[bone]) {
                const bool is_root = bone == root_bone;
                draw->AddCircleFilled(points[bone], is_root ? 5.0f : 3.0f,
                                      is_root ? IM_COL32(255, 232, 150, 255)
                                              : IM_COL32(200, 232, 255, 255));
            }
        }
    }

    void draw_overlay(MotionEditorSession& session, ImDrawList* draw, const ImVec2& origin,
                      const ImVec2& maximum) {
        const MotionDebugView& debug = session.debug();
        const ImU32 text = IM_COL32(225, 235, 245, 255);
        const ImU32 dim = IM_COL32(140, 155, 170, 255);
        const ImU32 good = IM_COL32(255, 205, 90, 255);
        f32 y = origin.y + 10.0f;
        const auto line = [&](const char* format, auto... args) {
            char buffer[256];
            std::snprintf(buffer, sizeof(buffer), format, args...);
            draw->AddText({origin.x + 12.0f, y}, text, buffer);
            y += ImGui::GetTextLineHeight();
        };
        line("cost %.4f   search %.3f ms", static_cast<f64>(debug.pose_cost),
             static_cast<f64>(debug.search_ms));
        line("candidates %u / considered %u / filtered %u", debug.candidate_count, debug.considered,
             debug.filtered);
        line("chosen %s  frame %u  rate %.2f", debug.chosen_clip_name.empty()
                                                   ? "<none>"
                                                   : debug.chosen_clip_name.c_str(),
             static_cast<unsigned>(debug.chosen_sample), static_cast<f64>(debug.play_rate));
        draw->AddText({origin.x + 12.0f, y}, dim, "top candidates");
        y += ImGui::GetTextLineHeight();
        for (usize index = 0; index < debug.top.size() && y < maximum.y - 14.0f; ++index) {
            const MotionCandidateView& candidate = debug.top[index];
            char buffer[256];
            std::snprintf(buffer, sizeof(buffer), "%u  %-18s f%-3u  %.4f  x%.2f",
                          static_cast<unsigned>(index + 1), candidate.clip_name.c_str(),
                          static_cast<unsigned>(candidate.sample),
                          static_cast<f64>(candidate.cost), static_cast<f64>(candidate.play_rate));
            draw->AddText({origin.x + 18.0f, y}, index == 0 ? good : dim, buffer);
            y += ImGui::GetTextLineHeight();
        }
        char camera[128];
        const MotionEditorSession::MotionPreviewCamera& state = session.preview_camera();
        std::snprintf(camera, sizeof(camera), "orbit yaw %.2f pitch %.2f dist %.2f", state.yaw,
                      state.pitch, state.distance);
        draw->AddText({origin.x + 12.0f, maximum.y - ImGui::GetTextLineHeight() - 8.0f}, dim,
                      camera);
    }

    bool run(const std::function<bool()>& operation) {
        error_.clear();
        const bool ok = operation();
        if (!ok && error_.empty()) {
            error_ = "operation failed";
        }
        return ok;
    }

    static constexpr u32 kTopMin = 1;
    static constexpr u32 kTopMax = 64;

    bool initialized_ = false;
    bool focus_once_ = true;
    bool driving_ = false;
    char gltf_path_[512] = "assets/character.gltf";
    char bake_directory_[256] = ".whale/mm";
    char preset_path_[256] = ".whale/mm/preset.mm";
    char database_path_[256] = ".whale/mm/motion.kmm";
    std::string status_;
    std::string error_;
    u16 scrub_clip_ = 0;
    f32 scrub_time_ = 0.0f;
    int preset_index_ = 0;
};

} // namespace

const char* motion_panel_name() {
    return "Motion Matching";
}

std::unique_ptr<Panel> make_motion_panel() {
    return std::make_unique<MotionPanel>();
}

} // namespace whale::editor
