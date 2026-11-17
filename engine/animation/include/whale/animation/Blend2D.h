#pragma once

#include "whale/animation/Clip.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"

#include <vector>

namespace whale::anim {

// One sample in a 2D locomotion blend space. `x` is usually forward speed and
// `y` lateral speed, but the axes are opaque floats.
struct BlendSample2D {
    f32 x = 0.0f;
    f32 y = 0.0f;
    u16 clip = 0;
};

// Triangle expressed as indices into BlendSpace2D::samples(). Explicit
// triangles are optional; without them the space auto-triangulates on the
// first evaluation.
struct BlendTriangle {
    u16 a = 0;
    u16 b = 0;
    u16 c = 0;
};

struct WeightedBlendSample {
    u16 sample = 0; // index into BlendSpace2D::samples()
    u16 clip = 0;
    f32 weight = 0.0f;
};

// Deterministic 2D blend space. Evaluation returns at most three weighted
// samples whose weights sum to one:
//
// - inside a triangle: barycentric weights (zero weights dropped),
// - outside the triangulated hull: the closest point on the hull, which folds
//   to an edge or vertex sample rather than extrapolating,
// - degenerate/collinear authoring: the two samples that bound the projection
//   on the dominant axis (or a single nearest sample).
//
// Auto-triangulation is a Bowyer-Watson Delaunay over unique sample positions.
// Points are inserted in declaration order and triangles are sorted by their
// sorted vertex indices, so two identical spaces always produce the same
// triangle list. Duplicate positions keep the first sample and are ignored by
// the triangulation.
class BlendSpace2D {
public:
    void add(f32 x, f32 y, u16 clip);

    // Explicit triangle list. Invalid indices or degenerate triangles are
    // rejected. Adding any triangle disables auto-triangulation until
    // clear_triangles() is called.
    bool add_triangle(u16 a, u16 b, u16 c);
    void clear_triangles();
    // Rebuilds the automatic triangulation now. Returns true when at least one
    // non-degenerate triangle was produced.
    bool triangulate();

    [[nodiscard]] bool empty() const noexcept { return samples_.empty(); }
    [[nodiscard]] usize size() const noexcept { return samples_.size(); }
    [[nodiscard]] const BlendSample2D& sample(usize index) const { return samples_[index]; }

    [[nodiscard]] bool has_explicit_triangles() const noexcept { return !triangles_.empty(); }
    [[nodiscard]] usize triangle_count() const;
    [[nodiscard]] const std::vector<BlendTriangle>& triangles() const;

    // Writes up to three weighted samples. The output order is deterministic:
    // weight descending, then sample index ascending.
    void evaluate(f32 x, f32 y, std::vector<WeightedBlendSample>& out) const;

    // Samples every weighted clip at `phase` (0..1 of its own duration) and
    // blends local TRS into `out`. Missing clips are skipped; an empty or
    // all-invalid space leaves the bind pose.
    void sample(const std::vector<Clip>& clips, const Skeleton& skeleton, f32 x, f32 y, f32 phase,
                Pose& out, Pose& scratch) const;

private:
    [[nodiscard]] const std::vector<BlendTriangle>& active_triangles() const;

    std::vector<BlendSample2D> samples_;
    std::vector<BlendTriangle> triangles_;
    mutable std::vector<BlendTriangle> auto_triangles_;
    mutable bool auto_valid_ = false;
};

} // namespace whale::anim
