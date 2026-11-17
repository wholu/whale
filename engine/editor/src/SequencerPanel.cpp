#include "whale/editor/EditorContext.h"

#include "whale/editor/Sequencer.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace whale::editor {
namespace {

constexpr f32 kLabelWidth = 168.0f;
constexpr f32 kRulerHeight = 22.0f;
constexpr f32 kRowHeight = 20.0f;

const char* track_kind_label(SequenceTrackKind kind) {
    switch (kind) {
    case SequenceTrackKind::Transform:
        return "Transform";
    case SequenceTrackKind::CameraCut:
        return "Camera Cuts";
    case SequenceTrackKind::Event:
        return "Events";
    case SequenceTrackKind::Audio:
        return "Audio";
    }
    return "Track";
}

ImU32 track_kind_color(SequenceTrackKind kind) {
    switch (kind) {
    case SequenceTrackKind::Transform:
        return IM_COL32(90, 150, 230, 255);
    case SequenceTrackKind::CameraCut:
        return IM_COL32(235, 160, 70, 255);
    case SequenceTrackKind::Event:
        return IM_COL32(230, 105, 105, 255);
    case SequenceTrackKind::Audio:
        return IM_COL32(80, 190, 175, 255);
    }
    return IM_COL32(160, 160, 160, 255);
}

std::string binding_label(const Sequence& sequence, u64 id) {
    if (id == 0) {
        return "Sequence";
    }
    const SequenceBinding* binding = sequence_find_binding(sequence, id);
    if (binding == nullptr) {
        return "Missing binding";
    }
    return binding->name.empty() ? "Binding " + std::to_string(binding->id) : binding->name;
}

std::string track_label(const Sequence& sequence, const SequenceTrack& track) {
    return std::string(track_kind_label(track.kind)) + " / " + binding_label(sequence,
                                                                              track.binding_id);
}

int interpolation_index(SequenceInterpolation interpolation) {
    switch (interpolation) {
    case SequenceInterpolation::Step:
        return 0;
    case SequenceInterpolation::Linear:
        return 1;
    case SequenceInterpolation::Cubic:
        return 2;
    }
    return 1;
}

SequenceInterpolation interpolation_from_index(int index) {
    if (index == 0) {
        return SequenceInterpolation::Step;
    }
    if (index == 2) {
        return SequenceInterpolation::Cubic;
    }
    return SequenceInterpolation::Linear;
}

std::vector<i64> transform_key_ticks(const SequenceTrack& track) {
    std::vector<i64> ticks;
    for (const SequenceChannel& channel : track.channels) {
        for (const SequenceScalarKey& key : channel.keys) {
            ticks.push_back(key.tick);
        }
    }
    std::sort(ticks.begin(), ticks.end());
    ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());
    return ticks;
}

void draw_diamond(ImDrawList* draw, float x, float y, ImU32 color) {
    const ImVec2 points[4] = {
        ImVec2(x, y - 4.0f),
        ImVec2(x + 4.0f, y),
        ImVec2(x, y + 4.0f),
        ImVec2(x - 4.0f, y),
    };
    draw->AddConvexPolyFilled(points, 4, color);
    draw->AddPolyline(points, 4, IM_COL32(25, 25, 25, 220), ImDrawFlags_Closed, 1.0f);
}

} // namespace

class SequencerPanel final : public Panel {
public:
    const char* name() const override { return sequencer_panel_name(); }

    void draw(EditorContext& context) override {
        if (!context.panels.sequencer) {
            return;
        }
        if (!ImGui::Begin(name(), &context.panels.sequencer)) {
            ImGui::End();
            return;
        }
        Sequencer* sequencer = context.sequencer;
        if (sequencer == nullptr) {
            ImGui::TextDisabled("Sequencer is not bound to this host.");
            ImGui::End();
            return;
        }

        if (!path_initialized_) {
            const std::string initial = sequencer->path().empty()
                                            ? std::string(".whale/sequence.seq")
                                            : sequencer->path().string();
            std::snprintf(path_.data(), path_.size(), "%s", initial.c_str());
            path_initialized_ = true;
        }

        Sequence& sequence = sequencer->sequence();
        draw_transport(sequencer, sequence);
        draw_file_row(sequencer);
        draw_binding_row(context, sequencer, sequence);
        draw_track_controls(sequencer, sequence);
        draw_timeline(sequencer, sequence);
        ImGui::End();
    }

private:
    void draw_transport(Sequencer* sequencer, const Sequence& sequence) {
        const bool active = sequencer->active();
        const bool paused = sequencer->paused();
        if (ImGui::Button(active && !paused ? "Pause" : "Play", ImVec2(64.0f, 0.0f))) {
            if (active && !paused) {
                sequencer->pause();
            } else if (active) {
                sequencer->resume();
            } else {
                sequencer->play();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Stop", ImVec2(64.0f, 0.0f))) {
            sequencer->stop();
        }
        ImGui::SameLine();
        bool loop = sequencer->player().looping();
        if (ImGui::Checkbox("Loop", &loop)) {
            sequencer->player().set_looping(loop);
        }
        ImGui::SameLine();
        ImGui::Text("%.2f / %.2f s  (%.0f fps)", static_cast<f64>(sequence_ticks_to_seconds(
                                                     sequencer->tick())),
                    static_cast<f64>(sequence_ticks_to_seconds(sequence.duration_ticks)),
                    static_cast<f64>(sequence.display_rate));
        if (sequencer->dirty()) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.35f, 1.0f), "unsaved");
        }
    }

    void draw_file_row(Sequencer* sequencer) {
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 150.0f);
        ImGui::InputText("##sequence_path", path_.data(), path_.size());
        ImGui::SameLine();
        if (ImGui::Button("Save")) {
            const std::filesystem::path path(path_.data());
            if (!path.parent_path().empty()) {
                std::error_code code;
                std::filesystem::create_directories(path.parent_path(), code);
            }
            std::string error;
            if (sequencer->save(path, &error)) {
                status_ = "Saved " + path.string();
            } else {
                status_ = "Save failed: " + error;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Load")) {
            std::string error;
            if (sequencer->load(path_.data(), &error)) {
                status_ = "Loaded " + std::string(path_.data());
                selected_binding_ = sequencer->sequence().bindings.empty()
                                        ? 0
                                        : sequencer->sequence().bindings.front().id;
                selected_track_ = 0;
                selected_key_ = -1;
            } else {
                status_ = "Load failed: " + error;
            }
        }
        if (!status_.empty()) {
            ImGui::TextDisabled("%s", status_.c_str());
        }
    }

    void draw_binding_row(EditorContext& context, Sequencer* sequencer, Sequence& sequence) {
        const Entity selected_entity = context.selection.active();
        ImGui::BeginDisabled(selected_entity == kInvalidEntity);
        if (ImGui::Button("Bind Selected")) {
            std::string name;
            if (const NameComponent* component =
                    context.scene.registry().try_get<NameComponent>(selected_entity)) {
                name = component->name;
            }
            const u64 binding = sequencer->add_binding(selected_entity, std::move(name));
            if (binding != 0) {
                selected_binding_ = binding;
                context.status = "Added sequence binding";
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();

        const SequenceBinding* selected = sequence_find_binding(sequence, selected_binding_);
        ImGui::SetNextItemWidth(190.0f);
        if (ImGui::BeginCombo("##binding", selected != nullptr ? selected->name.c_str() : "Binding")) {
            for (const SequenceBinding& binding : sequence.bindings) {
                const bool is_selected = binding.id == selected_binding_;
                std::string label = binding.name + "  (" + std::to_string(binding.id) + ")";
                if (ImGui::Selectable(label.c_str(), is_selected)) {
                    selected_binding_ = binding.id;
                }
                if (is_selected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }

        ImGui::SameLine();
        // Member, not a function-local static: the choice belongs to this panel instance.
        ImGui::SetNextItemWidth(90.0f);
        ImGui::Combo("##interp", &interpolation_choice_, "Step\0Linear\0Cubic\0");

        ImGui::SameLine();
        ImGui::BeginDisabled(selected == nullptr);
        if (ImGui::Button("Key Transform")) {
            if (sequencer->key_transform(selected_binding_, sequencer->tick(),
                                         interpolation_from_index(interpolation_choice_))) {
                if (selected_track_ == 0) {
                    for (const SequenceTrack& track : sequence.tracks) {
                        if (track.kind == SequenceTrackKind::Transform &&
                            track.binding_id == selected_binding_) {
                            selected_track_ = track.id;
                            break;
                        }
                    }
                }
                context.status = "Keyed transform";
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("+ Track")) {
            ImGui::OpenPopup("track_kind");
        }
        ImGui::SameLine();
        if (ImGui::Button("Event")) {
            if (sequencer->key_event(selected_binding_, sequencer->tick(), "Event")) {
                context.status = "Keyed event";
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cut 1s")) {
            const i64 start = sequencer->tick();
            if (sequencer->key_camera_cut(selected_binding_, start,
                                          start + static_cast<i64>(kSequenceTickResolution))) {
                context.status = "Added camera cut";
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Clip 1s")) {
            if (sequencer->key_audio(selected_binding_, sequencer->tick(),
                                     static_cast<i64>(kSequenceTickResolution), "audio/cue.wav")) {
                context.status = "Added audio clip";
            }
        }
        ImGui::EndDisabled();

        if (ImGui::BeginPopup("track_kind")) {
            const SequenceTrackKind kinds[3] = {SequenceTrackKind::Transform,
                                                SequenceTrackKind::CameraCut,
                                                SequenceTrackKind::Event};
            for (SequenceTrackKind kind : kinds) {
                if (ImGui::MenuItem(track_kind_label(kind))) {
                    const u64 track_id = sequencer->add_track(
                        kind == SequenceTrackKind::CameraCut ? 0 : selected_binding_, kind);
                    if (track_id != 0) {
                        selected_track_ = track_id;
                        context.status = "Added sequence track";
                    }
                }
            }
            if (ImGui::MenuItem("Audio")) {
                const u64 track_id = sequencer->add_track(selected_binding_,
                                                          SequenceTrackKind::Audio);
                if (track_id != 0) {
                    selected_track_ = track_id;
                    context.status = "Added sequence track";
                }
            }
            ImGui::EndPopup();
        }

        ImGui::SameLine();
        ImGui::BeginDisabled(selected == nullptr);
        if (ImGui::Button("Remove Binding") && selected != nullptr) {
            if (sequencer->remove_binding(selected->id)) {
                selected_binding_ = sequence.bindings.empty() ? 0 : sequence.bindings.front().id;
                selected_track_ = 0;
                context.status = "Removed sequence binding";
            }
        }
        ImGui::EndDisabled();
    }

    void draw_track_controls(Sequencer* sequencer, Sequence& sequence) {
        if (!ImGui::BeginChild("##sequence_tracks", ImVec2(0.0f, 92.0f),
                               ImGuiChildFlags_Borders)) {
            ImGui::EndChild();
            return;
        }
        u64 pending_remove = 0;
        for (const SequenceTrack& track : sequence.tracks) {
            ImGui::PushID(static_cast<int>(track.id));
            const bool selected = track.id == selected_track_;
            if (ImGui::Selectable(track_label(sequence, track).c_str(), selected)) {
                selected_track_ = track.id;
                selected_binding_ = track.binding_id == 0 ? selected_binding_ : track.binding_id;
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%zu keys", track.kind == SequenceTrackKind::Transform
                                                ? transform_key_ticks(track).size()
                                                : (track.kind == SequenceTrackKind::CameraCut
                                                       ? track.cuts.size()
                                                       : (track.kind == SequenceTrackKind::Event
                                                              ? track.events.size()
                                                              : track.clips.size())));
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - 20.0f);
            if (ImGui::SmallButton("x")) {
                pending_remove = track.id;
            }
            ImGui::PopID();
        }
        if (pending_remove != 0) {
            (void)sequencer->remove_track(pending_remove);
            if (selected_track_ == pending_remove) {
                selected_track_ = 0;
                selected_key_ = -1;
            }
        }
        ImGui::EndChild();

        if (selected_track_ != 0) {
            const SequenceTrack* track = sequence_find_track(sequence, selected_track_);
            if (track != nullptr && track->kind == SequenceTrackKind::Transform) {
                ImGui::SameLine();
                const bool has_key = sequence_has_transform_key(*track, sequencer->tick());
                if (ImGui::Button("Delete key") && has_key) {
                    if (sequencer->delete_transform_key(track->id, sequencer->tick())) {
                        selected_key_ = -1;
                    }
                }
                if (has_key) {
                    SequenceInterpolation interpolation =
                        sequence_transform_interpolation(*track, sequencer->tick());
                    int index = interpolation_index(interpolation);
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(90.0f);
                    if (ImGui::Combo("##key_interp", &index, "Step\0Linear\0Cubic\0")) {
                        (void)sequencer->set_transform_interpolation(
                            track->id, sequencer->tick(), interpolation_from_index(index));
                    }
                }
            }
        }
    }

    void draw_timeline(Sequencer* sequencer, const Sequence& sequence) {
        if (!ImGui::BeginChild("##sequence_timeline", ImVec2(0.0f, 230.0f),
                               ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar)) {
            ImGui::EndChild();
            return;
        }
        const f32 duration_seconds =
            static_cast<f32>(sequence_ticks_to_seconds(sequence.duration_ticks));
        const f32 width = std::max(ImGui::GetContentRegionAvail().x, 480.0f);
        const f32 rows_height =
            kRulerHeight + static_cast<f32>(sequence.tracks.size() + 1) * kRowHeight;
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##sequence_canvas", ImVec2(width, rows_height));

        ImDrawList* draw = ImGui::GetWindowDrawList();
        const f32 track_width = std::max(width - kLabelWidth, 40.0f);
        const f32 seconds = std::max(duration_seconds, 0.001f);
        auto tick_to_x = [&](i64 tick) {
            const f32 normalized = clamp(static_cast<f32>(tick) /
                                             static_cast<f32>(std::max<i64>(
                                                 sequence.duration_ticks, 1)),
                                         0.0f, 1.0f);
            return origin.x + kLabelWidth + normalized * track_width;
        };
        auto x_to_tick = [&](f32 x) {
            const f32 normalized = clamp((x - origin.x - kLabelWidth) / track_width, 0.0f, 1.0f);
            return static_cast<i64>(normalized * static_cast<f32>(sequence.duration_ticks) + 0.5f);
        };

        draw->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + rows_height),
                            IM_COL32(25, 27, 32, 255));
        draw->AddRectFilled(origin, ImVec2(origin.x + kLabelWidth, origin.y + rows_height),
                            IM_COL32(32, 35, 42, 255));
        draw->AddLine(ImVec2(origin.x + kLabelWidth, origin.y),
                      ImVec2(origin.x + kLabelWidth, origin.y + rows_height),
                      IM_COL32(80, 84, 94, 255));

        // Ruler: one tick per second, with a label when there is room.
        const int second_count = static_cast<int>(std::ceil(seconds));
        const f32 label_stride = std::max(1.0f, std::ceil(50.0f / (track_width / seconds)));
        for (int second = 0; second <= second_count; ++second) {
            const f32 x = origin.x + kLabelWidth +
                          (static_cast<f32>(second) / seconds) * track_width;
            if (x > origin.x + width) {
                break;
            }
            draw->AddLine(ImVec2(x, origin.y), ImVec2(x, origin.y + rows_height),
                          IM_COL32(255, 255, 255, 18));
            if (std::fmod(static_cast<f32>(second), label_stride) < 0.5f) {
                char text[32];
                std::snprintf(text, sizeof(text), "%ds", second);
                draw->AddText(ImVec2(x + 3.0f, origin.y + 3.0f), IM_COL32(150, 156, 168, 255),
                              text);
            }
        }
        draw->AddLine(ImVec2(origin.x + kLabelWidth, origin.y + kRulerHeight),
                      ImVec2(origin.x + width, origin.y + kRulerHeight),
                      IM_COL32(255, 255, 255, 30));

        f32 row_y = origin.y + kRulerHeight;
        for (const SequenceTrack& track : sequence.tracks) {
            const f32 mid = row_y + kRowHeight * 0.5f;
            draw->AddRectFilled(ImVec2(origin.x, row_y), ImVec2(origin.x + width, row_y + kRowHeight),
                                track.id == selected_track_ ? IM_COL32(45, 60, 82, 255)
                                                            : IM_COL32(29, 32, 38, 255));
            draw->AddText(ImVec2(origin.x + 6.0f, row_y + 3.0f), track_kind_color(track.kind),
                          track_label(sequence, track).c_str());
            draw->AddLine(ImVec2(origin.x + kLabelWidth, row_y),
                          ImVec2(origin.x + width, row_y), IM_COL32(255, 255, 255, 12));

            switch (track.kind) {
            case SequenceTrackKind::Transform: {
                const std::vector<i64> ticks = transform_key_ticks(track);
                for (i64 tick : ticks) {
                    const bool key_selected = tick == selected_key_ && track.id == selected_track_;
                    draw_diamond(draw, tick_to_x(tick), mid,
                                 key_selected ? IM_COL32(255, 255, 255, 255)
                                              : IM_COL32(255, 205, 90, 255));
                }
                break;
            }
            case SequenceTrackKind::CameraCut:
                for (const SequenceCameraCut& cut : track.cuts) {
                    const f32 x0 = tick_to_x(cut.start_tick);
                    const f32 x1 = tick_to_x(cut.end_tick);
                    draw->AddRectFilled(ImVec2(x0, row_y + 4.0f), ImVec2(x1, row_y + kRowHeight - 4.0f),
                                        IM_COL32(180, 115, 35, 220), 2.0f);
                    draw->AddText(ImVec2(x0 + 4.0f, row_y + 2.0f), IM_COL32(255, 235, 205, 255),
                                  binding_label(sequence, cut.camera_binding).c_str());
                }
                break;
            case SequenceTrackKind::Event:
                for (const SequenceEventKey& event : track.events) {
                    draw_diamond(draw, tick_to_x(event.tick), mid, IM_COL32(230, 105, 105, 255));
                }
                break;
            case SequenceTrackKind::Audio:
                for (const SequenceAudioClip& clip : track.clips) {
                    const i64 end = clip.duration_ticks > 0
                                        ? clip.start_tick + clip.duration_ticks
                                        : sequence.duration_ticks;
                    draw->AddRectFilled(ImVec2(tick_to_x(clip.start_tick), row_y + 5.0f),
                                        ImVec2(tick_to_x(end), row_y + kRowHeight - 5.0f),
                                        IM_COL32(45, 150, 140, 220), 2.0f);
                }
                break;
            }
            row_y += kRowHeight;
        }
        // Empty-state row keeps the ruler from ending flush with the border.
        draw->AddLine(ImVec2(origin.x + kLabelWidth, row_y), ImVec2(origin.x + width, row_y),
                      IM_COL32(255, 255, 255, 12));

        const f32 playhead_x = tick_to_x(sequencer->tick());
        draw->AddLine(ImVec2(playhead_x, origin.y), ImVec2(playhead_x, row_y),
                      IM_COL32(120, 255, 150, 235), 2.0f);
        draw->AddTriangleFilled(ImVec2(playhead_x - 5.0f, origin.y),
                                ImVec2(playhead_x + 5.0f, origin.y),
                                ImVec2(playhead_x, origin.y + 7.0f),
                                IM_COL32(120, 255, 150, 235));

        if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            const bool in_ruler = mouse.y < origin.y + kRulerHeight;
            if (in_ruler || mouse.x >= origin.x + kLabelWidth) {
                const i64 tick = x_to_tick(mouse.x);
                const int row = static_cast<int>((mouse.y - origin.y - kRulerHeight) / kRowHeight);
                if (row >= 0 && row < static_cast<int>(sequence.tracks.size())) {
                    const SequenceTrack& track = sequence.tracks[static_cast<usize>(row)];
                    selected_track_ = track.id;
                    if (track.kind == SequenceTrackKind::Transform) {
                        const std::vector<i64> ticks = transform_key_ticks(track);
                        i64 nearest = -1;
                        f32 nearest_distance = 6.0f;
                        for (i64 key_tick : ticks) {
                            const f32 distance = std::fabs(tick_to_x(key_tick) - mouse.x);
                            if (distance <= nearest_distance) {
                                nearest = key_tick;
                                nearest_distance = distance;
                            }
                        }
                        selected_key_ = nearest;
                        sequencer->seek(nearest >= 0 ? nearest : tick);
                    } else {
                        selected_key_ = -1;
                        sequencer->seek(tick);
                    }
                } else {
                    sequencer->seek(tick);
                }
            } else {
                const int row = static_cast<int>((mouse.y - origin.y - kRulerHeight) / kRowHeight);
                if (row >= 0 && row < static_cast<int>(sequence.tracks.size())) {
                    selected_track_ = sequence.tracks[static_cast<usize>(row)].id;
                }
            }
        }
        ImGui::EndChild();
    }

    std::array<char, 512> path_{};
    bool path_initialized_ = false;
    u64 selected_binding_ = 0;
    int interpolation_choice_ = 1;
    u64 selected_track_ = 0;
    i64 selected_key_ = -1;
    std::string status_;
};

std::unique_ptr<Panel> make_sequencer_panel() {
    return std::make_unique<SequencerPanel>();
}

} // namespace whale::editor
