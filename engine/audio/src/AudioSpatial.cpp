#include "whale/audio/AudioSpatial.h"

#include <algorithm>
#include <cmath>

namespace whale {
namespace {

[[nodiscard]] bool finite_vec(const Vec3& value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] Vec3 sanitize_vec(const Vec3& value) noexcept {
    return finite_vec(value) ? value : Vec3{};
}

[[nodiscard]] f32 clamp_finite(f32 value, f32 low, f32 high) noexcept {
    if (!std::isfinite(value)) {
        return low > 0.0f ? low : 0.0f;
    }
    return std::clamp(value, low, high);
}

[[nodiscard]] f32 one_pole_coefficient(f32 seconds, f32 dt) noexcept {
    if (!(seconds > 0.0f) || !(dt > 0.0f)) {
        return 1.0f;
    }
    return 1.0f - std::exp(-dt / seconds);
}

// Upper bound for a traversal length, in meters. It keeps the optical depth
// finite when a caller places a source absurdly far away.
constexpr f32 kMaxTraversalMeters = 1.0e6f;
// Upper bound for the aggregated optical depth, in dB of high-frequency loss.
constexpr f32 kMaxOpticalDepthDb = 1.0e6f;

} // namespace

void AudioSpatialSource::set_config(const AudioSpatialConfig& config) noexcept {
    config_ = config;
    config_.ref_distance = clamp_finite(config_.ref_distance, 0.0f, 100000.0f);
    config_.max_distance = clamp_finite(config_.max_distance, 0.0f, 1000000.0f);
    config_.rolloff = clamp_finite(config_.rolloff, 0.0f, 100.0f);
    config_.air_absorption_distance = clamp_finite(config_.air_absorption_distance, 1.0f, 1000000.0f);
    config_.air_absorption_min_hz = clamp_finite(config_.air_absorption_min_hz, 20.0f, 20000.0f);
    config_.occlusion_attack_seconds = clamp_finite(config_.occlusion_attack_seconds, 0.0f, 10.0f);
    config_.occlusion_release_seconds = clamp_finite(config_.occlusion_release_seconds, 0.0f, 10.0f);
    config_.occlusion_gain_db = clamp_finite(config_.occlusion_gain_db, -96.0f, 24.0f);
    config_.occlusion_depth_reference_db =
        clamp_finite(config_.occlusion_depth_reference_db, 0.001f, 1000.0f);
    config_.occlusion_min_cutoff_hz = clamp_finite(config_.occlusion_min_cutoff_hz, 20.0f, 20000.0f);
    config_.occlusion_level_attack_seconds =
        clamp_finite(config_.occlusion_level_attack_seconds, 0.0f, 10.0f);
    config_.occlusion_level_release_seconds =
        clamp_finite(config_.occlusion_level_release_seconds, 0.0f, 10.0f);
    const u32 curve = static_cast<u32>(config_.curve);
    if (curve > static_cast<u32>(AudioAttenuationCurve::Custom)) {
        config_.curve = AudioAttenuationCurve::Inverse;
    }
}

void AudioSpatialSource::set_listener(const AudioListener& listener) noexcept {
    listener_ = listener;
    listener_.position = sanitize_vec(listener_.position);
    listener_.velocity = sanitize_vec(listener_.velocity);
    if (!finite_vec(listener_.forward) || length_squared(listener_.forward) <= 1.0e-12f) {
        listener_.forward = Vec3{0.0f, 0.0f, -1.0f};
    }
    if (!finite_vec(listener_.up) || length_squared(listener_.up) <= 1.0e-12f) {
        listener_.up = Vec3{0.0f, 1.0f, 0.0f};
    }
}

void AudioSpatialSource::set_position(const Vec3& position) noexcept {
    position_ = sanitize_vec(position);
}

void AudioSpatialSource::set_velocity(const Vec3& velocity) noexcept {
    velocity_ = sanitize_vec(velocity);
}

void AudioSpatialSource::set_occluders(const AudioOccluder* occluders, u32 count) noexcept {
    occluder_count_ = 0;
    if (occluders == nullptr) {
        return;
    }
    for (u32 index = 0; index < count && occluder_count_ < kAudioMaxOccluders; ++index) {
        AudioOccluder copy = occluders[index];
        if (!copy.enabled || !finite_vec(copy.center) || !finite_vec(copy.half_extents)) {
            continue;
        }
        copy.radius = clamp_finite(copy.radius, 0.0f, 1000000.0f);
        copy.half_extents.x = clamp_finite(copy.half_extents.x, 0.0f, 1000000.0f);
        copy.half_extents.y = clamp_finite(copy.half_extents.y, 0.0f, 1000000.0f);
        copy.half_extents.z = clamp_finite(copy.half_extents.z, 0.0f, 1000000.0f);
        if (static_cast<u32>(copy.material) > static_cast<u32>(AudioOccluderMaterial::Metal)) {
            copy.material = AudioOccluderMaterial::Generic;
        }
        // A negative or non-finite override selects the material preset.
        if (!std::isfinite(copy.attenuation_db_per_meter) || copy.attenuation_db_per_meter < 0.0f) {
            copy.attenuation_db_per_meter = -1.0f;
        } else {
            copy.attenuation_db_per_meter = std::min(copy.attenuation_db_per_meter, 1000.0f);
        }
        // The broadband override follows the same rule as the high-frequency
        // one: negative means "use the preset".
        if (!std::isfinite(copy.level_loss_db_per_meter) || copy.level_loss_db_per_meter < 0.0f) {
            copy.level_loss_db_per_meter = -1.0f;
        } else {
            copy.level_loss_db_per_meter = std::min(copy.level_loss_db_per_meter, 1000.0f);
        }
        occluders_[occluder_count_++] = copy;
    }
}

bool AudioSpatialSource::segment_hits_sphere(const Vec3& a, const Vec3& b, const Vec3& center,
                                             f32 radius) noexcept {
    if (!finite_vec(a) || !finite_vec(b) || !finite_vec(center) || !std::isfinite(radius) || radius < 0.0f) {
        return false;
    }
    const Vec3 direction = b - a;
    const f32 length_squared_direction = length_squared(direction);
    if (length_squared_direction <= 1.0e-12f) {
        return distance(a, center) <= radius;
    }
    const Vec3 offset = a - center;
    const f32 b_term = dot(offset, direction);
    const f32 c_term = dot(offset, offset) - radius * radius;
    if (c_term <= 0.0f) {
        return true; // segment starts inside the sphere
    }
    if (b_term > 0.0f) {
        return false; // sphere is behind the segment start
    }
    const f32 discriminant = b_term * b_term - length_squared_direction * c_term;
    if (discriminant < 0.0f) {
        return false;
    }
    const f32 root = std::sqrt(discriminant);
    const f32 near_t = (-b_term - root) / length_squared_direction;
    return near_t >= 0.0f && near_t <= 1.0f;
}

bool AudioSpatialSource::segment_hits_box(const Vec3& a, const Vec3& b, const Vec3& center,
                                          const Vec3& half_extents) noexcept {
    if (!finite_vec(a) || !finite_vec(b) || !finite_vec(center) || !finite_vec(half_extents)) {
        return false;
    }
    const Vec3 extents = {std::max(0.0f, half_extents.x), std::max(0.0f, half_extents.y),
                          std::max(0.0f, half_extents.z)};
    const Vec3 minimum = center - extents;
    const Vec3 maximum = center + extents;
    const f32 origin[3] = {a.x, a.y, a.z};
    const f32 delta[3] = {b.x - a.x, b.y - a.y, b.z - a.z};
    const f32 low[3] = {minimum.x, minimum.y, minimum.z};
    const f32 high[3] = {maximum.x, maximum.y, maximum.z};

    f32 t_enter = 0.0f;
    f32 t_exit = 1.0f;
    for (u32 axis = 0; axis < 3; ++axis) {
        if (std::fabs(delta[axis]) <= 1.0e-12f) {
            if (origin[axis] < low[axis] || origin[axis] > high[axis]) {
                return false;
            }
            continue;
        }
        const f32 inverse = 1.0f / delta[axis];
        f32 t0 = (low[axis] - origin[axis]) * inverse;
        f32 t1 = (high[axis] - origin[axis]) * inverse;
        if (t0 > t1) {
            std::swap(t0, t1);
        }
        t_enter = std::max(t_enter, t0);
        t_exit = std::min(t_exit, t1);
        if (t_enter > t_exit) {
            return false;
        }
    }
    return t_exit >= 0.0f && t_enter <= 1.0f;
}

namespace {

// The enum is contiguous (Generic = 0 .. Metal = 5). Keep the override table in
// lockstep with it; an out-of-range preset is handled before indexing.
constexpr u32 kOccluderMaterialCount = static_cast<u32>(AudioOccluderMaterial::Metal) + 1u;

struct MaterialOverride {
    AudioOccluderMaterialInfo info{};
    bool set = false;
};

[[nodiscard]] MaterialOverride* material_overrides() noexcept {
    static MaterialOverride table[kOccluderMaterialCount];
    return table;
}

[[nodiscard]] bool valid_material_index(AudioOccluderMaterial material, u32& index) noexcept {
    index = static_cast<u32>(material);
    return index < kOccluderMaterialCount;
}

} // namespace

bool AudioSpatialSource::set_occluder_material_info(AudioOccluderMaterial material,
                                                    AudioOccluderMaterialInfo info) noexcept {
    u32 index = 0;
    if (!valid_material_index(material, index)) {
        return false;
    }
    if (!std::isfinite(info.hf_loss_db_per_meter) || !std::isfinite(info.level_loss_db_per_meter) ||
        info.hf_loss_db_per_meter < 0.0f || info.level_loss_db_per_meter < 0.0f) {
        return false;
    }
    material_overrides()[index] = MaterialOverride{info, true};
    return true;
}

bool AudioSpatialSource::occluder_material_overridden(AudioOccluderMaterial material) noexcept {
    u32 index = 0;
    return valid_material_index(material, index) && material_overrides()[index].set;
}

void AudioSpatialSource::reset_occluder_material_overrides() noexcept {
    MaterialOverride* table = material_overrides();
    for (u32 index = 0; index < kOccluderMaterialCount; ++index) {
        table[index] = MaterialOverride{};
    }
}

AudioOccluderMaterialInfo
AudioSpatialSource::occluder_material_info(AudioOccluderMaterial material) noexcept {
    u32 index = 0;
    if (valid_material_index(material, index) && material_overrides()[index].set) {
        return material_overrides()[index].info;
    }
    switch (material) {
    case AudioOccluderMaterial::Fabric:
        return {4.0f, 1.0f};
    case AudioOccluderMaterial::Wood:
        return {9.0f, 4.0f};
    case AudioOccluderMaterial::Concrete:
        return {14.0f, 7.0f};
    case AudioOccluderMaterial::Glass:
        return {5.0f, 2.0f};
    case AudioOccluderMaterial::Metal:
        return {24.0f, 12.0f};
    case AudioOccluderMaterial::Generic:
    default:
        return {6.0f, 2.0f};
    }
}

f32 AudioSpatialSource::segment_thickness_sphere(const Vec3& a, const Vec3& b, const Vec3& center,
                                                 f32 radius) noexcept {
    if (!finite_vec(a) || !finite_vec(b) || !finite_vec(center) || !std::isfinite(radius) || radius <= 0.0f) {
        return 0.0f;
    }
    const Vec3 direction = b - a;
    const f32 length_squared_direction = length_squared(direction);
    if (!(length_squared_direction > 1.0e-12f)) {
        return 0.0f; // a single point has no traversal depth
    }
    const f32 segment_length = std::sqrt(length_squared_direction);
    const Vec3 offset = a - center;
    const f32 b_term = dot(offset, direction);
    const f32 c_term = dot(offset, offset) - radius * radius;
    f32 t_enter = 0.0f;
    f32 t_exit = 1.0f;
    if (c_term <= 0.0f) {
        // The segment starts inside the sphere: it leaves at the far root.
        const f32 discriminant = b_term * b_term - length_squared_direction * c_term;
        if (!std::isfinite(discriminant) || discriminant < 0.0f) {
            return 0.0f;
        }
        t_exit = std::min(1.0f, (-b_term + std::sqrt(discriminant)) / length_squared_direction);
    } else {
        const f32 discriminant = b_term * b_term - length_squared_direction * c_term;
        if (!std::isfinite(discriminant) || discriminant < 0.0f) {
            return 0.0f;
        }
        const f32 root = std::sqrt(discriminant);
        const f32 near_t = (-b_term - root) / length_squared_direction;
        const f32 far_t = (-b_term + root) / length_squared_direction;
        if (!(far_t > 0.0f)) {
            return 0.0f; // the sphere is behind the segment start
        }
        t_enter = std::max(0.0f, near_t);
        t_exit = std::min(1.0f, far_t);
    }
    if (!(t_exit > t_enter)) {
        return 0.0f; // a grazing contact has no measurable thickness
    }
    const f32 thickness = (t_exit - t_enter) * segment_length;
    return clamp_finite(thickness, 0.0f, kMaxTraversalMeters);
}

f32 AudioSpatialSource::segment_thickness_box(const Vec3& a, const Vec3& b, const Vec3& center,
                                              const Vec3& half_extents) noexcept {
    if (!finite_vec(a) || !finite_vec(b) || !finite_vec(center) || !finite_vec(half_extents)) {
        return 0.0f;
    }
    const Vec3 direction = b - a;
    const f32 length_squared_direction = length_squared(direction);
    if (!(length_squared_direction > 1.0e-12f)) {
        return 0.0f; // a single point has no traversal depth
    }
    const f32 segment_length = std::sqrt(length_squared_direction);
    const Vec3 extents = {std::max(0.0f, half_extents.x), std::max(0.0f, half_extents.y),
                          std::max(0.0f, half_extents.z)};
    const Vec3 minimum = center - extents;
    const Vec3 maximum = center + extents;
    const f32 origin[3] = {a.x, a.y, a.z};
    const f32 delta[3] = {direction.x, direction.y, direction.z};
    const f32 low[3] = {minimum.x, minimum.y, minimum.z};
    const f32 high[3] = {maximum.x, maximum.y, maximum.z};

    f32 t_enter = 0.0f;
    f32 t_exit = 1.0f;
    for (u32 axis = 0; axis < 3; ++axis) {
        if (std::fabs(delta[axis]) <= 1.0e-12f) {
            if (origin[axis] < low[axis] || origin[axis] > high[axis]) {
                return 0.0f;
            }
            continue;
        }
        const f32 inverse = 1.0f / delta[axis];
        f32 t0 = (low[axis] - origin[axis]) * inverse;
        f32 t1 = (high[axis] - origin[axis]) * inverse;
        if (t0 > t1) {
            std::swap(t0, t1);
        }
        t_enter = std::max(t_enter, t0);
        t_exit = std::min(t_exit, t1);
        if (t_enter > t_exit) {
            return 0.0f;
        }
    }
    if (!(t_exit > t_enter)) {
        return 0.0f; // the segment only touches a corner or an edge
    }
    const f32 thickness = (t_exit - t_enter) * segment_length;
    return clamp_finite(thickness, 0.0f, kMaxTraversalMeters);
}

bool AudioSpatialSource::segment_hits_oriented_box(const Vec3& a, const Vec3& b, const Vec3& center,
                                                   const Vec3& half_extents, const Quat& rotation) noexcept {
    if (!finite_vec(a) || !finite_vec(b) || !finite_vec(center) || !finite_vec(half_extents)) {
        return false;
    }
    const Quat inverse = rotation.conjugate();
    const Vec3 local_a = center + inverse.rotate(a - center);
    const Vec3 local_b = center + inverse.rotate(b - center);
    return segment_hits_box(local_a, local_b, center, half_extents);
}

f32 AudioSpatialSource::segment_thickness_oriented_box(const Vec3& a, const Vec3& b, const Vec3& center,
                                                       const Vec3& half_extents,
                                                       const Quat& rotation) noexcept {
    if (!finite_vec(a) || !finite_vec(b) || !finite_vec(center) || !finite_vec(half_extents)) {
        return 0.0f;
    }
    const Quat inverse = rotation.conjugate();
    const Vec3 local_a = center + inverse.rotate(a - center);
    const Vec3 local_b = center + inverse.rotate(b - center);
    return segment_thickness_box(local_a, local_b, center, half_extents);
}

AudioSpatialSource::OcclusionAccumulation
AudioSpatialSource::accumulate_occlusion(const Vec3& listener_position,
                                         const Vec3& source_position) const noexcept {
    OcclusionAccumulation result;
    for (u32 index = 0; index < occluder_count_; ++index) {
        const AudioOccluder& occluder = occluders_[index];
        f32 thickness = 0.0f;
        // The boolean helper keeps the original hit semantics (a degenerate
        // primitive still reports a hit); the thickness helper carries the
        // optical depth.
        bool hit = false;
        const bool oriented =
            occluder.rotation.x != 0.0f || occluder.rotation.y != 0.0f || occluder.rotation.z != 0.0f;
        if (occluder.shape == AudioOccluderShape::Box) {
            thickness =
                oriented ? segment_thickness_oriented_box(listener_position, source_position, occluder.center,
                                                          occluder.half_extents, occluder.rotation)
                         : segment_thickness_box(listener_position, source_position, occluder.center,
                                                 occluder.half_extents);
            hit = oriented
                          ? segment_hits_oriented_box(listener_position, source_position, occluder.center,
                                                      occluder.half_extents, occluder.rotation)
                          : segment_hits_box(listener_position, source_position, occluder.center,
                                             occluder.half_extents);
        } else {
            thickness = segment_thickness_sphere(listener_position, source_position, occluder.center,
                                                 occluder.radius);
            hit = segment_hits_sphere(listener_position, source_position, occluder.center, occluder.radius);
        }
        if (hit) {
            result.hit = true;
        }
        if (!(thickness > 0.0f)) {
            continue;
        }
        const AudioOccluderMaterialInfo info = occluder_material_info(occluder.material);
        // Each channel is per meter of traversed thickness, so both add up
        // over the stack: a light wall in front of a heavy wall attenuates
        // more than either alone. Neither channel weights the other.
        const f32 attenuation = occluder.attenuation_db_per_meter >= 0.0f ? occluder.attenuation_db_per_meter
                                                                          : info.hf_loss_db_per_meter;
        const f32 level_rate = occluder.level_loss_db_per_meter >= 0.0f ? occluder.level_loss_db_per_meter
                                                                        : info.level_loss_db_per_meter;
        const f32 depth = thickness * attenuation;
        if (std::isfinite(depth) && depth > 0.0f) {
            result.depth_db += std::min(depth, kMaxOpticalDepthDb);
        }
        const f32 level = thickness * level_rate;
        if (std::isfinite(level) && level > 0.0f) {
            result.level_loss_db += std::min(level, kMaxOpticalDepthDb);
        }
    }
    result.depth_db = clamp_finite(result.depth_db, 0.0f, kMaxOpticalDepthDb);
    result.level_loss_db = clamp_finite(result.level_loss_db, 0.0f, kMaxOpticalDepthDb);
    return result;
}

AudioSpatialState AudioSpatialSource::update(f32 delta_seconds) noexcept {
    const Vec3 listener_position = listener_.position;
    const Vec3 relative = position_ - listener_position;
    const f32 raw_distance = length(relative);
    const f32 listener_distance = std::isfinite(raw_distance) ? raw_distance : 0.0f;
    const Vec3 direction = listener_distance > 1.0e-6f ? relative / listener_distance : Vec3{};

    f32 forward_x = listener_.forward.x;
    f32 forward_y = listener_.forward.y;
    f32 forward_z = listener_.forward.z;
    const f32 forward_length =
        std::sqrt(forward_x * forward_x + forward_y * forward_y + forward_z * forward_z);
    if (forward_length > 1.0e-6f && std::isfinite(forward_length)) {
        forward_x /= forward_length;
        forward_y /= forward_length;
        forward_z /= forward_length;
    } else {
        forward_x = 0.0f;
        forward_y = 0.0f;
        forward_z = -1.0f;
    }
    const Vec3 forward = {forward_x, forward_y, forward_z};
    Vec3 right = cross(forward, listener_.up);
    const f32 right_length = length(right);
    if (right_length > 1.0e-6f && std::isfinite(right_length)) {
        right = right / right_length;
    } else {
        right = Vec3{1.0f, 0.0f, 0.0f};
    }

    const f32 azimuth = source_azimuth(forward, right, direction);
    const f32 attenuation =
        attenuation_gain_curve_data(listener_distance, config_.ref_distance, config_.max_distance,
                                    config_.rolloff, config_.curve, nullptr);

    const OcclusionAccumulation accumulation = config_.enable_occlusion
                                                   ? accumulate_occlusion(listener_position, position_)
                                                   : OcclusionAccumulation{};
    // Saturating optical-depth curve: the raw factor reaches 1 - 1/e at the
    // configured depth reference and never leaves [0, 1].
    f32 target_occlusion = 0.0f;
    if (accumulation.depth_db > 0.0f) {
        const f32 normalized_depth = accumulation.depth_db / config_.occlusion_depth_reference_db;
        target_occlusion = clamp_finite(1.0f - std::exp(-normalized_depth), 0.0f, 1.0f);
    }
    const f32 dt = clamp_finite(delta_seconds, 0.0f, 0.25f);
    if (dt > 0.0f) {
        const f32 time_constant = target_occlusion > occlusion_ ? config_.occlusion_attack_seconds
                                                                : config_.occlusion_release_seconds;
        const f32 coefficient = one_pole_coefficient(time_constant, dt);
        occlusion_ += (target_occlusion - occlusion_) * coefficient;
        occlusion_ = clamp_finite(occlusion_, 0.0f, 1.0f);

        // The broadband loss has its own one-pole. Without it the raw
        // per-frame level loss would step the gain whenever a wall appears
        // or leaves the path, which is an audible discontinuity.
        const f32 level_time_constant = accumulation.level_loss_db > level_loss_db_
                                            ? config_.occlusion_level_attack_seconds
                                            : config_.occlusion_level_release_seconds;
        const f32 level_coefficient = one_pole_coefficient(level_time_constant, dt);
        level_loss_db_ += (accumulation.level_loss_db - level_loss_db_) * level_coefficient;
        level_loss_db_ = clamp_finite(level_loss_db_, 0.0f, kMaxOpticalDepthDb);
    }
    // Corner case: an occluder list can change without an update() dt. Keep the
    // state coherent while still applying the smoothing time.
    if (occluder_count_ == 0 && dt <= 0.0f) {
        occlusion_ = 0.0f;
        level_loss_db_ = 0.0f;
    }

    f32 air_cutoff = 20000.0f;
    if (config_.enable_air_absorption && listener_distance > config_.ref_distance) {
        const f32 excess = listener_distance - config_.ref_distance;
        air_cutoff = 20000.0f * std::exp(-excess / config_.air_absorption_distance);
        air_cutoff = clamp_finite(air_cutoff, config_.air_absorption_min_hz, 20000.0f);
    }

    // The cutoff follows the smoothed factor; the gain subtracts the
    // separately smoothed broadband loss, so neither channel steps.
    const f32 occlusion_cutoff =
        clamp_finite(occlusion_cutoff_hz(occlusion_), config_.occlusion_min_cutoff_hz, 20000.0f);
    const f32 occlusion_gain_db =
        clamp_finite(config_.occlusion_gain_db * occlusion_ - level_loss_db_, -96.0f, 24.0f);
    const f32 low_pass = std::min(air_cutoff, occlusion_cutoff);
    const f32 occlusion_gain = db_to_linear(occlusion_gain_db);

    f32 left = 0.70710678f;
    f32 right_gain = 0.70710678f;
    equal_power_pan(azimuth, left, right_gain);

    const Vec3 radial = velocity_ - listener_.velocity;
    const f32 radial_velocity = dot(radial, direction);
    f32 rate = doppler_rate(radial_velocity, 1.0f);
    if (!std::isfinite(rate)) {
        rate = 1.0f;
    }

    state_.distance = listener_distance;
    state_.azimuth = azimuth;
    state_.gain = clamp_finite(attenuation * occlusion_gain, 0.0f, 4.0f);
    state_.gain_db = linear_to_db(state_.gain);
    state_.left_gain = left;
    state_.right_gain = right_gain;
    state_.air_cutoff_hz = air_cutoff;
    state_.occlusion = occlusion_;
    state_.occlusion_cutoff_hz = occlusion_cutoff;
    state_.low_pass_hz = low_pass;
    state_.occlusion_depth_db = accumulation.depth_db;
    state_.occlusion_level_loss_db = level_loss_db_;
    state_.occlusion_gain_db = occlusion_gain_db;
    state_.doppler_rate = rate;
    state_.occluded = accumulation.hit;
    return state_;
}

} // namespace whale
