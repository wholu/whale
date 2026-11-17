#include "whale/particles/ParticleCurve.h"

#include "whale/math/Math.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>

namespace whale::particles {
namespace {

constexpr f32 kCurveEpsilon = 1.0e-6f;

// Returns the segment start index for `time`. Times are expected to be sorted
// and strictly increasing after normalize(); callers that skip normalization
// still get a bounded linear scan rather than undefined behaviour.
usize find_segment_start(const auto& keys, f32 time) {
    if (keys.size() < 2) {
        return 0;
    }
    // upper_bound gives the first key strictly after `time`.
    const auto it = std::upper_bound(keys.begin(), keys.end(), time,
                                     [](f32 value, const auto& key) { return value < key.time; });
    if (it == keys.begin()) {
        return 0;
    }
    usize index = static_cast<usize>(std::distance(keys.begin(), it)) - 1u;
    if (index + 1u >= keys.size()) {
        index = keys.size() - 2u;
    }
    return index;
}

f32 hermite(f32 v0, f32 m0, f32 v1, f32 m1, f32 t, f32 duration) {
    const f32 t2 = t * t;
    const f32 t3 = t2 * t;
    const f32 h00 = 2.0f * t3 - 3.0f * t2 + 1.0f;
    const f32 h10 = t3 - 2.0f * t2 + t;
    const f32 h01 = -2.0f * t3 + 3.0f * t2;
    const f32 h11 = t3 - t2;
    return h00 * v0 + h10 * duration * m0 + h01 * v1 + h11 * duration * m1;
}

bool check_finite(std::string* error, const char* label, f32 value) {
    if (!std::isfinite(value)) {
        if (error != nullptr) {
            *error = std::format("{} must be finite", label);
        }
        return false;
    }
    return true;
}

} // namespace

bool curve_interpolation_valid(CurveInterpolation interpolation) {
    return interpolation == CurveInterpolation::Constant || interpolation == CurveInterpolation::Linear ||
           interpolation == CurveInterpolation::Cubic;
}

f32 ScalarCurve::eval(f32 normalized_life) const {
    return eval(normalized_life, CurveInterpolation::Linear);
}

f32 ScalarCurve::eval(f32 normalized_life, CurveInterpolation interpolation) const {
    if (keys_.empty()) {
        return 1.0f;
    }
    if (keys_.size() == 1u) {
        return keys_.front().value;
    }

    const f32 time = clamp(normalized_life, 0.0f, 1.0f);
    if (time <= keys_.front().time) {
        return keys_.front().value;
    }
    if (time >= keys_.back().time) {
        return keys_.back().value;
    }

    const usize start = find_segment_start(keys_, time);
    const ScalarCurveKey& a = keys_[start];
    const ScalarCurveKey& b = keys_[start + 1u];
    const f32 duration = b.time - a.time;
    if (duration <= kCurveEpsilon) {
        return b.value;
    }
    const f32 local = clamp((time - a.time) / duration, 0.0f, 1.0f);

    switch (interpolation) {
    case CurveInterpolation::Constant:
        return a.value;
    case CurveInterpolation::Cubic:
        return hermite(a.value, a.out_tangent, b.value, b.in_tangent, local, duration);
    case CurveInterpolation::Linear:
        break;
    }
    return lerp(a.value, b.value, local);
}

void ScalarCurve::normalize() {
    std::stable_sort(keys_.begin(), keys_.end(),
                     [](const ScalarCurveKey& a, const ScalarCurveKey& b) { return a.time < b.time; });
    // Duplicate times: keep the last authored key, which is the behaviour of
    // most curve editors when a key is dragged onto another.
    std::vector<ScalarCurveKey> deduped;
    deduped.reserve(keys_.size());
    for (const ScalarCurveKey& key : keys_) {
        if (!deduped.empty() && std::fabs(deduped.back().time - key.time) <= kCurveEpsilon) {
            deduped.back() = key;
        } else {
            deduped.push_back(key);
        }
    }
    keys_ = std::move(deduped);
}

bool ScalarCurve::valid(std::string* error) const {
    f32 previous_time = -1.0f;
    for (usize index = 0; index < keys_.size(); ++index) {
        const ScalarCurveKey& key = keys_[index];
        if (!check_finite(error, "curve key time", key.time) ||
            !check_finite(error, "curve key value", key.value) ||
            !check_finite(error, "curve key in tangent", key.in_tangent) ||
            !check_finite(error, "curve key out tangent", key.out_tangent)) {
            return false;
        }
        if (key.time < 0.0f || key.time > 1.0f) {
            if (error != nullptr) {
                *error = std::format("curve key {} time {} is outside [0, 1]", index, key.time);
            }
            return false;
        }
        if (index > 0u && key.time <= previous_time) {
            if (error != nullptr) {
                *error = std::format("curve key {} time {} is not strictly increasing", index, key.time);
            }
            return false;
        }
        previous_time = key.time;
    }
    return true;
}

Vec4 ColorGradient::eval(f32 normalized_life) const {
    if (keys_.empty()) {
        return Vec4{1.0f, 1.0f, 1.0f, 1.0f};
    }
    if (keys_.size() == 1u) {
        return keys_.front().color;
    }

    const f32 time = clamp(normalized_life, 0.0f, 1.0f);
    if (time <= keys_.front().time) {
        return keys_.front().color;
    }
    if (time >= keys_.back().time) {
        return keys_.back().color;
    }

    const usize start = find_segment_start(keys_, time);
    const ColorKey& a = keys_[start];
    const ColorKey& b = keys_[start + 1u];
    const f32 duration = b.time - a.time;
    if (duration <= kCurveEpsilon) {
        return b.color;
    }
    const f32 local = clamp((time - a.time) / duration, 0.0f, 1.0f);
    return Vec4{
        lerp(a.color.x, b.color.x, local),
        lerp(a.color.y, b.color.y, local),
        lerp(a.color.z, b.color.z, local),
        lerp(a.color.w, b.color.w, local),
    };
}

void ColorGradient::normalize() {
    std::stable_sort(keys_.begin(), keys_.end(),
                     [](const ColorKey& a, const ColorKey& b) { return a.time < b.time; });
    std::vector<ColorKey> deduped;
    deduped.reserve(keys_.size());
    for (const ColorKey& key : keys_) {
        if (!deduped.empty() && std::fabs(deduped.back().time - key.time) <= kCurveEpsilon) {
            deduped.back() = key;
        } else {
            deduped.push_back(key);
        }
    }
    keys_ = std::move(deduped);
}

bool ColorGradient::valid(std::string* error) const {
    f32 previous_time = -1.0f;
    for (usize index = 0; index < keys_.size(); ++index) {
        const ColorKey& key = keys_[index];
        if (!check_finite(error, "colour key time", key.time) ||
            !check_finite(error, "colour key red", key.color.x) ||
            !check_finite(error, "colour key green", key.color.y) ||
            !check_finite(error, "colour key blue", key.color.z) ||
            !check_finite(error, "colour key alpha", key.color.w)) {
            return false;
        }
        if (key.time < 0.0f || key.time > 1.0f) {
            if (error != nullptr) {
                *error = std::format("colour key {} time {} is outside [0, 1]", index, key.time);
            }
            return false;
        }
        if (index > 0u && key.time <= previous_time) {
            if (error != nullptr) {
                *error = std::format("colour key {} time {} is not strictly increasing", index, key.time);
            }
            return false;
        }
        previous_time = key.time;
    }
    return true;
}

f32 ScalarRange::sample(f32 random01) const {
    const f32 factor = clamp(random01, 0.0f, 1.0f);
    return lerp(min, max, factor);
}

f32 ScalarRange::eval(f32 normalized_life, f32 random01) const {
    const f32 base = sample(random01);
    return curve_enabled ? base * curve.eval(normalized_life) : base;
}

bool ScalarCurve::operator==(const ScalarCurve& other) const {
    return keys_ == other.keys_;
}

bool ColorKey::operator==(const ColorKey& other) const {
    return time == other.time && color.x == other.color.x && color.y == other.color.y &&
           color.z == other.color.z && color.w == other.color.w;
}

bool ColorGradient::operator==(const ColorGradient& other) const {
    return keys_ == other.keys_;
}

bool ScalarRange::operator==(const ScalarRange& other) const {
    return min == other.min && max == other.max && curve_enabled == other.curve_enabled &&
           curve == other.curve;
}

} // namespace whale::particles
