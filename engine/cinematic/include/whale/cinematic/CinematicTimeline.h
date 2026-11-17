#pragma once

#include "whale/core/Config.h"
#include "whale/editor/Sequence.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace whale {
class Scene;
namespace editor {
class UndoStack;
}
} // namespace whale

namespace whale::cinematic {

namespace fs = std::filesystem;

using editor::SequenceAudioCommand;
using editor::SequenceCameraPose;
using editor::SequenceFiredEvent;

// One evaluated frame. `index` is relative to the configured start frame:
// absolute exported frame numbers are start_frame() + index. `tick` is the
// absolute sequence tick at which the frame was evaluated.
struct CinematicFrame {
    u32 index = 0;
    i64 tick = 0;
    f64 time_seconds = 0.0;
    std::optional<SequenceCameraPose> camera;
    std::vector<SequenceFiredEvent> events;
    std::vector<SequenceAudioCommand> audio;
};

// Graphics-free, deterministic timeline over a saved `.seq` file. Every
// evaluate() starts from a freshly bound player so scrubbing to the same frame
// twice produces identical events, audio cues, and camera poses.
class CinematicTimeline {
public:
    // The undo stack is accepted for API symmetry with the editor services. This
    // timeline only reads the sequence and scrubs the player; it never records
    // authoring edits, so the reference is intentionally unused.
    CinematicTimeline(Scene& scene, editor::UndoStack& undo);

    // Loads a saved sequence and binds a private player to `scene`.
    bool open(const fs::path& path, std::string* error = nullptr);

    // Validates fps/frame_count and clamps frame_count to the loaded sequence's
    // duration when one is available. When start_frame is beyond the duration,
    // configuration fails with a diagnostic.
    bool configure(u32 fps, u32 start_frame, u32 frame_count, std::string* error = nullptr);

    [[nodiscard]] u32 fps() const noexcept { return fps_; }
    [[nodiscard]] u32 start_frame() const noexcept { return start_frame_; }
    [[nodiscard]] u32 frame_count() const noexcept { return frame_count_; }
    [[nodiscard]] bool loaded() const noexcept { return loaded_; }

    // Relative frame -> absolute sequence tick / clip-relative seconds.
    [[nodiscard]] i64 tick_for_frame(u32 index) const;
    [[nodiscard]] f64 time_for_frame(u32 index) const;

    [[nodiscard]] CinematicFrame evaluate(u32 index);
    [[nodiscard]] std::vector<CinematicFrame> plan();

    // Applies every "set_visibility" event in `frame`. Payloads may be
    // "<entity>:<0|1>" (numeric handle or entity name) or "visible=true/false".
    // A valid decision is counted even when the entity is absent from the scene;
    // Whale's visibility state lives in VisibleTag/HiddenTag, so those tags are
    // toggled when the entity resolves. Malformed payloads are ignored.
    void apply_visibility(const CinematicFrame& frame, u32& enabled_out,
                          u32& disabled_out) const;

private:
    [[nodiscard]] i64 start_tick() const;

    Scene& scene_;
    editor::Sequence sequence_;
    editor::SequencePlayer player_;
    u32 fps_ = 60;
    u32 start_frame_ = 0;
    u32 frame_count_ = 0;
    bool loaded_ = false;
};

} // namespace whale::cinematic
