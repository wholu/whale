#pragma once

#include "whale/animation/Clip.h"
#include "whale/animation/Pose.h"
#include "whale/math/Transform.h"

namespace whale::anim {

// Wraps a clip clock into [0, duration) when looping; clamps otherwise.
[[nodiscard]] f32 wrap_clip_time(f32 time, f32 duration, bool loop);

// Samples one channel at `time` (already wrapped/clamped). Rotations are
// normalized and use shortest-arc slerp.
[[nodiscard]] Vec4 sample_track(const Track& track, f32 time);

// Samples every track into an existing pose. The caller resets the pose to the
// bind pose first so untouched bones keep their rest transform.
//
// `time` is clamped into [0, duration] here, unconditionally: this entry point
// does not consult Clip::loop, because a graph node's own loop flag can differ
// from the clip's. A looping caller must wrap first
// (wrap_clip_time(time, clip.duration, loop)) or the extra time is clamped to the
// final keyframe instead of wrapping to the start.
void sample_clip(const Clip& clip, f32 time, Pose& pose);

// Samples only the root bone's local transform (bind pose + root tracks). Same
// clamping rule as sample_clip: wrap before calling for a looping clip.
[[nodiscard]] Transform sample_root(const Clip& clip, const Skeleton& skeleton, f32 time);

} // namespace whale::anim
