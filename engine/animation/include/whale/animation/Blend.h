#pragma once

#include "whale/animation/Clip.h"
#include "whale/animation/Pose.h"

#include <span>
#include <vector>

namespace whale::anim {

// One sample on a 1D locomotion axis. Positions are sorted on insert;
// duplicate positions keep declaration order.
struct BlendSample {
    f32 position = 0.0f;
    u16 clip = 0;
};

// 1D blend space. Evaluation returns the two neighbouring samples and the
// weight of the upper neighbour. Outside the range both indices clamp to the
// end sample and the weight is 0.
class BlendSpace1D {
public:
    void add(f32 position, u16 clip);
    void sort();
    [[nodiscard]] bool empty() const noexcept { return samples_.empty(); }
    [[nodiscard]] usize size() const noexcept { return samples_.size(); }
    [[nodiscard]] const BlendSample& sample(usize index) const { return samples_[index]; }

    void evaluate(f32 position, u16& lower_clip, u16& upper_clip, f32& alpha) const;

    // Samples both clips at their own clip-local time (phase is 0..1 of each
    // clip duration) and blends the local TRS. Missing clips fall back to the
    // bind pose.
    void sample(const std::vector<Clip>& clips, const Skeleton& skeleton, f32 position, f32 phase, Pose& out,
                Pose& scratch) const;

    std::vector<BlendSample> samples_;
};

} // namespace whale::anim
