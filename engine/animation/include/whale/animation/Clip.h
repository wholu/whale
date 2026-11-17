#pragma once

#include "whale/animation/Skeleton.h"
#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <string>
#include <vector>

namespace whale::anim {

inline constexpr u16 kInvalidClip = 0xFFFFu;

enum class TrackPath : u8 {
    Translation,
    Rotation,
    Scale,
};

enum class Interpolation : u8 {
    Step,
    Linear,
    Cubic,
};

// A notify without a duration fires once ("Notify"). A notify with a positive
// `duration` is a notify state: it emits Begin when the window opens, Tick on
// every update that overlaps the open window, and End when the window closes.
// Keep instant notifies first so `{time, name_hash}` aggregate initialization
// stays valid for existing callers.
enum class AnimEventKind : u8 {
    Notify = 0,
    NotifyStateBegin = 1,
    NotifyStateTick = 2,
    NotifyStateEnd = 3,
};

struct AnimEvent {
    f32 time = 0.0f;
    u32 name_hash = 0;
    f32 duration = 0.0f;
    AnimEventKind kind = AnimEventKind::Notify;

    constexpr AnimEvent() = default;
    // Keeps the original `{time, name_hash}` braced initialization valid while
    // making the state fields explicit.
    constexpr AnimEvent(f32 event_time, u32 name, f32 event_duration = 0.0f,
                        AnimEventKind event_kind = AnimEventKind::Notify)
        : time(event_time), name_hash(name), duration(event_duration), kind(event_kind) {}
};

// Named sync marker. `time` is clip-local seconds. Markers are sorted by
// (time, name_hash) when a clip is prepared for sync; equal times keep
// declaration order. Marker names match across clips in a sync group.
struct SyncMarker {
    f32 time = 0.0f;
    u32 name_hash = 0;
};

enum class SyncMethod : u8 {
    Normalized,
    Marker,
};

// One animation channel. Values are vec4 for every path (translation/scale use
// xyz). Cubic keys store the glTF triplets in-place: [in tangent, value, out
// tangent], so values.size() == times.size() * 3 and value index i is 3*i+1.
struct Track {
    BoneIndex bone = kInvalidBone;
    TrackPath path = TrackPath::Translation;
    Interpolation interpolation = Interpolation::Linear;
    std::vector<f32> times;
    std::vector<Vec4> values;
};

struct Clip {
    std::string name;
    f32 duration = 0.0f;
    bool loop = true;
    BoneIndex root_bone = kInvalidBone;
    std::vector<Track> tracks;
    std::vector<AnimEvent> events;
    // Optional named markers for marker-based sync groups. Sorted by the
    // helpers in Sync.h; an empty list falls back to normalized phase.
    std::vector<SyncMarker> sync_markers;
};

} // namespace whale::anim
