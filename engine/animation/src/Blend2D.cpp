#include "whale/animation/Blend2D.h"

#include "whale/animation/Sampler.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace whale::anim {
namespace {

constexpr f32 kPositionEpsilon = 1.0e-6f;
constexpr f32 kAreaEpsilon = 1.0e-9f;

struct Point2 {
    f32 x = 0.0f;
    f32 y = 0.0f;
};

struct RawTriangle {
    usize a = 0;
    usize b = 0;
    usize c = 0;
};

struct Edge {
    usize a = 0;
    usize b = 0;
};

f32 cross2(f32 ax, f32 ay, f32 bx, f32 by) {
    return ax * by - ay * bx;
}

f32 signed_area2(const Point2& a, const Point2& b, const Point2& c) {
    return cross2(b.x - a.x, b.y - a.y, c.x - a.x, c.y - a.y);
}

f32 distance_sq(const Point2& a, const Point2& b) {
    const f32 dx = a.x - b.x;
    const f32 dy = a.y - b.y;
    return dx * dx + dy * dy;
}

// Inclusive circumcircle test. Treating points on the circle as inside keeps
// cocircular grid samples from leaving holes in the triangulation; the excess
// triangles are removed at the boundary and the result is re-sorted.
bool circumcircle_contains(const Point2& a, const Point2& b, const Point2& c, const Point2& p) {
    const f32 d = 2.0f * signed_area2(a, b, c);
    if (std::fabs(d) < 1.0e-12f) {
        return false;
    }
    const f32 bx = b.x - a.x;
    const f32 by = b.y - a.y;
    const f32 cx = c.x - a.x;
    const f32 cy = c.y - a.y;
    const f32 px = p.x - a.x;
    const f32 py = p.y - a.y;
    const f32 b2 = bx * bx + by * by;
    const f32 c2 = cx * cx + cy * cy;
    const f32 ux = (cy * b2 - by * c2) / d;
    const f32 uy = (bx * c2 - cx * b2) / d;
    const f32 radius2 = ux * ux + uy * uy;
    // `ux, uy` is the circumcenter offset from `a`, so the test must measure the
    // point from the center, not from `a`.
    const f32 dx = px - ux;
    const f32 dy = py - uy;
    const f32 point2 = dx * dx + dy * dy;
    return point2 <= radius2 + 1.0e-5f * (1.0f + radius2);
}

bool same_edge(const Edge& edge, usize a, usize b) {
    return (edge.a == a && edge.b == b) || (edge.a == b && edge.b == a);
}

std::vector<BlendTriangle> build_triangulation(const std::vector<BlendSample2D>& samples) {
    if (samples.size() < 3) {
        return {};
    }

    // Unique positions in declaration order. Duplicate samples share the first
    // position and never produce a zero-area triangle. `unique_source` maps a
    // unique point back to the sample index used by the public weight list.
    std::vector<Point2> points;
    std::vector<usize> unique_source;
    for (usize sample_index = 0; sample_index < samples.size(); ++sample_index) {
        const BlendSample2D& sample = samples[sample_index];
        const Point2 candidate{sample.x, sample.y};
        bool duplicate = false;
        for (const Point2& existing : points) {
            if (distance_sq(existing, candidate) <= kPositionEpsilon * kPositionEpsilon) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) {
            points.push_back(candidate);
            unique_source.push_back(sample_index);
        }
    }
    if (points.size() < 3) {
        return {};
    }

    // Collinear input has no triangulation; evaluate() falls back to a 1D
    // projection on the dominant axis.
    bool collinear = true;
    for (usize index = 2; index < points.size(); ++index) {
        if (std::fabs(signed_area2(points[0], points[1], points[index])) > kAreaEpsilon) {
            collinear = false;
            break;
        }
    }
    if (collinear) {
        return {};
    }

    f32 min_x = points[0].x;
    f32 max_x = points[0].x;
    f32 min_y = points[0].y;
    f32 max_y = points[0].y;
    for (const Point2& point : points) {
        min_x = std::min(min_x, point.x);
        max_x = std::max(max_x, point.x);
        min_y = std::min(min_y, point.y);
        max_y = std::max(max_y, point.y);
    }
    const f32 span = std::max(max_x - min_x, max_y - min_y);
    const f32 center_x = 0.5f * (min_x + max_x);
    const f32 center_y = 0.5f * (min_y + max_y);
    const f32 radius = span * 10.0f + 1.0f;

    const usize super0 = points.size();
    const usize super1 = points.size() + 1;
    const usize super2 = points.size() + 2;
    std::vector<Point2> all = points;
    all.push_back({center_x - 2.0f * radius, center_y - radius});
    all.push_back({center_x + 2.0f * radius, center_y - radius});
    all.push_back({center_x, center_y + 2.0f * radius});

    std::vector<RawTriangle> work;
    work.push_back({super0, super1, super2});

    for (usize point_index = 0; point_index < points.size(); ++point_index) {
        const Point2& point = all[point_index];
        std::vector<usize> bad;
        for (usize triangle_index = 0; triangle_index < work.size(); ++triangle_index) {
            const RawTriangle& triangle = work[triangle_index];
            if (circumcircle_contains(all[triangle.a], all[triangle.b], all[triangle.c], point)) {
                bad.push_back(triangle_index);
            }
        }
        if (bad.empty()) {
            continue;
        }

        std::vector<Edge> boundary;
        for (const usize triangle_index : bad) {
            const RawTriangle& triangle = work[triangle_index];
            const usize vertices[3] = {triangle.a, triangle.b, triangle.c};
            for (usize edge_index = 0; edge_index < 3; ++edge_index) {
                const usize a = vertices[edge_index];
                const usize b = vertices[(edge_index + 1) % 3];
                bool found = false;
                for (usize index = 0; index < boundary.size(); ++index) {
                    if (same_edge(boundary[index], a, b)) {
                        boundary.erase(boundary.begin() + static_cast<isize>(index));
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    boundary.push_back({a, b});
                }
            }
        }

        // Remove bad triangles while preserving the relative order of the rest.
        std::vector<RawTriangle> kept;
        kept.reserve(work.size() - bad.size());
        usize bad_cursor = 0;
        for (usize triangle_index = 0; triangle_index < work.size(); ++triangle_index) {
            if (bad_cursor < bad.size() && bad[bad_cursor] == triangle_index) {
                ++bad_cursor;
                continue;
            }
            kept.push_back(work[triangle_index]);
        }
        work = std::move(kept);

        for (const Edge& edge : boundary) {
            if (std::fabs(signed_area2(all[edge.a], all[edge.b], all[point_index])) > kAreaEpsilon) {
                work.push_back({edge.a, edge.b, point_index});
            }
        }
    }

    std::vector<BlendTriangle> result;
    for (const RawTriangle& triangle : work) {
        if (triangle.a >= points.size() || triangle.b >= points.size() ||
            triangle.c >= points.size()) {
            continue;
        }
        std::array<u16, 3> sorted = {static_cast<u16>(unique_source[triangle.a]),
                                     static_cast<u16>(unique_source[triangle.b]),
                                     static_cast<u16>(unique_source[triangle.c])};
        std::sort(sorted.begin(), sorted.end());
        result.push_back({sorted[0], sorted[1], sorted[2]});
    }
    std::sort(result.begin(), result.end(), [](const BlendTriangle& a, const BlendTriangle& b) {
        if (a.a != b.a) {
            return a.a < b.a;
        }
        if (a.b != b.b) {
            return a.b < b.b;
        }
        return a.c < b.c;
    });
    result.erase(std::unique(result.begin(), result.end(),
                             [](const BlendTriangle& a, const BlendTriangle& b) {
                                 return a.a == b.a && a.b == b.b && a.c == b.c;
                             }),
                 result.end());
    return result;
}

// Barycentric coordinates for `p`. Returns false for a degenerate triangle.
bool barycentric(const Point2& p, const Point2& a, const Point2& b, const Point2& c, f32& wa,
                 f32& wb, f32& wc) {
    const f32 denominator = (b.y - c.y) * (a.x - c.x) + (c.x - b.x) * (a.y - c.y);
    if (std::fabs(denominator) < 1.0e-12f) {
        return false;
    }
    wa = ((b.y - c.y) * (p.x - c.x) + (c.x - b.x) * (p.y - c.y)) / denominator;
    wb = ((c.y - a.y) * (p.x - c.x) + (a.x - c.x) * (p.y - c.y)) / denominator;
    wc = 1.0f - wa - wb;
    return true;
}

struct ClosestFeature {
    f32 weights[3] = {0.0f, 0.0f, 0.0f};
    f32 distance2 = 0.0f;
};

ClosestFeature closest_on_triangle(const Point2& p, const Point2& a, const Point2& b, const Point2& c) {
    ClosestFeature best;
    best.weights[0] = 1.0f;
    best.distance2 = distance_sq(p, a);

    const Point2* vertices[3] = {&a, &b, &c};
    for (usize index = 1; index < 3; ++index) {
        const f32 distance = distance_sq(p, *vertices[index]);
        if (distance < best.distance2) {
            best.distance2 = distance;
            best.weights[0] = 0.0f;
            best.weights[1] = 0.0f;
            best.weights[2] = 0.0f;
            best.weights[index] = 1.0f;
        }
    }

    for (usize edge = 0; edge < 3; ++edge) {
        const Point2& start = *vertices[edge];
        const Point2& end = *vertices[(edge + 1) % 3];
        const f32 dx = end.x - start.x;
        const f32 dy = end.y - start.y;
        const f32 length2 = dx * dx + dy * dy;
        if (!(length2 > 0.0f)) {
            continue;
        }
        const f32 t = std::clamp(((p.x - start.x) * dx + (p.y - start.y) * dy) / length2, 0.0f, 1.0f);
        const Point2 projected{start.x + dx * t, start.y + dy * t};
        const f32 distance = distance_sq(p, projected);
        if (distance < best.distance2) {
            best.distance2 = distance;
            best.weights[0] = 0.0f;
            best.weights[1] = 0.0f;
            best.weights[2] = 0.0f;
            best.weights[edge] = 1.0f - t;
            best.weights[(edge + 1) % 3] = t;
        }
    }
    return best;
}

void push_weight(std::vector<WeightedBlendSample>& out, const BlendSample2D& sample, usize index,
                 f32 weight) {
    if (weight > 1.0e-6f) {
        out.push_back({static_cast<u16>(index), sample.clip, weight});
    }
}

void sort_weighted(std::vector<WeightedBlendSample>& out) {
    std::stable_sort(out.begin(), out.end(), [](const WeightedBlendSample& a,
                                                const WeightedBlendSample& b) {
        if (a.weight != b.weight) {
            return a.weight > b.weight;
        }
        return a.sample < b.sample;
    });
}

void normalize(std::vector<WeightedBlendSample>& out) {
    f32 total = 0.0f;
    for (const WeightedBlendSample& sample : out) {
        total += sample.weight;
    }
    if (total > 1.0e-8f) {
        for (WeightedBlendSample& sample : out) {
            sample.weight /= total;
        }
    }
}

// Collinear/single-point fallback: blend along the dominant axis.
void evaluate_degenerate(const std::vector<BlendSample2D>& samples, f32 x, f32 y,
                         std::vector<WeightedBlendSample>& out) {
    if (samples.empty()) {
        return;
    }
    if (samples.size() == 1) {
        out.push_back({0, samples[0].clip, 1.0f});
        return;
    }

    f32 min_x = samples[0].x;
    f32 max_x = samples[0].x;
    f32 min_y = samples[0].y;
    f32 max_y = samples[0].y;
    for (const BlendSample2D& sample : samples) {
        min_x = std::min(min_x, sample.x);
        max_x = std::max(max_x, sample.x);
        min_y = std::min(min_y, sample.y);
        max_y = std::max(max_y, sample.y);
    }
    const bool use_x = (max_x - min_x) >= (max_y - min_y);
    const f32 query = use_x ? x : y;
    auto project = [use_x](const BlendSample2D& sample) { return use_x ? sample.x : sample.y; };

    f32 low_projection = project(samples[0]);
    f32 high_projection = project(samples[0]);
    usize low_index = 0;
    usize high_index = 0;
    for (usize index = 0; index < samples.size(); ++index) {
        const f32 value = project(samples[index]);
        if (value < low_projection || (value == low_projection && index < low_index)) {
            low_projection = value;
            low_index = index;
        }
        if (value > high_projection || (value == high_projection && index < high_index)) {
            high_projection = value;
            high_index = index;
        }
    }
    if (query <= low_projection) {
        out.push_back({static_cast<u16>(low_index), samples[low_index].clip, 1.0f});
        return;
    }
    if (query >= high_projection) {
        out.push_back({static_cast<u16>(high_index), samples[high_index].clip, 1.0f});
        return;
    }

    usize lower_index = low_index;
    usize upper_index = high_index;
    f32 lower_projection = low_projection;
    f32 upper_projection = high_projection;
    for (usize index = 0; index < samples.size(); ++index) {
        const f32 value = project(samples[index]);
        if (value <= query && (value > lower_projection || (value == lower_projection && index < lower_index))) {
            lower_projection = value;
            lower_index = index;
        }
        if (value >= query && (value < upper_projection || (value == upper_projection && index < upper_index))) {
            upper_projection = value;
            upper_index = index;
        }
    }
    if (lower_index == upper_index || !(upper_projection > lower_projection)) {
        out.push_back({static_cast<u16>(lower_index), samples[lower_index].clip, 1.0f});
        return;
    }
    const f32 alpha = (query - lower_projection) / (upper_projection - lower_projection);
    push_weight(out, samples[lower_index], lower_index, 1.0f - alpha);
    push_weight(out, samples[upper_index], upper_index, alpha);
}

} // namespace

void BlendSpace2D::add(f32 x, f32 y, u16 clip) {
    samples_.push_back({x, y, clip});
    auto_valid_ = false;
}

bool BlendSpace2D::add_triangle(u16 a, u16 b, u16 c) {
    if (static_cast<usize>(a) >= samples_.size() || static_cast<usize>(b) >= samples_.size() ||
        static_cast<usize>(c) >= samples_.size()) {
        return false;
    }
    if (a == b || b == c || a == c) {
        return false;
    }
    const Point2 pa{samples_[a].x, samples_[a].y};
    const Point2 pb{samples_[b].x, samples_[b].y};
    const Point2 pc{samples_[c].x, samples_[c].y};
    if (std::fabs(signed_area2(pa, pb, pc)) <= kAreaEpsilon) {
        return false;
    }
    triangles_.push_back({a, b, c});
    auto_valid_ = false;
    return true;
}

void BlendSpace2D::clear_triangles() {
    triangles_.clear();
    auto_valid_ = false;
}

bool BlendSpace2D::triangulate() {
    auto_triangles_ = build_triangulation(samples_);
    auto_valid_ = true;
    return !auto_triangles_.empty();
}

const std::vector<BlendTriangle>& BlendSpace2D::active_triangles() const {
    if (!triangles_.empty()) {
        return triangles_;
    }
    if (!auto_valid_) {
        auto_triangles_ = build_triangulation(samples_);
        auto_valid_ = true;
    }
    return auto_triangles_;
}

usize BlendSpace2D::triangle_count() const {
    return active_triangles().size();
}

const std::vector<BlendTriangle>& BlendSpace2D::triangles() const {
    return active_triangles();
}

void BlendSpace2D::evaluate(f32 x, f32 y, std::vector<WeightedBlendSample>& out) const {
    out.clear();
    if (samples_.empty()) {
        return;
    }

    const Point2 query{x, y};
    const std::vector<BlendTriangle>& active = active_triangles();

    for (const BlendTriangle& triangle : active) {
        const BlendSample2D& sa = samples_[triangle.a];
        const BlendSample2D& sb = samples_[triangle.b];
        const BlendSample2D& sc = samples_[triangle.c];
        f32 wa = 0.0f;
        f32 wb = 0.0f;
        f32 wc = 0.0f;
        if (!barycentric(query, {sa.x, sa.y}, {sb.x, sb.y}, {sc.x, sc.y}, wa, wb, wc)) {
            continue;
        }
        if (wa >= -1.0e-5f && wb >= -1.0e-5f && wc >= -1.0e-5f) {
            wa = std::max(wa, 0.0f);
            wb = std::max(wb, 0.0f);
            wc = std::max(wc, 0.0f);
            push_weight(out, sa, triangle.a, wa);
            push_weight(out, sb, triangle.b, wb);
            push_weight(out, sc, triangle.c, wc);
            if (out.empty()) {
                out.push_back({triangle.a, sa.clip, 1.0f});
            } else {
                normalize(out);
            }
            sort_weighted(out);
            return;
        }
    }

    if (active.empty()) {
        evaluate_degenerate(samples_, x, y, out);
        sort_weighted(out);
        normalize(out);
        return;
    }

    f32 best_distance = 0.0f;
    bool have_best = false;
    BlendTriangle best_triangle{};
    ClosestFeature best_feature{};
    for (const BlendTriangle& triangle : active) {
        const BlendSample2D& sa = samples_[triangle.a];
        const BlendSample2D& sb = samples_[triangle.b];
        const BlendSample2D& sc = samples_[triangle.c];
        const ClosestFeature feature =
            closest_on_triangle(query, {sa.x, sa.y}, {sb.x, sb.y}, {sc.x, sc.y});
        if (!have_best || feature.distance2 < best_distance) {
            have_best = true;
            best_distance = feature.distance2;
            best_triangle = triangle;
            best_feature = feature;
        }
    }
    if (have_best) {
        push_weight(out, samples_[best_triangle.a], best_triangle.a, best_feature.weights[0]);
        push_weight(out, samples_[best_triangle.b], best_triangle.b, best_feature.weights[1]);
        push_weight(out, samples_[best_triangle.c], best_triangle.c, best_feature.weights[2]);
        if (out.empty()) {
            out.push_back({best_triangle.a, samples_[best_triangle.a].clip, 1.0f});
        } else {
            normalize(out);
        }
        sort_weighted(out);
    }
}

void BlendSpace2D::sample(const std::vector<Clip>& clips, const Skeleton& skeleton, f32 x, f32 y,
                          f32 phase, Pose& out, Pose& scratch) const {
    out.reset_to_bind(skeleton);
    std::vector<WeightedBlendSample> weights;
    evaluate(x, y, weights);
    if (weights.empty()) {
        return;
    }

    const f32 clamped_phase = std::clamp(phase, 0.0f, 1.0f);
    f32 total = 0.0f;
    for (const WeightedBlendSample& entry : weights) {
        if (static_cast<usize>(entry.clip) >= clips.size()) {
            continue;
        }
        const Clip& clip = clips[entry.clip];
        const f32 time = clip.duration > 0.0f ? clamped_phase * clip.duration : 0.0f;
        scratch.reset_to_bind(skeleton);
        sample_clip(clip, time, scratch);
        if (!(total > 0.0f)) {
            out = scratch;
            total = entry.weight;
            continue;
        }
        const f32 alpha = entry.weight / (total + entry.weight);
        blend_pose(out, scratch, alpha, out);
        total += entry.weight;
    }
}

} // namespace whale::anim
