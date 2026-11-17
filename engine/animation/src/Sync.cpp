#include "whale/animation/Sync.h"

#include "whale/animation/Sampler.h"

#include <algorithm>
#include <cmath>

namespace whale::anim {
namespace {

const Clip* clip_at(const std::vector<Clip>& library, u16 index) {
    return index < library.size() ? &library[index] : nullptr;
}

std::vector<SyncMarker> sorted_markers(const Clip& clip) {
    std::vector<SyncMarker> markers = clip.sync_markers;
    std::stable_sort(markers.begin(), markers.end(), [](const SyncMarker& a, const SyncMarker& b) {
        if (a.time != b.time) {
            return a.time < b.time;
        }
        return a.name_hash < b.name_hash;
    });
    return markers;
}

// Returns the fractional position of `time` inside the segment that starts at
// markers[index]. The final segment wraps around the loop seam when asked.
bool segment_fraction(const std::vector<SyncMarker>& markers, usize index, f32 clip_duration,
                      bool loop, f32 time, f32& fraction) {
    if (markers.empty()) {
        return false;
    }
    const f32 start = markers[index].time;
    // The final segment only wraps around to the first marker when the clip loops. A
    // non-looping clip's tail runs from the last marker to the clip's end, so using
    // first + duration there stretched the tail by the marker span: two clips whose
    // markers sit at different positions mapped the same query to different fractions and
    // the follower drifted out of phase.
    const bool last_segment = index + 1 >= markers.size();
    const f32 end = !last_segment ? markers[index + 1].time
                                  : (loop ? markers[0].time + clip_duration : clip_duration);
    f32 query = time;
    if (loop && end > clip_duration && query < start) {
        query += clip_duration;
    }
    if (!(end > start)) {
        return false;
    }
    if (query < start || query >= end) {
        return false;
    }
    fraction = std::clamp((query - start) / (end - start), 0.0f, 1.0f);
    return true;
}

} // namespace

void sort_sync_markers(Clip& clip) {
    std::stable_sort(clip.sync_markers.begin(), clip.sync_markers.end(),
                     [](const SyncMarker& a, const SyncMarker& b) {
                         if (a.time != b.time) {
                             return a.time < b.time;
                         }
                         return a.name_hash < b.name_hash;
                     });
}

f32 normalized_phase(const Clip& clip, f32 time) {
    if (!(clip.duration > 0.0f)) {
        return 0.0f;
    }
    return std::clamp(time / clip.duration, 0.0f, 1.0f);
}

f32 sync_clip_time(const Clip& leader, f32 leader_time, const Clip& target, SyncMethod method) {
    if (!(leader.duration > 0.0f) || !(target.duration > 0.0f)) {
        return 0.0f;
    }

    const f32 leader_local = wrap_clip_time(leader_time, leader.duration, leader.loop);
    const f32 phase = normalized_phase(leader, leader_local);

    if (method == SyncMethod::Marker && leader.sync_markers.size() >= 2 &&
        target.sync_markers.size() >= 2) {
        const std::vector<SyncMarker> leader_markers = sorted_markers(leader);
        const std::vector<SyncMarker> target_markers = sorted_markers(target);

        for (usize index = 0; index < leader_markers.size(); ++index) {
            f32 fraction = 0.0f;
            if (!segment_fraction(leader_markers, index, leader.duration, leader.loop, leader_local,
                                  fraction)) {
                continue;
            }
            const u32 name = leader_markers[index].name_hash;
            for (usize target_index = 0; target_index < target_markers.size(); ++target_index) {
                if (target_markers[target_index].name_hash != name) {
                    continue;
                }
                const usize target_next =
                    target_index + 1 < target_markers.size() ? target_index + 1 : 0;
                // The documented rule is a matching PAIR: the segment's end marker must
                // match too. Matching only the start name stretched [A..B] onto the
                // target's [A..C] whenever the two clips list their markers in a
                // different order, which is exactly the drift markers exist to prevent.
                const u32 next_name =
                    leader_markers[index + 1 < leader_markers.size() ? index + 1 : 0].name_hash;
                if (target_markers[target_next].name_hash != next_name) {
                    break; // no matching pair -> normalized fallback, as documented
                }
                const f32 start = target_markers[target_index].time;
                const f32 end = target_next > target_index
                                    ? target_markers[target_next].time
                                    : (target.loop ? target_markers[0].time + target.duration
                                                   : target.duration);
                const f32 mapped = start + (end - start) * fraction;
                return wrap_clip_time(mapped, target.duration, target.loop);
            }
            break;
        }
    }

    return wrap_clip_time(phase * target.duration, target.duration, target.loop);
}

void SyncGroup::add(u16 clip) {
    clips_.push_back(clip);
}

void SyncGroup::clear() {
    clips_.clear();
    leader_ = 0;
}

void SyncGroup::set_leader(usize index) {
    if (index < clips_.size()) {
        leader_ = index;
    }
}

void SyncGroup::map(const std::vector<Clip>& library, f32 leader_time, std::span<f32> out) const {
    if (out.size() != clips_.size() || clips_.empty()) {
        return;
    }
    const Clip* leader = clip_at(library, clips_[leader_]);
    if (leader == nullptr) {
        std::fill(out.begin(), out.end(), 0.0f);
        return;
    }
    const f32 leader_local = wrap_clip_time(leader_time, leader->duration, leader->loop);
    for (usize index = 0; index < clips_.size(); ++index) {
        if (index == leader_) {
            out[index] = leader_local;
            continue;
        }
        const Clip* target = clip_at(library, clips_[index]);
        out[index] = target != nullptr ? sync_clip_time(*leader, leader_local, *target, method_) : 0.0f;
    }
}

std::vector<f32> SyncGroup::map(const std::vector<Clip>& library, f32 leader_time) const {
    std::vector<f32> out(clips_.size(), 0.0f);
    map(library, leader_time, std::span<f32>(out.data(), out.size()));
    return out;
}

} // namespace whale::anim
