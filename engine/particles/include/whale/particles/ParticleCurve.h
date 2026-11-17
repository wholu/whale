#pragma once

#include <string>
#include <vector>

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

namespace whale::particles {

// Particle curves are authored on normalized life time [0, 1]. Evaluation is
// clamped, so values outside the authored range are never extrapolated. An
// empty curve returns 1.0, which makes "no curve" a multiplicative identity
// for size/scale and an opaque white fallback for colour.
enum class CurveInterpolation : u8 {
    Constant = 0,
    Linear = 1,
    Cubic = 2,
};

struct ScalarCurveKey {
    f32 time = 0.0f;
    f32 value = 0.0f;
    // Hermite tangents in value units per second of normalized lifetime.
    // Zero tangents produce a smooth ease between adjacent keys.
    f32 in_tangent = 0.0f;
    f32 out_tangent = 0.0f;

    bool operator==(const ScalarCurveKey&) const = default;
};

class ScalarCurve {
public:
    ScalarCurve() = default;
    explicit ScalarCurve(f32 constant) : keys_{{0.0f, constant, 0.0f, 0.0f}} {}

    [[nodiscard]] f32 eval(f32 normalized_life) const;
    [[nodiscard]] f32 eval(f32 normalized_life, CurveInterpolation interpolation) const;

    // Sorts keys by time and removes duplicate-time keys (last one wins).
    // Authoring tools call this before validation; runtime data is expected to
    // be already normalized so evaluation never allocates or mutates.
    void normalize();
    [[nodiscard]] bool valid(std::string* error = nullptr) const;

    [[nodiscard]] bool empty() const noexcept { return keys_.empty(); }
    [[nodiscard]] usize size() const noexcept { return keys_.size(); }
    [[nodiscard]] const std::vector<ScalarCurveKey>& keys() const noexcept { return keys_; }
    [[nodiscard]] std::vector<ScalarCurveKey>& keys() noexcept { return keys_; }

    [[nodiscard]] bool operator==(const ScalarCurve& other) const;

private:
    std::vector<ScalarCurveKey> keys_;
};

struct ColorKey {
    f32 time = 0.0f;
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};

    [[nodiscard]] bool operator==(const ColorKey& other) const;
};

// Straight-alpha RGBA gradient. Channels are not clamped so emissive curves
// may exceed 1.0; the renderer decides whether that is tone-mapped.
class ColorGradient {
public:
    ColorGradient() = default;
    explicit ColorGradient(const Vec4& constant) : keys_{{0.0f, constant}} {}

    [[nodiscard]] Vec4 eval(f32 normalized_life) const;

    void normalize();
    [[nodiscard]] bool valid(std::string* error = nullptr) const;

    [[nodiscard]] bool empty() const noexcept { return keys_.empty(); }
    [[nodiscard]] usize size() const noexcept { return keys_.size(); }
    [[nodiscard]] const std::vector<ColorKey>& keys() const noexcept { return keys_; }
    [[nodiscard]] std::vector<ColorKey>& keys() noexcept { return keys_; }

    [[nodiscard]] static ColorGradient white() { return ColorGradient{Vec4{1.0f, 1.0f, 1.0f, 1.0f}}; }

    [[nodiscard]] bool operator==(const ColorGradient& other) const;

private:
    std::vector<ColorKey> keys_;
};

// Authoring range plus an optional curve over life. `random01` is sampled once
// at spawn, so a particle keeps a stable base value for its whole lifetime.
struct ScalarRange {
    f32 min = 1.0f;
    f32 max = 1.0f;
    bool curve_enabled = false;
    ScalarCurve curve{1.0f};

    [[nodiscard]] f32 sample(f32 random01) const;
    [[nodiscard]] f32 eval(f32 normalized_life, f32 random01) const;

    [[nodiscard]] bool operator==(const ScalarRange& other) const;
};

[[nodiscard]] bool curve_interpolation_valid(CurveInterpolation interpolation);

} // namespace whale::particles
