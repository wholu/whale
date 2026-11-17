#include "whale/renderer/LightFunction.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer::light_function {
namespace {

constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kEpsilon = 1.0e-6f;

Vec3 safe_normalize(const Vec3& value) {
    const f32 length_squared = dot(value, value);
    if (length_squared <= kEpsilon * kEpsilon) {
        return Vec3::zero();
    }
    return value / std::sqrt(length_squared);
}

} // namespace

Record make_record(const Desc& desc) {
    Record record;
    const f32 tan_outer =
        desc.spot
            ? std::tan(std::clamp(desc.outer_cone_radians, 1.0e-3f, kPi * 0.5f - 1.0e-3f))
            : -1.0f;
    record.params = Vec4(desc.fade_distance, desc.disabled_brightness,
                         static_cast<f32>(desc.atlas_slot), tan_outer);

    Vec3 axis = safe_normalize(desc.travel_axis);
    if (dot(axis, axis) <= kEpsilon * kEpsilon) {
        axis = Vec3(0.0f, -1.0f, 0.0f);
    }
    const Vec3 reference = std::fabs(axis.y) < 0.999f ? Vec3::unit_y() : Vec3::unit_x();
    Vec3 tangent = safe_normalize(cross(reference, axis));
    if (dot(tangent, tangent) <= kEpsilon * kEpsilon) {
        tangent = safe_normalize(cross(Vec3::unit_z(), axis));
    }
    const Vec3 bitangent = cross(axis, tangent);

    Mat4 matrix = Mat4::identity();
    matrix(0, 0) = tangent.x;
    matrix(0, 1) = tangent.y;
    matrix(0, 2) = tangent.z;
    matrix(0, 3) = -dot(tangent, desc.light_position);
    matrix(1, 0) = bitangent.x;
    matrix(1, 1) = bitangent.y;
    matrix(1, 2) = bitangent.z;
    matrix(1, 3) = -dot(bitangent, desc.light_position);
    matrix(2, 0) = axis.x;
    matrix(2, 1) = axis.y;
    matrix(2, 2) = axis.z;
    matrix(2, 3) = -dot(axis, desc.light_position);
    record.world_to_light = matrix;
    return record;
}

bool project_uv(const Record& record, const Vec3& world, f32& u, f32& v) {
    const Vec4 homogeneous = record.world_to_light * Vec4(world, 1.0f);
    if (std::fabs(homogeneous.w) <= kEpsilon) {
        return false;
    }
    const f32 inverse_w = 1.0f / homogeneous.w;
    const Vec3 local{homogeneous.x * inverse_w, homogeneous.y * inverse_w,
                     homogeneous.z * inverse_w};

    if (record.params.w >= 0.0f) {
        const f32 denominator = local.z * record.params.w;
        if (std::fabs(denominator) <= kEpsilon) {
            return false;
        }
        u = local.x / denominator * 0.5f + 0.5f;
        v = local.y / denominator * 0.5f + 0.5f;
    } else {
        const Vec3 unit = safe_normalize(local);
        if (dot(unit, unit) <= kEpsilon * kEpsilon) {
            return false;
        }
        u = (std::atan2(unit.y, unit.x) + kPi) / (2.0f * kPi);
        v = std::acos(std::clamp(unit.z, -1.0f, 1.0f)) / kPi;
    }

    u -= std::floor(u);
    v -= std::floor(v);
    return true;
}

f32 fade_alpha(const Record& record, const Vec3& world, const Vec3& camera_position) {
    const f32 fade_distance = record.params.x;
    if (!(fade_distance > 0.0f)) {
        return 1.0f;
    }
    const Vec3 delta = world - camera_position;
    const f32 distance = std::sqrt(dot(delta, delta));
    return std::clamp((fade_distance - distance) / (fade_distance * 0.2f), 0.0f, 1.0f);
}

f32 evaluate(const Record& record, const AtlasImage& atlas, const Vec3& world,
             const Vec3& camera_position) {
    const i32 raw_slot = static_cast<i32>(record.params.z + 0.5f);
    if (raw_slot <= 0) {
        return 1.0f;
    }
    if (!atlas.valid() || raw_slot > static_cast<i32>(kAtlasCapacity)) {
        return 0.0f;
    }

    f32 u = 0.0f;
    f32 v = 0.0f;
    if (!project_uv(record, world, u, v)) {
        return 0.0f;
    }
    const f32 sampled = sample_atlas(atlas, static_cast<u32>(raw_slot), u, v);
    const f32 alpha = fade_alpha(record, world, camera_position);
    return record.params.y + (sampled - record.params.y) * alpha;
}

} // namespace whale::renderer::light_function
