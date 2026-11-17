#include "whale/animation/Blend.h"

#include "whale/animation/Sampler.h"

#include <algorithm>

namespace whale::anim {

void BlendSpace1D::add(f32 position, u16 clip) {
    // Insert in sorted position, not at the end: evaluate() binary-searches samples_, and the
    // header promises "Positions are sorted on insert". A caller that trusted the doc and never
    // called sort() used to get a silently wrong neighbour pair - measured with three samples
    // added in descending order, evaluate(1.5) returned lower=upper=20 (the far end) with
    // alpha 0 instead of lower=10 upper=20 alpha=0.5, so the blend collapsed onto the wrong clip.
    // upper_bound keeps equal positions in declaration order.
    const auto where = std::upper_bound(samples_.begin(), samples_.end(), position,
                                        [](f32 value, const BlendSample& sample) {
                                            return value < sample.position;
                                        });
    samples_.insert(where, {position, clip});
}

void BlendSpace1D::sort() {
    std::stable_sort(samples_.begin(), samples_.end(),
                     [](const BlendSample& a, const BlendSample& b) { return a.position < b.position; });
}

void BlendSpace1D::evaluate(f32 position, u16& lower_clip, u16& upper_clip, f32& alpha) const {
    if (samples_.empty()) {
        lower_clip = 0;
        upper_clip = 0;
        alpha = 0.0f;
        return;
    }
    if (samples_.size() == 1 || position <= samples_.front().position) {
        lower_clip = samples_.front().clip;
        upper_clip = lower_clip;
        alpha = 0.0f;
        return;
    }
    if (position >= samples_.back().position) {
        lower_clip = samples_.back().clip;
        upper_clip = lower_clip;
        alpha = 0.0f;
        return;
    }

    const auto upper =
        std::upper_bound(samples_.begin(), samples_.end(), position,
                         [](f32 value, const BlendSample& sample) { return value < sample.position; });
    const usize next = static_cast<usize>(upper - samples_.begin());
    const usize lower = next == 0 ? 0 : next - 1;
    const f32 span = samples_[next].position - samples_[lower].position;
    lower_clip = samples_[lower].clip;
    upper_clip = samples_[next].clip;
    alpha = span > 1.0e-8f ? std::clamp((position - samples_[lower].position) / span, 0.0f, 1.0f) : 0.0f;
}

void BlendSpace1D::sample(const std::vector<Clip>& clips, const Skeleton& skeleton, f32 position, f32 phase,
                          Pose& out, Pose& scratch) const {
    u16 lower_clip = 0;
    u16 upper_clip = 0;
    f32 alpha = 0.0f;
    evaluate(position, lower_clip, upper_clip, alpha);

    out.reset_to_bind(skeleton);
    if (lower_clip < clips.size()) {
        const Clip& clip = clips[lower_clip];
        sample_clip(clip, std::clamp(phase, 0.0f, 1.0f) * clip.duration, out);
    }
    if (alpha <= 0.0f || lower_clip == upper_clip || upper_clip >= clips.size()) {
        return;
    }

    scratch.reset_to_bind(skeleton);
    const Clip& upper = clips[upper_clip];
    sample_clip(upper, std::clamp(phase, 0.0f, 1.0f) * upper.duration, scratch);
    blend_pose(out, scratch, alpha, out);
}

} // namespace whale::anim
