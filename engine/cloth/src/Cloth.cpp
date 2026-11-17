#include "whale/cloth/Cloth.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>

namespace whale::cloth {
namespace {

constexpr f32 kMinimumLength = 1.0e-6f;
constexpr f32 kTeleportEpsilon = 1.0e-5f;
constexpr u32 kInvalidVertex = 0xFFFFFFFFu;

[[nodiscard]] bool finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] u64 edge_key(u32 a, u32 b) {
    const u32 low = std::min(a, b);
    const u32 high = std::max(a, b);
    return (static_cast<u64>(low) << 32u) | static_cast<u64>(high);
}

struct EdgeRef {
    u64 key = 0;
    u32 a = 0;
    u32 b = 0;
    u32 opposite = 0;
};

struct EdgeLess {
    [[nodiscard]] bool operator()(const EdgeRef& left, const EdgeRef& right) const noexcept {
        if (left.key != right.key) {
            return left.key < right.key;
        }
        return left.opposite < right.opposite;
    }
};

// Sleep is an optimization, not a state the docs promise to preserve. Any tunable change invalidates
// the settled state, so the comparison is deliberately exhaustive rather than limited to motion.
[[nodiscard]] bool same_params(const ClothParams& a, const ClothParams& b) {
    return length_squared(a.gravity - b.gravity) == 0.0f &&
           length_squared(a.wind - b.wind) == 0.0f && a.wind_drag == b.wind_drag &&
           a.air_drag == b.air_drag && a.damping == b.damping && a.thickness == b.thickness &&
           a.friction == b.friction && a.max_acceleration == b.max_acceleration &&
           a.max_speed == b.max_speed && a.edge_compliance == b.edge_compliance &&
           a.shear_compliance == b.shear_compliance && a.bend_compliance == b.bend_compliance &&
           a.tether_scale == b.tether_scale && a.max_stretch == b.max_stretch &&
           a.teleport_threshold == b.teleport_threshold &&
           a.anim_drive_stiffness == b.anim_drive_stiffness && a.substeps == b.substeps &&
           a.iterations == b.iterations && a.sleep_frames == b.sleep_frames &&
           a.sleep_speed == b.sleep_speed && a.enable_lra == b.enable_lra;
}

} // namespace

void Cloth::clear() noexcept {
    rest_.clear();
    uv_.clear();
    indices_.clear();
    pinned_.clear();
    skin_.clear();
    anim_weight_.clear();
    position_.clear();
    previous_.clear();
    velocity_.clear();
    goal_.clear();
    goal_scratch_.clear();
    normal_.clear();
    rest_normal_.clear();
    constraints_.clear();
    bends_.clear();
    tether_anchor_.clear();
    tether_length_.clear();
    adjacency_offsets_.clear();
    adjacency_.clear();
    colliders_.clear();
    contact_.clear();
    contact_normal_.clear();
    pinned_count_ = 0;
    reset_count_ = 0;
    sleep_counter_ = 0;
    steps_since_wake_ = 1;
    sleeping_ = false;
    have_goal_ = false;
    stats_ = ClothStats{};
}

bool Cloth::build(const ClothDesc& desc, const ClothParams& params) {
    clear();

    const usize count = desc.rest_positions.size();
    if (count < 3) {
        WHALE_LOG_ERROR("cloth", "build needs at least 3 vertices, got {}", count);
        return false;
    }
    if (desc.indices.empty() || desc.indices.size() % 3 != 0) {
        WHALE_LOG_ERROR("cloth", "build needs a non-empty triangle list");
        return false;
    }
    for (u32 index : desc.indices) {
        if (static_cast<usize>(index) >= count) {
            WHALE_LOG_ERROR("cloth", "triangle index {} is outside {} vertices", index, count);
            clear();
            return false;
        }
    }
    for (const Vec3& position : desc.rest_positions) {
        if (!finite(position)) {
            WHALE_LOG_ERROR("cloth", "rest mesh contains a non-finite position");
            clear();
            return false;
        }
    }
    if (count > 5000) {
        WHALE_LOG_WARN("cloth", "vertex count {} exceeds the 5000-vertex C1 budget", count);
    }

    params_ = params;
    sanitize_params();

    rest_ = desc.rest_positions;
    indices_ = desc.indices;
    uv_.resize(count);
    if (desc.uvs.size() == count) {
        for (usize i = 0; i < count; ++i) {
            uv_[i] = desc.uvs[i];
        }
    }

    pinned_.resize(count);
    for (usize i = 0; i < count && i < desc.pinned.size(); ++i) {
        pinned_[i] = desc.pinned[i] != 0 ? 1u : 0u;
    }
    for (usize i = 0; i < count; ++i) {
        if (pinned_[i] != 0) {
            ++pinned_count_;
        }
    }

    skin_.resize(count);
    if (!desc.skin.empty()) {
        if (desc.skin.size() != count) {
            WHALE_LOG_WARN("cloth", "skin binding count {} does not match {} vertices; falling back to joint 0",
                         desc.skin.size(), count);
        }
        const usize copy_count = std::min(desc.skin.size(), count);
        for (usize i = 0; i < copy_count; ++i) {
            skin_[i] = desc.skin[i];
        }
    }
    for (usize i = 0; i < count; ++i) {
        f32 total = 0.0f;
        for (usize k = 0; k < 4; ++k) {
            if (skin_[i].weight[k] < 0.0f || !std::isfinite(skin_[i].weight[k])) {
                skin_[i].weight[k] = 0.0f;
            }
            total += skin_[i].weight[k];
        }
        if (total <= 0.0f) {
            skin_[i].joint[0] = 0;
            skin_[i].weight[0] = 1.0f;
        } else {
            for (usize k = 0; k < 4; ++k) {
                skin_[i].weight[k] /= total;
            }
        }
    }

    anim_weight_.resize(count);
    if (desc.animation_weights.size() == count) {
        for (usize i = 0; i < count; ++i) {
            const f32 weight = desc.animation_weights[i];
            anim_weight_[i] = std::isfinite(weight) ? std::clamp(weight, 0.0f, 1.0f) : 0.0f;
        }
    }
    for (usize i = 0; i < count; ++i) {
        if (pinned_[i] != 0) {
            anim_weight_[i] = 1.0f;
        }
    }

    position_ = rest_;
    previous_ = rest_;
    velocity_.resize(count);
    goal_ = rest_;
    have_goal_ = true;

    // Rest normals exist before the first solve so wind and degenerate fallbacks
    // always have a defined direction.
    rest_normal_.resize(count);
    normal_.resize(count);
    compute_normals();
    rest_normal_ = normal_;

    stats_ = ClothStats{};
    build_constraints();
    build_tethers();

    contact_.resize(count);
    contact_normal_.resize(count);
    stats_.vertices = static_cast<u32>(count);
    stats_.pinned_vertices = pinned_count_;
    stats_.max_stretch = 1.0f;
    sleeping_ = false;
    sleep_counter_ = 0;
    steps_since_wake_ = 1;
    return true;
}

void Cloth::sanitize_params() {
    params_.substeps = std::clamp(params_.substeps, 1u, 16u);
    params_.iterations = std::clamp(params_.iterations, 1u, 32u);
    params_.max_stretch = std::max(params_.max_stretch, 1.0f);
    params_.thickness = std::max(params_.thickness, 0.0f);
    params_.friction = std::clamp(params_.friction, 0.0f, 1.0f);
    params_.teleport_threshold = std::max(params_.teleport_threshold, 0.01f);
    params_.max_speed = std::max(params_.max_speed, 1.0f);
    params_.max_acceleration = std::max(params_.max_acceleration, 1.0f);
    params_.sleep_speed = std::max(params_.sleep_speed, 0.0f);
}

void Cloth::set_params(const ClothParams& params) {
    const bool changed = !same_params(params, params_);
    const bool lra_changed = params.enable_lra != params_.enable_lra ||
                             params.tether_scale != params_.tether_scale;
    params_ = params;
    sanitize_params();
    if (changed) {
        // Constraint records cache their compliance and the tether arrays cache distances at
        // build time. Refresh both so a live material edit is not silently ignored.
        for (Constraint& constraint : constraints_) {
            constraint.compliance = constraint.kind == ConstraintKind::Edge
                                        ? params_.edge_compliance
                                        : params_.shear_compliance;
        }
        for (BendConstraint& bend : bends_) {
            bend.compliance = params_.bend_compliance;
        }
        if (lra_changed) {
            build_tethers();
        }
        wake();
    }
}

void Cloth::set_colliders(std::span<const Collider> colliders) {
    bool changed = colliders.size() != colliders_.size();
    if (!changed) {
        for (usize i = 0; i < colliders.size(); ++i) {
            const Collider& a = colliders[i];
            const Collider& b = colliders_[i];
            if (a.kind != b.kind || a.enabled != b.enabled || a.radius != b.radius ||
                a.offset != b.offset || length_squared(a.a - b.a) > 0.0f ||
                length_squared(a.b - b.b) > 0.0f ||
                length_squared(a.normal - b.normal) > 0.0f) {
                changed = true;
                break;
            }
        }
    }
    if (changed) {
        colliders_.clear();
        for (const Collider& collider : colliders) {
            if (collider.enabled && (collider.kind == ColliderKind::Plane || collider.radius > 0.0f)) {
                colliders_.push_back(collider);
            }
        }
        wake();
    }
}

void Cloth::set_goal(std::span<const Mat4> skinning_matrices, bool teleport) {
    if (!valid()) {
        return;
    }
    if (skinning_matrices.empty()) {
        // A missing palette keeps the previous goal, but the request itself means the caller
        // expects motion; never leave a settled cape asleep after an explicit goal update.
        wake();
        return;
    }
    compute_goal_from_matrices(skinning_matrices, teleport);
}

void Cloth::compute_goal_from_matrices(std::span<const Mat4> skinning_matrices, bool teleport) {
    Array<Vec3>& next = goal_scratch_;
    next.resize(goal_.size());
    bool failed = false;
    for (usize i = 0; i < rest_.size(); ++i) {
        Vec3 accumulated{};
        f32 total = 0.0f;
        for (usize k = 0; k < 4; ++k) {
            const f32 weight = skin_[i].weight[k];
            if (weight <= 0.0f) {
                continue;
            }
            const u32 joint = skin_[i].joint[k];
            if (static_cast<usize>(joint) >= skinning_matrices.size()) {
                continue;
            }
            accumulated += skinning_matrices[joint].transform_point(rest_[i]) * weight;
            total += weight;
        }
        if (total > 0.0f) {
            next[i] = accumulated / total;
        } else {
            next[i] = rest_[i];
        }
        if (!finite(next[i])) {
            failed = true;
            break;
        }
    }
    if (failed) {
        WHALE_LOG_WARN("cloth", "skinning palette produced a non-finite goal; keeping the previous goal");
        wake();
        return;
    }
    set_goal_positions(next, teleport);
}

void Cloth::set_goal_positions(std::span<const Vec3> positions, bool teleport) {
    if (!valid() || positions.size() != position_.size()) {
        return;
    }
    f32 maximum_displacement = 0.0f;
    if (have_goal_) {
        for (usize i = 0; i < positions.size(); ++i) {
            if (!finite(positions[i])) {
                WHALE_LOG_WARN("cloth", "rejecting a non-finite goal position");
                return;
            }
            maximum_displacement = std::max(maximum_displacement, length(positions[i] - goal_[i]));
        }
    }
    for (usize i = 0; i < positions.size(); ++i) {
        goal_[i] = positions[i];
    }
    have_goal_ = true;

    if (teleport || maximum_displacement > params_.teleport_threshold) {
        reset_to_goal();
    } else if (maximum_displacement > kTeleportEpsilon) {
        wake();
    }
}

void Cloth::adopt_state(std::span<const Vec3> positions, std::span<const Vec3> velocities,
                        f32 step_ms) {
    if (!valid() || positions.size() != position_.size() || velocities.size() != velocity_.size()) {
        return;
    }
    for (usize i = 0; i < positions.size(); ++i) {
        if (!finite(positions[i]) || !finite(velocities[i])) {
            return;
        }
    }
    // Adopted motion is external progress: never keep the settled sleep state
    // from the CPU solver or the next step would discard it.
    wake();
    for (usize i = 0; i < positions.size(); ++i) {
        position_[i] = positions[i];
        previous_[i] = positions[i];
        velocity_[i] = velocities[i];
        if (i < contact_.size()) {
            contact_[i] = 0;
        }
    }
    compute_normals();
    ++steps_since_wake_;
    update_stats(step_ms);
}

void Cloth::step(f32 dt) {
    if (!valid()) {
        return;
    }
    if (!(dt > 0.0f) || !std::isfinite(dt)) {
        stats_.sub_steps_used = 0;
        stats_.step_ms = 0.0f;
        return;
    }
    dt = std::min(dt, 1.0f / 30.0f);
    if (sleeping_) {
        stats_.sleeping = true;
        stats_.sub_steps_used = 0;
        stats_.step_ms = 0.0f;
        return;
    }

    const auto start = std::chrono::steady_clock::now();
    const u32 substeps = std::clamp(params_.substeps, 1u, 16u);
    const f32 substep_dt = dt / static_cast<f32>(substeps);
    ++steps_since_wake_;
    for (u32 substep = 0; substep < substeps; ++substep) {
        solve_substep(substep_dt);
    }
    compute_normals();
    validate_state();

    const auto end = std::chrono::steady_clock::now();
    const f32 elapsed_ms =
        static_cast<f32>(std::chrono::duration<double, std::milli>(end - start).count());
    update_stats(elapsed_ms);
}

void Cloth::solve_substep(f32 dt) {
    compute_normals();

    for (usize i = 0; i < position_.size(); ++i) {
        if (pinned_[i] != 0) {
            position_[i] = goal_[i];
            previous_[i] = goal_[i];
            velocity_[i] = Vec3{};
        }
    }

    const bool has_wind = length_squared(params_.wind) > 0.0f;
    const Vec3 wind_direction =
        has_wind ? params_.wind / std::sqrt(length_squared(params_.wind)) : Vec3{};
    for (usize i = 0; i < position_.size(); ++i) {
        if (pinned_[i] != 0) {
            continue;
        }
        previous_[i] = position_[i];

        Vec3 acceleration = params_.gravity;
        const Vec3 relative = params_.wind - velocity_[i];
        f32 projected = 1.0f;
        if (has_wind) {
            projected = std::fabs(dot(normal_[i], wind_direction));
        }
        acceleration += relative * (params_.wind_drag * projected + params_.air_drag);
        const f32 acceleration_length = length(acceleration);
        if (acceleration_length > params_.max_acceleration) {
            acceleration *= params_.max_acceleration / acceleration_length;
        }

        velocity_[i] += acceleration * dt;
        velocity_[i] *= 1.0f / (1.0f + params_.damping * dt);
        const f32 speed = length(velocity_[i]);
        if (speed > params_.max_speed) {
            velocity_[i] *= params_.max_speed / speed;
        }
        position_[i] += velocity_[i] * dt;
    }

    for (Constraint& constraint : constraints_) {
        constraint.lambda = 0.0f;
    }
    for (BendConstraint& bend : bends_) {
        bend.lambda = 0.0f;
    }
    for (u8& flag : contact_) {
        flag = 0;
    }

    for (u32 iteration = 0; iteration < params_.iterations; ++iteration) {
        for (Constraint& constraint : constraints_) {
            if (constraint.kind == ConstraintKind::Edge) {
                solve_distance(constraint, dt);
            }
        }
        for (Constraint& constraint : constraints_) {
            if (constraint.kind == ConstraintKind::Shear) {
                solve_distance(constraint, dt);
            }
        }
        for (BendConstraint& bend : bends_) {
            solve_bend(bend, dt);
        }
        apply_collisions();
    }

    // Long-range attachment and the animation blend are projections, not stiff springs: applying
    // them once per substep after the iterative solve costs 1/iterations of the per-iteration
    // passes while keeping the same end-of-substep guarantees. The animation blend is scaled by the
    // iteration count so its total pull per substep is unchanged.
    apply_tethers();
    apply_animation_drive(dt * static_cast<f32>(params_.iterations));
    clamp_stretch();
    apply_collisions();
    update_velocities(dt);
}

void Cloth::solve_distance_pair(u32 a, u32 b, f32 rest_length, f32 compliance, f32& lambda,
                               f32 dt) {
    Vec3& x0 = position_[a];
    Vec3& x1 = position_[b];
    const f32 w0 = pinned_[a] != 0 ? 0.0f : 1.0f;
    const f32 w1 = pinned_[b] != 0 ? 0.0f : 1.0f;
    if (w0 + w1 <= 0.0f) {
        return;
    }

    const Vec3 delta = x1 - x0;
    const f32 current_length = length(delta);
    if (current_length < kMinimumLength) {
        return;
    }
    const f32 alpha = compliance / (dt * dt);
    const f32 denominator = w0 + w1 + alpha;
    if (denominator <= 0.0f) {
        return;
    }
    const f32 equation = current_length - rest_length;
    const f32 delta_lambda = (-equation - alpha * lambda) / denominator;
    lambda += delta_lambda;
    const Vec3 direction = delta / current_length;
    x0 -= direction * (w0 * delta_lambda);
    x1 += direction * (w1 * delta_lambda);
}

void Cloth::solve_distance(Constraint& constraint, f32 dt) {
    if (constraint.compliance <= 0.0f) {
        // Edge constraints are inextensible in the default material. A rigid distance solve skips
        // the compliance/lambda bookkeeping for the largest constraint family in the cape.
        Vec3& x0 = position_[constraint.a];
        Vec3& x1 = position_[constraint.b];
        const f32 w0 = pinned_[constraint.a] != 0 ? 0.0f : 1.0f;
        const f32 w1 = pinned_[constraint.b] != 0 ? 0.0f : 1.0f;
        if (w0 + w1 <= 0.0f) {
            return;
        }
        const Vec3 delta = x1 - x0;
        const f32 current_length = length(delta);
        if (current_length < kMinimumLength) {
            return;
        }
        const f32 equation = current_length - constraint.rest_length;
        const f32 delta_lambda = -equation / (w0 + w1);
        const Vec3 direction = delta / current_length;
        x0 -= direction * (w0 * delta_lambda);
        x1 += direction * (w1 * delta_lambda);
        return;
    }
    solve_distance_pair(constraint.a, constraint.b, constraint.rest_length, constraint.compliance,
                        constraint.lambda, dt);
}

void Cloth::solve_bend(BendConstraint& bend, f32 dt) {
    solve_distance_pair(bend.a, bend.b, bend.rest_length, bend.compliance, bend.lambda, dt);
}

void Cloth::apply_tethers() {
    if (!params_.enable_lra || params_.tether_scale <= 0.0f ||
        tether_anchor_.size() != position_.size() ||
        tether_length_.size() != position_.size()) {
        return;
    }
    for (usize i = 0; i < position_.size(); ++i) {
        if (pinned_[i] != 0 || tether_anchor_[i] == kInvalidVertex) {
            continue;
        }
        const Vec3 anchor = position_[tether_anchor_[i]];
        Vec3 delta = position_[i] - anchor;
        const f32 maximum = tether_length_[i];
        const f32 distance_squared = length_squared(delta);
        if (distance_squared > maximum * maximum) {
            const f32 scale = maximum / std::sqrt(distance_squared);
            position_[i] = anchor + delta * scale;
        }
    }
}

void Cloth::apply_animation_drive(f32 dt) {
    for (usize i = 0; i < position_.size(); ++i) {
        if (pinned_[i] != 0 || anim_weight_[i] <= 0.0f) {
            continue;
        }
        const f32 blend = std::clamp(anim_weight_[i] * params_.anim_drive_stiffness * dt, 0.0f, 1.0f);
        position_[i] += (goal_[i] - position_[i]) * blend;
    }
}

void Cloth::apply_collisions() {
    for (usize i = 0; i < position_.size(); ++i) {
        if (pinned_[i] != 0) {
            continue;
        }
        for (const Collider& collider : colliders_) {
            Vec3 push{};
            Vec3 normal{};
            switch (collider.kind) {
            case ColliderKind::Sphere: {
                Vec3 delta = position_[i] - collider.a;
                const f32 distance = length(delta);
                const f32 minimum = collider.radius + params_.thickness;
                if (distance >= minimum) {
                    continue;
                }
                normal = distance > kMinimumLength ? delta / distance : Vec3{0.0f, 1.0f, 0.0f};
                push = normal * (minimum - distance);
                break;
            }
            case ColliderKind::Capsule: {
                Vec3 axis = collider.b - collider.a;
                const f32 axis_length_squared = length_squared(axis);
                f32 t = 0.0f;
                if (axis_length_squared > kMinimumLength) {
                    t = std::clamp(dot(position_[i] - collider.a, axis) / axis_length_squared, 0.0f, 1.0f);
                }
                const Vec3 closest = collider.a + axis * t;
                Vec3 delta = position_[i] - closest;
                const f32 distance = length(delta);
                const f32 minimum = collider.radius + params_.thickness;
                if (distance >= minimum) {
                    continue;
                }
                normal = distance > kMinimumLength ? delta / distance : Vec3{0.0f, 1.0f, 0.0f};
                push = normal * (minimum - distance);
                break;
            }
            case ColliderKind::Plane: {
                const f32 normal_length = length(collider.normal);
                if (normal_length < kMinimumLength) {
                    continue;
                }
                const Vec3 unit_normal = collider.normal / normal_length;
                const f32 signed_distance = dot(unit_normal, position_[i]) - collider.offset;
                const f32 minimum = params_.thickness;
                if (signed_distance >= minimum) {
                    continue;
                }
                normal = unit_normal;
                push = unit_normal * (minimum - signed_distance);
                break;
            }
            }
            position_[i] += push;
            contact_[i] = 1;
            contact_normal_[i] = normal;
        }
    }
}

void Cloth::clamp_stretch() {
    // One sequential pass can re-stretch an earlier constraint when a later correction moves a
    // shared vertex. A short fixed-point loop is cheap and keeps the post-step bound honest under
    // strong wind; four passes converge on the cape in practice.
    constexpr u32 kClampPasses = 4;
    for (u32 pass = 0; pass < kClampPasses; ++pass) {
        bool corrected = false;
        for (Constraint& constraint : constraints_) {
            const f32 w0 = pinned_[constraint.a] != 0 ? 0.0f : 1.0f;
            const f32 w1 = pinned_[constraint.b] != 0 ? 0.0f : 1.0f;
            const f32 total = w0 + w1;
            if (total <= 0.0f || constraint.rest_length <= kMinimumLength) {
                continue;
            }
            Vec3& x0 = position_[constraint.a];
            Vec3& x1 = position_[constraint.b];
            const Vec3 delta = x1 - x0;
            const f32 current_length = length(delta);
            if (current_length <= kMinimumLength) {
                continue;
            }
            const f32 maximum = constraint.rest_length * params_.max_stretch;
            if (current_length <= maximum) {
                continue;
            }
            const Vec3 direction = delta / current_length;
            const f32 overlap = current_length - maximum;
            x0 += direction * (overlap * w0 / total);
            x1 -= direction * (overlap * w1 / total);
            corrected = true;
        }
        if (!corrected) {
            break;
        }
    }
}

void Cloth::update_velocities(f32 dt) {
    for (usize i = 0; i < position_.size(); ++i) {
        if (pinned_[i] != 0) {
            velocity_[i] = Vec3{};
            continue;
        }
        velocity_[i] = (position_[i] - previous_[i]) / dt;
        const f32 speed = length(velocity_[i]);
        if (speed > params_.max_speed) {
            velocity_[i] *= params_.max_speed / speed;
        }
        if (contact_[i] != 0) {
            const Vec3 normal = normalize(contact_normal_[i]);
            const f32 normal_speed = dot(velocity_[i], normal);
            if (normal_speed < 0.0f) {
                velocity_[i] -= normal * normal_speed;
            }
            Vec3 tangential = velocity_[i] - normal * dot(velocity_[i], normal);
            velocity_[i] -= tangential * params_.friction;
        }
    }
}

void Cloth::wake() {
    sleeping_ = false;
    sleep_counter_ = 0;
    steps_since_wake_ = 0;
    stats_.sleeping = false;
}

void Cloth::sleep() {
    sleeping_ = true;
    sleep_counter_ = params_.sleep_frames;
    for (Vec3& velocity : velocity_) {
        velocity = Vec3{};
    }
    stats_.sleeping = true;
}

void Cloth::reset() {
    reset_to_goal();
}

void Cloth::reset_to_goal() {
    if (goal_.size() != position_.size()) {
        return;
    }
    for (usize i = 0; i < position_.size(); ++i) {
        position_[i] = goal_[i];
        previous_[i] = goal_[i];
        velocity_[i] = Vec3{};
        if (i < contact_.size()) {
            contact_[i] = 0;
        }
    }
    ++reset_count_;
    stats_.resets = reset_count_;
    wake();
}

void Cloth::compute_normals() {
    const usize count = position_.size();
    if (count == 0) {
        return;
    }
    normal_.resize(count);
    for (Vec3& value : normal_) {
        value = Vec3{};
    }
    for (usize triangle = 0; triangle + 2 < indices_.size(); triangle += 3) {
        const u32 i0 = indices_[triangle];
        const u32 i1 = indices_[triangle + 1];
        const u32 i2 = indices_[triangle + 2];
        const Vec3 a = position_[i0];
        const Vec3 b = position_[i1];
        const Vec3 c = position_[i2];
        const Vec3 face_normal = cross(b - a, c - a);
        normal_[i0] += face_normal;
        normal_[i1] += face_normal;
        normal_[i2] += face_normal;
    }
    for (usize i = 0; i < count; ++i) {
        const f32 squared = length_squared(normal_[i]);
        if (squared > 1.0e-16f) {
            normal_[i] /= std::sqrt(squared);
        } else if (rest_normal_.size() == count) {
            normal_[i] = rest_normal_[i];
        } else {
            normal_[i] = Vec3{0.0f, 1.0f, 0.0f};
        }
    }
}

void Cloth::build_constraints() {
    constraints_.clear();
    bends_.clear();

    Array<EdgeRef> references;
    references.reserve(indices_.size());

    for (usize triangle = 0; triangle + 2 < indices_.size(); triangle += 3) {
        const u32 index[3] = {indices_[triangle], indices_[triangle + 1], indices_[triangle + 2]};
        if (index[0] == index[1] || index[0] == index[2] || index[1] == index[2]) {
            continue;
        }
        const Vec3 a = rest_[index[0]];
        const Vec3 b = rest_[index[1]];
        const Vec3 c = rest_[index[2]];
        if (length_squared(cross(b - a, c - a)) < 1.0e-16f) {
            continue;
        }
        for (u32 corner = 0; corner < 3; ++corner) {
            const u32 first = index[corner];
            const u32 second = index[(corner + 1) % 3];
            const u32 opposite = index[(corner + 2) % 3];
            references.push_back(
                EdgeRef{edge_key(first, second), std::min(first, second), std::max(first, second), opposite});
        }
    }

    std::sort(references.begin(), references.end(), EdgeLess{});

    usize begin = 0;
    while (begin < references.size()) {
        usize end = begin + 1;
        while (end < references.size() && references[end].key == references[begin].key) {
            ++end;
        }
        const EdgeRef& first = references[begin];
        const f32 edge_length = distance(rest_[first.a], rest_[first.b]);
        if (edge_length > kMinimumLength) {
            constraints_.push_back({first.a, first.b, edge_length, params_.edge_compliance,
                                    ConstraintKind::Edge, 0.0f});
        }
        if (end - begin == 2 && references[begin].opposite != references[begin + 1].opposite) {
            const u32 c = references[begin].opposite;
            const u32 d = references[begin + 1].opposite;
            const f32 shear_length = distance(rest_[c], rest_[d]);
            // Every interior edge is shared by two triangles, but only the longer diagonal of the
            // four vertices is a quad diagonal. Side-sharing triangle pairs form an elongated
            // cross-quad quadrilateral; adding their opposite pair too would nearly triple the
            // shear count on a regular grid without adding stiffness.
            if (shear_length > kMinimumLength && edge_length >= shear_length * 0.999f) {
                constraints_.push_back({c, d, shear_length, params_.shear_compliance,
                                        ConstraintKind::Shear, 0.0f});
            }
        }
        begin = end;
    }

    // Cross-edge bending springs. Every two-edge path v-u-w is a candidate; a
    // pair already held by an edge or shear constraint is skipped, so on the cape
    // grid this resolves to the straight two-row and two-column connections that
    // resist folding without duplicating the diagonal shear springs.
    Array<u64> excluded;
    excluded.reserve(constraints_.size());
    for (const Constraint& constraint : constraints_) {
        excluded.push_back(edge_key(constraint.a, constraint.b));
    }
    std::sort(excluded.begin(), excluded.end());

    build_edge_adjacency();
    Array<u64> bend_keys;
    for (usize vertex = 0; vertex < rest_.size(); ++vertex) {
        for (u32 slot = adjacency_offsets_[vertex]; slot < adjacency_offsets_[vertex + 1];
             ++slot) {
            const u32 middle = adjacency_[slot];
            for (u32 inner = adjacency_offsets_[middle]; inner < adjacency_offsets_[middle + 1];
                 ++inner) {
                const u32 other = adjacency_[inner];
                if (other <= vertex) {
                    continue;
                }
                const u64 key = edge_key(static_cast<u32>(vertex), other);
                if (std::binary_search(excluded.begin(), excluded.end(), key)) {
                    continue;
                }
                // Only straight two-edge chains become bend springs. A turned path is either a
                // triangle closing edge or a quad diagonal, already covered by the edge/shear
                // families; adding it again would double-count that direction.
                const Vec3 first_edge = rest_[middle] - rest_[vertex];
                const Vec3 second_edge = rest_[other] - rest_[middle];
                const f32 first_length = length(first_edge);
                const f32 second_length = length(second_edge);
                if (first_length <= kMinimumLength || second_length <= kMinimumLength) {
                    continue;
                }
                if (dot(first_edge, second_edge) < 0.95f * first_length * second_length) {
                    continue;
                }
                bend_keys.push_back(key);
            }
        }
    }
    std::sort(bend_keys.begin(), bend_keys.end());
    for (usize index = 0; index < bend_keys.size(); ++index) {
        if (index > 0 && bend_keys[index] == bend_keys[index - 1]) {
            continue;
        }
        const u32 a = static_cast<u32>(bend_keys[index] >> 32u);
        const u32 b = static_cast<u32>(bend_keys[index] & 0xFFFFFFFFu);
        const f32 rest_length = distance(rest_[a], rest_[b]);
        if (rest_length > kMinimumLength) {
            bends_.push_back({a, b, rest_length, params_.bend_compliance, 0.0f});
        }
    }

    stats_.edge_constraints = 0;
    stats_.shear_constraints = 0;
    for (const Constraint& constraint : constraints_) {
        if (constraint.kind == ConstraintKind::Edge) {
            ++stats_.edge_constraints;
        } else {
            ++stats_.shear_constraints;
        }
    }
    stats_.bend_constraints = static_cast<u32>(bends_.size());
}

void Cloth::build_edge_adjacency() {
    adjacency_offsets_.clear();
    adjacency_.clear();

    const usize count = rest_.size();
    adjacency_offsets_.resize(count + 1);
    for (u32& offset : adjacency_offsets_) {
        offset = 0;
    }
    u32 edge_count = 0;
    for (const Constraint& constraint : constraints_) {
        if (constraint.kind != ConstraintKind::Edge) {
            continue;
        }
        ++adjacency_offsets_[constraint.a + 1];
        ++adjacency_offsets_[constraint.b + 1];
        ++edge_count;
    }
    for (usize i = 1; i < adjacency_offsets_.size(); ++i) {
        adjacency_offsets_[i] += adjacency_offsets_[i - 1];
    }
    adjacency_.resize(static_cast<usize>(edge_count) * 2);
    Array<u32> cursor = adjacency_offsets_;
    for (const Constraint& constraint : constraints_) {
        if (constraint.kind != ConstraintKind::Edge) {
            continue;
        }
        adjacency_[cursor[constraint.a]++] = constraint.b;
        adjacency_[cursor[constraint.b]++] = constraint.a;
    }
}

void Cloth::build_tethers() {
    tether_anchor_.clear();
    tether_length_.clear();
    if (!params_.enable_lra || params_.tether_scale <= 0.0f || pinned_count_ == 0) {
        return;
    }

    const usize count = rest_.size();
    if (adjacency_offsets_.size() != count + 1) {
        build_edge_adjacency();
    }

    tether_anchor_.resize(count);
    for (u32& anchor : tether_anchor_) {
        anchor = kInvalidVertex;
    }
    Array<u32> queue;
    queue.reserve(pinned_count_);
    for (usize i = 0; i < count; ++i) {
        if (pinned_[i] != 0) {
            tether_anchor_[i] = static_cast<u32>(i);
            queue.push_back(static_cast<u32>(i));
        }
    }
    usize head = 0;
    while (head < queue.size()) {
        const u32 vertex = queue[head++];
        const u32 anchor = tether_anchor_[vertex];
        for (u32 slot = adjacency_offsets_[vertex]; slot < adjacency_offsets_[vertex + 1]; ++slot) {
            const u32 neighbor = adjacency_[slot];
            if (tether_anchor_[neighbor] == kInvalidVertex) {
                tether_anchor_[neighbor] = anchor;
                queue.push_back(neighbor);
            }
        }
    }

    tether_length_.resize(count);
    for (usize i = 0; i < count; ++i) {
        f32 maximum = 0.0f;
        if (pinned_[i] == 0 && tether_anchor_[i] != kInvalidVertex) {
            maximum = distance(rest_[i], rest_[tether_anchor_[i]]) * params_.tether_scale;
        }
        tether_length_[i] = std::max(maximum, 1.0e-4f);
    }
}

void Cloth::validate_state() {
    f32 worst_stretch = 1.0f;
    bool bad = false;
    for (usize i = 0; i < position_.size(); ++i) {
        if (!finite(position_[i]) || !finite(velocity_[i])) {
            bad = true;
            break;
        }
    }
    if (!bad) {
        for (const Constraint& constraint : constraints_) {
            if (constraint.rest_length <= kMinimumLength || (pinned_[constraint.a] != 0 &&
                                                             pinned_[constraint.b] != 0)) {
                continue;
            }
            const f32 current = distance(position_[constraint.a], position_[constraint.b]);
            worst_stretch = std::max(worst_stretch, current / constraint.rest_length);
        }
    }
    // A cloth that starts inside a collider can legitimately exceed the normal stretch bound while
    // the push-out propagates across the mesh. Only a runaway state (or a non-finite one) resets.
    if (bad || worst_stretch > std::max(8.0f, params_.max_stretch * 4.0f)) {
        WHALE_LOG_WARN("cloth", "state guard tripped (finite={}, stretch={:.3f}); resetting to the goal",
                     !bad, static_cast<f64>(worst_stretch));
        reset_to_goal();
    }
}

void Cloth::update_stats(f32 step_ms) {
    stats_.step_ms = step_ms;
    stats_.vertices = static_cast<u32>(position_.size());
    stats_.pinned_vertices = pinned_count_;
    stats_.sub_steps_used = params_.substeps;
    stats_.iterations_used = params_.iterations;
    stats_.max_stretch = 1.0f;
    stats_.max_speed = 0.0f;

    for (const Constraint& constraint : constraints_) {
        if (constraint.rest_length <= kMinimumLength || (pinned_[constraint.a] != 0 &&
                                                         pinned_[constraint.b] != 0)) {
            continue;
        }
        const f32 current = distance(position_[constraint.a], position_[constraint.b]);
        stats_.max_stretch = std::max(stats_.max_stretch, current / constraint.rest_length);
    }
    for (usize i = 0; i < velocity_.size(); ++i) {
        if (pinned_[i] == 0) {
            stats_.max_speed = std::max(stats_.max_speed, length(velocity_[i]));
        }
    }
    stats_.resets = reset_count_;

    const bool calm = stats_.max_speed < params_.sleep_speed;
    if (calm && steps_since_wake_ > 1) {
        ++sleep_counter_;
    } else {
        sleep_counter_ = 0;
    }
    if (!sleeping_ && sleep_counter_ >= params_.sleep_frames) {
        sleeping_ = true;
        for (Vec3& velocity : velocity_) {
            velocity = Vec3{};
        }
        stats_.max_speed = 0.0f;
    }
    stats_.sleeping = sleeping_;
}

u64 Cloth::state_hash() const noexcept {
    u64 hash = 1469598103934665603ull;
    const auto mix = [&hash](const Vec3& value) {
        for (f32 component : {value.x, value.y, value.z}) {
            const u32 bits = std::bit_cast<u32>(component);
            for (u32 shift = 0; shift < 32; shift += 8) {
                hash ^= static_cast<u64>((bits >> shift) & 0xFFu);
                hash *= 1099511628211ull;
            }
        }
    };
    for (const Vec3& value : position_) {
        mix(value);
    }
    for (const Vec3& value : velocity_) {
        mix(value);
    }
    return hash;
}

} // namespace whale::cloth
