#include "whale/animation/Sampler.h"

#include <algorithm>
#include <cmath>

namespace whale::anim {
namespace {

[[nodiscard]] usize value_index(const Track& track, usize key) {
    return track.interpolation == Interpolation::Cubic ? key * 3 + 1 : key;
}

[[nodiscard]] Vec4 track_value(const Track& track, usize key) {
    const usize index = value_index(track, key);
    return index < track.values.size() ? track.values[index] : Vec4{};
}

[[nodiscard]] Vec4 hermite(const Vec4& v0, const Vec4& out0, const Vec4& v1, const Vec4& in1, f32 u, f32 dt) {
    const f32 u2 = u * u;
    const f32 u3 = u2 * u;
    const f32 h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
    const f32 h10 = u3 - 2.0f * u2 + u;
    const f32 h01 = -2.0f * u3 + 3.0f * u2;
    const f32 h11 = u3 - u2;
    return {h00 * v0.x + h10 * dt * out0.x + h01 * v1.x + h11 * dt * in1.x,
            h00 * v0.y + h10 * dt * out0.y + h01 * v1.y + h11 * dt * in1.y,
            h00 * v0.z + h10 * dt * out0.z + h01 * v1.z + h11 * dt * in1.z,
            h00 * v0.w + h10 * dt * out0.w + h01 * v1.w + h11 * dt * in1.w};
}

[[nodiscard]] Vec4 cubic_element(const Track& track, usize key, usize offset) {
    const usize index = key * 3 + offset;
    return index < track.values.size() ? track.values[index] : Vec4{};
}

} // namespace

f32 wrap_clip_time(f32 time, f32 duration, bool loop) {
    if (!(duration > 0.0f) || !std::isfinite(time)) {
        return 0.0f;
    }
    if (loop) {
        f32 wrapped = std::fmod(time, duration);
        if (wrapped < 0.0f) {
            wrapped += duration;
        }
        return wrapped;
    }
    return std::clamp(time, 0.0f, duration);
}

Vec4 sample_track(const Track& track, f32 time) {
    const usize count = track.times.size();
    if (count == 0 || track.values.empty()) {
        return Vec4{};
    }
    if (count == 1 || time <= track.times.front()) {
        return track_value(track, 0);
    }
    if (time >= track.times.back()) {
        return track_value(track, count - 1);
    }

    const auto upper = std::upper_bound(track.times.begin(), track.times.end(), time);
    const usize next = static_cast<usize>(upper - track.times.begin());
    const usize key = next == 0 ? 0 : next - 1;
    if (key + 1 >= count) {
        return track_value(track, count - 1);
    }

    const f32 t0 = track.times[key];
    const f32 t1 = track.times[key + 1];
    const f32 dt = t1 - t0;
    if (!(dt > 0.0f)) {
        return track_value(track, key + 1);
    }
    const f32 u = std::clamp((time - t0) / dt, 0.0f, 1.0f);

    if (track.interpolation == Interpolation::Step) {
        return track_value(track, key);
    }
    if (track.interpolation == Interpolation::Cubic) {
        const Vec4 v0 = cubic_element(track, key, 1);
        const Vec4 out0 = cubic_element(track, key, 2);
        const Vec4 in1 = cubic_element(track, key + 1, 0);
        const Vec4 v1 = cubic_element(track, key + 1, 1);
        Vec4 result = hermite(v0, out0, v1, in1, u, dt);
        if (track.path == TrackPath::Rotation) {
            const Quat rotation = Quat{result.x, result.y, result.z, result.w}.normalized();
            return {rotation.x, rotation.y, rotation.z, rotation.w};
        }
        return result;
    }

    const Vec4 a = track_value(track, key);
    const Vec4 b = track_value(track, key + 1);
    if (track.path == TrackPath::Rotation) {
        const Quat rotation =
            Quat::slerp(Quat{a.x, a.y, a.z, a.w}.normalized(), Quat{b.x, b.y, b.z, b.w}.normalized(), u);
        return {rotation.x, rotation.y, rotation.z, rotation.w};
    }
    return {a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u, a.z + (b.z - a.z) * u, 0.0f};
}

void sample_clip(const Clip& clip, f32 time, Pose& pose) {
    const f32 clamped = wrap_clip_time(time, clip.duration, false);
    for (const Track& track : clip.tracks) {
        if (track.bone >= pose.local.size() || track.bone == kInvalidBone) {
            continue;
        }
        const Vec4 value = sample_track(track, clamped);
        Transform& transform = pose.local[track.bone];
        switch (track.path) {
        case TrackPath::Translation:
            transform.position = {value.x, value.y, value.z};
            break;
        case TrackPath::Rotation: {
            Quat rotation{value.x, value.y, value.z, value.w};
            transform.rotation = rotation.length_squared() > 0.0f ? rotation.normalized() : Quat::identity();
            break;
        }
        case TrackPath::Scale:
            transform.scale = {value.x, value.y, value.z};
            break;
        }
    }
}

Transform sample_root(const Clip& clip, const Skeleton& skeleton, f32 time) {
    Transform result = Transform{};
    if (clip.root_bone == kInvalidBone || clip.root_bone >= skeleton.bone_count()) {
        return result;
    }
    result = skeleton.bones[clip.root_bone].bind_local;
    const f32 clamped = wrap_clip_time(time, clip.duration, false);
    for (const Track& track : clip.tracks) {
        if (track.bone != clip.root_bone) {
            continue;
        }
        const Vec4 value = sample_track(track, clamped);
        switch (track.path) {
        case TrackPath::Translation:
            result.position = {value.x, value.y, value.z};
            break;
        case TrackPath::Rotation: {
            Quat rotation{value.x, value.y, value.z, value.w};
            result.rotation = rotation.length_squared() > 0.0f ? rotation.normalized() : Quat::identity();
            break;
        }
        case TrackPath::Scale:
            result.scale = {value.x, value.y, value.z};
            break;
        }
    }
    return result;
}

} // namespace whale::anim
