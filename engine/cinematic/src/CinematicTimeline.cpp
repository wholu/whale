#include "whale/cinematic/CinematicTimeline.h"

#include "whale/editor/SequenceIO.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "whale/scene/Scene.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <string_view>
#include <utility>

namespace whale::cinematic {

namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1u);
}

bool parse_bool_token(std::string_view token, bool& out) {
    token = trim(token);
    if (token == "1" || token == "true" || token == "TRUE" || token == "True" ||
        token == "yes") {
        out = true;
        return true;
    }
    if (token == "0" || token == "false" || token == "FALSE" || token == "False" ||
        token == "no") {
        out = false;
        return true;
    }
    return false;
}

// Splits "<target>:<bool>" or "visible=<bool>". Returns false only for a
// malformed payload; `target` may be empty when the binding id identifies the
// entity instead.
bool parse_visibility_payload(std::string_view payload, std::string& target, bool& visible) {
    const auto colon = payload.find(':');
    if (colon != std::string_view::npos) {
        const std::string_view left = trim(payload.substr(0, colon));
        const std::string_view right = trim(payload.substr(colon + 1u));
        if (left == "visible") {
            // "visible:true" is accepted as a convenience spelling.
            return parse_bool_token(right, visible);
        }
        if (!parse_bool_token(right, visible)) {
            return false;
        }
        target = std::string(left);
        return true;
    }

    const auto equals = payload.find('=');
    if (equals != std::string_view::npos &&
        trim(payload.substr(0, equals)) == "visible") {
        return parse_bool_token(payload.substr(equals + 1u), visible);
    }
    return false;
}

Entity resolve_entity_token(Scene& scene, std::string_view target) {
    if (target.empty()) {
        return kInvalidEntity;
    }

    // Prefer an exact packed handle; fall back to an entity name so payloads
    // survive a round-trip through a freshly built scene.
    const char* begin = target.data();
    const char* end = begin + target.size();
    Entity parsed = kInvalidEntity;
    const auto result = std::from_chars(begin, end, parsed);
    if (result.ec == std::errc{} && result.ptr == end && parsed != kInvalidEntity &&
        scene.registry().valid(parsed)) {
        return parsed;
    }

    for (Entity candidate : scene.registry().entities()) {
        const NameComponent* name = scene.registry().try_get<NameComponent>(candidate);
        if (name != nullptr && name->name == target) {
            return candidate;
        }
    }
    return kInvalidEntity;
}

} // namespace

CinematicTimeline::CinematicTimeline(Scene& scene, editor::UndoStack& undo)
    : scene_(scene) {
    (void)undo;
}

bool CinematicTimeline::open(const fs::path& path, std::string* error) {
    sequence_ = editor::Sequence{};
    loaded_ = editor::load_sequence_file(sequence_, path, error);
    if (!loaded_) {
        return false;
    }
    player_.bind(sequence_, scene_);
    return true;
}

bool CinematicTimeline::configure(u32 fps, u32 start_frame, u32 frame_count,
                                  std::string* error) {
    if (fps == 0) {
        set_error(error, "fps must be greater than zero");
        return false;
    }
    if (frame_count == 0) {
        set_error(error, "frame_count must be greater than zero");
        return false;
    }

    u32 count = frame_count;
    if (loaded_) {
        const i64 duration = std::max<i64>(sequence_.duration_ticks, 0);
        const f64 available_frames = std::ceil(static_cast<f64>(duration) *
                                               static_cast<f64>(fps) /
                                               static_cast<f64>(editor::kSequenceTickResolution));
        const i64 available = available_frames > 0.0
                                  ? static_cast<i64>(available_frames)
                                  : 0;
        if (static_cast<i64>(start_frame) >= available) {
            set_error(error, "start_frame is beyond the sequence duration");
            return false;
        }
        const u64 remaining = static_cast<u64>(available) - start_frame;
        if (static_cast<u64>(count) > remaining) {
            count = static_cast<u32>(remaining);
        }
    }

    fps_ = fps;
    start_frame_ = start_frame;
    frame_count_ = count;
    return true;
}

i64 CinematicTimeline::start_tick() const {
    return std::llround(static_cast<f64>(start_frame_) *
                        static_cast<f64>(editor::kSequenceTickResolution) /
                        static_cast<f64>(fps_));
}

i64 CinematicTimeline::tick_for_frame(u32 index) const {
    return start_tick() +
           std::llround(static_cast<f64>(index) *
                        static_cast<f64>(editor::kSequenceTickResolution) /
                        static_cast<f64>(fps_));
}

f64 CinematicTimeline::time_for_frame(u32 index) const {
    return static_cast<f64>(index) / static_cast<f64>(fps_);
}

CinematicFrame CinematicTimeline::evaluate(u32 index) {
    CinematicFrame frame;
    frame.index = index;
    frame.tick = tick_for_frame(index);
    frame.time_seconds = time_for_frame(index);

    // SequencePlayer::seek is stateful (it consumes events and remembers the
    // previous tick). Re-binding restores the authored transforms and resets
    // that state, so the same index always reports the same events and pose.
    player_.release(true);
    player_.bind(sequence_, scene_);
    player_.seek(frame.tick);

    frame.camera = player_.camera_pose();
    frame.events = player_.consume_events();
    frame.audio = player_.consume_audio_commands();
    return frame;
}

std::vector<CinematicFrame> CinematicTimeline::plan() {
    std::vector<CinematicFrame> frames;
    frames.reserve(frame_count_);
    for (u32 index = 0; index < frame_count_; ++index) {
        frames.push_back(evaluate(index));
    }
    return frames;
}

void CinematicTimeline::apply_visibility(const CinematicFrame& frame, u32& enabled_out,
                                         u32& disabled_out) const {
    for (const SequenceFiredEvent& event : frame.events) {
        if (event.name != "set_visibility") {
            continue;
        }

        std::string target;
        bool visible = false;
        if (!parse_visibility_payload(event.payload, target, visible)) {
            continue;
        }

        // Count the authored decision even when no matching entity exists in
        // this scene; the diagnostic is the caller's responsibility.
        if (visible) {
            ++enabled_out;
        } else {
            ++disabled_out;
        }

        Entity entity = resolve_entity_token(scene_, target);
        if (entity == kInvalidEntity && event.binding_id != 0) {
            entity = player_.entity_for_binding(event.binding_id);
        }
        if (entity == kInvalidEntity || !scene_.registry().valid(entity)) {
            continue;
        }

        // Whale has no bool "Visible" component: visibility is expressed with
        // the empty VisibleTag / HiddenTag components.
        if (visible) {
            scene_.registry().remove<HiddenTag>(entity);
            scene_.registry().emplace_or_replace<VisibleTag>(entity);
        } else {
            scene_.registry().remove<VisibleTag>(entity);
            scene_.registry().emplace_or_replace<HiddenTag>(entity);
        }
    }
}

} // namespace whale::cinematic
