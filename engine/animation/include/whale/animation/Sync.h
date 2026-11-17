#pragma once

#include "whale/animation/Clip.h"

#include <span>
#include <vector>

namespace whale::anim {

// Sorts a clip's sync markers by (time, name_hash). Equal keys keep
// declaration order. Call this after authoring markers; the sync helpers are
// also defensive and sort a local copy when the list is not ordered.
void sort_sync_markers(Clip& clip);

// Normalized [0,1] phase of `time` inside the clip. Looping clips wrap;
// non-looping clips clamp. A zero-duration clip returns 0.
[[nodiscard]] f32 normalized_phase(const Clip& clip, f32 time);

// Maps a leader clip-local time onto a target clip.
//
// Marker mode matches the segment between two adjacent named markers on the
// leader to the segment between the same marker names on the target, so the
// fractional position is preserved even when durations differ. If either clip
// lacks a matching pair the mapping falls back to normalized phase. The
// returned time is wrapped/clamped for the target's own loop flag.
[[nodiscard]] f32 sync_clip_time(const Clip& leader, f32 leader_time, const Clip& target,
                                 SyncMethod method = SyncMethod::Marker);

// A small deterministic sync group. The leader is the first member by default;
// followers derive their clip-local time from the leader's time. Members are
// never reordered after add(), so map() output order matches declaration order.
class SyncGroup {
public:
    void add(u16 clip);
    void clear();
    void set_leader(usize index);
    void set_method(SyncMethod method) noexcept { method_ = method; }

    [[nodiscard]] bool empty() const noexcept { return clips_.empty(); }
    [[nodiscard]] usize size() const noexcept { return clips_.size(); }
    [[nodiscard]] u16 clip(usize index) const { return clips_[index]; }
    [[nodiscard]] u16 leader_clip() const { return empty() ? kInvalidClip : clips_[leader_]; }
    [[nodiscard]] usize leader_index() const noexcept { return leader_; }
    [[nodiscard]] SyncMethod method() const noexcept { return method_; }

    // Fills `out` with one clip-local time per member (out.size() must be
    // size()). `leader_time` is already in the leader's clip-local space.
    void map(const std::vector<Clip>& library, f32 leader_time, std::span<f32> out) const;

    // Convenience allocating overload.
    [[nodiscard]] std::vector<f32> map(const std::vector<Clip>& library, f32 leader_time) const;

private:
    std::vector<u16> clips_;
    usize leader_ = 0;
    SyncMethod method_ = SyncMethod::Marker;
};

} // namespace whale::anim
