#include "whale/renderer/AmbientVolume.h"

#include "whale/core/Log.h"
#include "whale/math/Math.h"
#include "whale/math/Mat4.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <utility>

namespace whale::renderer {
namespace {

constexpr f32 kAxisEpsilon = 1.0e-6f;

Vec3 component_min(const Vec3& a, const Vec3& b) {
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
}

Vec3 component_max(const Vec3& a, const Vec3& b) {
    return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
}

Vec3 mix(const Vec3& a, const Vec3& b, f32 t) {
    return a * (1.0f - t) + b * t;
}

// Rotation rows of the world -> local transform. Mat4 is column-major and maps local to world,
// so the rows of its transpose are the local axes in world space.
std::array<Vec3, 3> volume_axes(const AmbientVolume& volume) {
    const Mat4 rotation = Mat4::rotation_z(volume.rotation_euler.z) *
                          Mat4::rotation_y(volume.rotation_euler.y) *
                          Mat4::rotation_x(volume.rotation_euler.x);
    std::array<Vec3, 3> axes{};
    for (u32 row = 0; row < 3; ++row) {
        axes[row] = {rotation.m[0 * 4 + row], rotation.m[1 * 4 + row], rotation.m[2 * 4 + row]};
    }
    return axes;
}

AmbientVolumeGpuRecord record_from_params(const AmbientVolumeParams& params, u32 index) {
    AmbientVolumeGpuRecord record{};
    const Vec4* source = &params.records[index * kAmbientVolumeRecordVec4];
    Vec4* destination = reinterpret_cast<Vec4*>(&record);
    for (u32 row = 0; row < kAmbientVolumeRecordVec4; ++row) {
        destination[row] = source[row];
    }
    return record;
}

f32 saturate(f32 value) {
    return std::clamp(value, 0.0f, 1.0f);
}

} // namespace

Vec3 ambient_volume_unit_position(const AmbientVolumeGpuRecord& record, const Vec3& world) {
    const Vec4 point{world.x, world.y, world.z, 1.0f};
    return {dot(point, record.unit_rows[0]), dot(point, record.unit_rows[1]),
            dot(point, record.unit_rows[2])};
}

AmbientVolumeGpuRecord pack_ambient_volume(const AmbientVolume& volume, f32 distance_fade) {
    AmbientVolumeGpuRecord record{};
    const std::array<Vec3, 3> axes = volume_axes(volume);
    const Vec3 half{
        std::max(std::fabs(volume.half_extent.x), 1.0e-4f),
        std::max(std::fabs(volume.half_extent.y), 1.0e-4f),
        std::max(std::fabs(volume.half_extent.z), 1.0e-4f),
    };
    const Vec3 inverse_half{1.0f / half.x, 1.0f / half.y, 1.0f / half.z};
    for (u32 row = 0; row < 3; ++row) {
        const f32 scale = row == 0 ? inverse_half.x : (row == 1 ? inverse_half.y : inverse_half.z);
        const Vec3 scaled = axes[row] * scale;
        record.unit_rows[row] = Vec4(scaled, -dot(scaled, volume.center));
    }

    const f32 soft = std::max(volume.soft_transition, 0.0f);
    Vec3 falloff{0.0f, 0.0f, 0.0f};
    if (soft > 0.0f) {
        falloff = {half.x / soft, half.y / soft, half.z / soft};
    } else {
        // A hard edge still needs a finite falloff for the shader's saturate(); a huge multiplier
        // makes the ramp effectively a step at the surface.
        falloff = {half.x / kAxisEpsilon, half.y / kAxisEpsilon, half.z / kAxisEpsilon};
    }
    u32 flags = 0;
    if (volume.shape == AmbientVolumeShape::Sphere) {
        flags |= kAmbientVolumeFlagSphere;
    }
    if (volume.blend == AmbientVolumeBlend::Alpha) {
        flags |= kAmbientVolumeFlagAlphaBlend;
    }
    if (volume.use_radiance) {
        flags |= kAmbientVolumeFlagRadiance;
    }
    record.falloff_flags = Vec4(falloff, static_cast<f32>(flags));
    record.diffuse_tint_fade =
        Vec4(component_max(volume.diffuse_tint, Vec3::zero()), saturate(distance_fade));
    record.specular_tint_priority =
        Vec4(component_max(volume.specular_tint, Vec3::zero()), volume.priority);
    record.radiance_soft =
        Vec4(component_max(volume.radiance, Vec3::zero()), volume.soft_transition);
    return record;
}

f32 ambient_volume_coverage(const AmbientVolumeGpuRecord& record, const Vec3& world) {
    const Vec3 unit = ambient_volume_unit_position(record, world);
    const Vec3 falloff{record.falloff_flags.x, record.falloff_flags.y, record.falloff_flags.z};
    const u32 flags = static_cast<u32>(record.falloff_flags.w + 0.5f);
    f32 coverage = 0.0f;
    if ((flags & kAmbientVolumeFlagSphere) == 0u) {
        // Box: (1 - |u|) is the distance to the face in normalised units; multiplying by
        // half_extent/soft turns it into world units. The minimum axis wins.
        const Vec3 distance{1.0f - std::fabs(unit.x), 1.0f - std::fabs(unit.y),
                            1.0f - std::fabs(unit.z)};
        if (distance.x > 0.0f && distance.y > 0.0f && distance.z > 0.0f) {
            coverage = saturate(std::min({distance.x * falloff.x, distance.y * falloff.y,
                                          distance.z * falloff.z}));
        }
    } else {
        const f32 length_sq = dot(unit, unit);
        const f32 unit_length = std::sqrt(length_sq);
        if (unit_length < 1.0f) {
            if (unit_length <= 1.0e-5f) {
                coverage = saturate(std::min({falloff.x, falloff.y, falloff.z}));
            } else {
                // Radial world distance to the ellipsoid surface over the ramp: the direction
                // scaling cancels to |half_extent/soft * u| / |u|.
                const Vec3 scaled{falloff.x * unit.x, falloff.y * unit.y, falloff.z * unit.z};
                coverage = saturate((1.0f - unit_length) * length(scaled) /
                                    std::max(unit_length, 1.0e-5f));
            }
        }
    }
    return coverage * saturate(record.diffuse_tint_fade.w);
}

void ambient_volume_bounds(const AmbientVolume& volume, Vec3& out_min, Vec3& out_max) {
    const std::array<Vec3, 3> axes = volume_axes(volume);
    const Vec3 half{std::fabs(volume.half_extent.x), std::fabs(volume.half_extent.y),
                    std::fabs(volume.half_extent.z)};
    // Explicit AABB of the oriented box: center +/- sum over axes of |axis_i| * half_i.
    const Vec3 extent = {
        std::fabs(axes[0].x) * half.x + std::fabs(axes[1].x) * half.y +
            std::fabs(axes[2].x) * half.z,
        std::fabs(axes[0].y) * half.x + std::fabs(axes[1].y) * half.y +
            std::fabs(axes[2].y) * half.z,
        std::fabs(axes[0].z) * half.x + std::fabs(axes[1].z) * half.y +
            std::fabs(axes[2].z) * half.z,
    };
    out_min = volume.center - extent;
    out_max = volume.center + extent;
}

f32 ambient_volume_distance_fade(const AmbientVolume& volume, const Vec3& camera_position) {
    if (volume.cull_distance <= 0.0f) {
        return 1.0f;
    }
    const f32 distance = length(volume.center - camera_position);
    if (distance > volume.cull_distance) {
        return 0.0f;
    }
    if (volume.cull_fade_range <= 0.0f) {
        return 1.0f;
    }
    return saturate((volume.cull_distance - distance) / volume.cull_fade_range);
}

std::array<u32, 3> AmbientVolumeFrame::voxel_for(const Vec3& world) const {
    const Vec3 extent = bounds_max - bounds_min;
    std::array<u32, 3> coord{0, 0, 0};
    for (u32 axis = 0; axis < 3; ++axis) {
        const f32 minimum = axis == 0 ? bounds_min.x : (axis == 1 ? bounds_min.y : bounds_min.z);
        const f32 size = axis == 0 ? extent.x : (axis == 1 ? extent.y : extent.z);
        const f32 value = axis == 0 ? world.x : (axis == 1 ? world.y : world.z);
        const f32 uv = (value - minimum) / std::max(size, 1.0e-6f);
        const f32 clamped = std::clamp(uv, 0.0f, 0.999999f);
        const f32 scaled = clamped * static_cast<f32>(grid_resolution[axis]);
        coord[axis] = std::min(static_cast<u32>(scaled), grid_resolution[axis] - 1u);
    }
    return coord;
}

u32 AmbientVolumeFrame::voxel_index_for(const Vec3& world) const {
    const std::array<u32, 3> coord = voxel_for(world);
    return coord[0] + coord[1] * grid_resolution[0] +
           coord[2] * grid_resolution[0] * grid_resolution[1];
}

u32 AmbientVolumeFrame::voxel_entry_count(u32 x, u32 y, u32 z) const {
    if (grid.empty() || max_per_voxel == 0u) {
        return 0;
    }
    const u32 cx = std::min(x, grid_resolution[0] - 1u);
    const u32 cy = std::min(y, grid_resolution[1] - 1u);
    const u32 cz = std::min(z, grid_resolution[2] - 1u);
    const u32 index = cx + cy * grid_resolution[0] + cz * grid_resolution[0] * grid_resolution[1];
    return std::min(grid[index * grid_stride()], max_per_voxel);
}

void prepare_ambient_volumes(std::span<const AmbientVolume> volumes, const Vec3& camera_position,
                             std::array<u32, 3> grid_resolution, u32 max_per_voxel,
                             AmbientVolumeFrame& out, std::string* error) {
    out = AmbientVolumeFrame{};
    out.grid_resolution = {std::clamp(grid_resolution[0], 1u, kAmbientVolumeMaxGridAxis),
                           std::clamp(grid_resolution[1], 1u, kAmbientVolumeMaxGridAxis),
                           std::clamp(grid_resolution[2], 1u, kAmbientVolumeMaxGridAxis)};
    out.max_per_voxel = std::clamp(max_per_voxel, 1u, kAmbientVolumeMaxPerVoxelLimit);
    out.params.grid_resolution = {out.grid_resolution[0], out.grid_resolution[1],
                                  out.grid_resolution[2], 0};
    out.params.counts = {0, 0, out.max_per_voxel, out.grid_stride()};
    out.params.grid_min = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    out.params.grid_max = Vec4(1.0f, 1.0f, 1.0f, 0.0f);

    struct Candidate {
        u32 source = 0;
        f32 distance = 0.0f;
        f32 fade = 0.0f;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(volumes.size());
    for (u32 index = 0; index < volumes.size(); ++index) {
        const AmbientVolume& volume = volumes[index];
        if (!volume.visible) {
            continue;
        }
        if (volume.half_extent.x <= 0.0f || volume.half_extent.y <= 0.0f ||
            volume.half_extent.z <= 0.0f) {
            continue;
        }
        const f32 fade = ambient_volume_distance_fade(volume, camera_position);
        if (fade <= 0.0f) {
            continue;
        }
        Candidate candidate;
        candidate.source = index;
        candidate.distance = length(volume.center - camera_position);
        candidate.fade = fade;
        candidates.push_back(candidate);
    }

    // Deterministic priority resolve: priority descending, then distance ascending, then authored
    // order. stable_sort keeps equal keys in input order, so no hash or float compare ambiguity
    // can reorder volumes between frames.
    std::stable_sort(candidates.begin(), candidates.end(),
                     [&](const Candidate& a, const Candidate& b) {
                         const f32 priority_a = volumes[a.source].priority;
                         const f32 priority_b = volumes[b.source].priority;
                         if (priority_a != priority_b) {
                             return priority_a > priority_b;
                         }
                         if (a.distance != b.distance) {
                             return a.distance < b.distance;
                         }
                         return a.source < b.source;
                     });
    if (candidates.size() > kMaxAmbientVolumes) {
        candidates.resize(kMaxAmbientVolumes);
    }
    if (candidates.empty()) {
        if (error != nullptr) {
            error->clear();
        }
        return;
    }

    Vec3 bounds_min{std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max(),
                    std::numeric_limits<f32>::max()};
    Vec3 bounds_max{-std::numeric_limits<f32>::max(), -std::numeric_limits<f32>::max(),
                    -std::numeric_limits<f32>::max()};
    for (u32 sorted = 0; sorted < candidates.size(); ++sorted) {
        const AmbientVolume& volume = volumes[candidates[sorted].source];
        const AmbientVolumeGpuRecord record = pack_ambient_volume(volume, candidates[sorted].fade);
        Vec4* destination = &out.params.records[sorted * kAmbientVolumeRecordVec4];
        const Vec4* source = reinterpret_cast<const Vec4*>(&record);
        for (u32 row = 0; row < kAmbientVolumeRecordVec4; ++row) {
            destination[row] = source[row];
        }
        Vec3 volume_min;
        Vec3 volume_max;
        ambient_volume_bounds(volume, volume_min, volume_max);
        bounds_min = component_min(bounds_min, volume_min);
        bounds_max = component_max(bounds_max, volume_max);
    }

    out.volume_count = static_cast<u32>(candidates.size());
    out.enabled = true;
    out.bounds_min = bounds_min;
    out.bounds_max = bounds_max;
    out.params.grid_min = Vec4(bounds_min, 0.0f);
    out.params.grid_max = Vec4(bounds_max, 0.0f);
    out.params.counts.x = out.volume_count;
    out.params.counts.y = 1u;

    const u32 stride = out.grid_stride();
    out.grid.assign(static_cast<usize>(out.voxel_count()) * stride, 0u);
    for (u32 z = 0; z < out.grid_resolution[2]; ++z) {
        for (u32 y = 0; y < out.grid_resolution[1]; ++y) {
            for (u32 x = 0; x < out.grid_resolution[0]; ++x) {
                const Vec3 lerp_min{static_cast<f32>(x) / static_cast<f32>(out.grid_resolution[0]),
                                    static_cast<f32>(y) / static_cast<f32>(out.grid_resolution[1]),
                                    static_cast<f32>(z) / static_cast<f32>(out.grid_resolution[2])};
                const Vec3 lerp_max{
                    static_cast<f32>(x + 1u) / static_cast<f32>(out.grid_resolution[0]),
                    static_cast<f32>(y + 1u) / static_cast<f32>(out.grid_resolution[1]),
                    static_cast<f32>(z + 1u) / static_cast<f32>(out.grid_resolution[2])};
                const Vec3 voxel_min = bounds_min + (bounds_max - bounds_min) * lerp_min;
                const Vec3 voxel_max = bounds_min + (bounds_max - bounds_min) * lerp_max;
                const u32 voxel_index = x + y * out.grid_resolution[0] +
                                        z * out.grid_resolution[0] * out.grid_resolution[1];
                u32* entry = &out.grid[static_cast<usize>(voxel_index) * stride];
                u32 count = 0;
                // The list is priority-descending because `candidates` is sorted that way.
                for (u32 sorted = 0; sorted < candidates.size() && count < out.max_per_voxel;
                     ++sorted) {
                    const AmbientVolume& volume = volumes[candidates[sorted].source];
                    const Vec3 half{std::fabs(volume.half_extent.x),
                                    std::fabs(volume.half_extent.y),
                                    std::fabs(volume.half_extent.z)};
                    // Conservative bound: a sphere around the centre that contains the volume.
                    const f32 radius = volume.shape == AmbientVolumeShape::Sphere
                                           ? std::max({half.x, half.y, half.z})
                                           : length(half);
                    const Vec3 closest{std::clamp(volume.center.x, voxel_min.x, voxel_max.x),
                                       std::clamp(volume.center.y, voxel_min.y, voxel_max.y),
                                       std::clamp(volume.center.z, voxel_min.z, voxel_max.z)};
                    const Vec3 offset = volume.center - closest;
                    if (dot(offset, offset) > radius * radius) {
                        continue;
                    }
                    entry[1 + count] = sorted;
                    ++count;
                }
                entry[0] = count;
            }
        }
    }
    if (error != nullptr) {
        error->clear();
    }
}

AmbientVolumeSample sample_ambient_volumes(const AmbientVolumeFrame& frame, const Vec3& world) {
    AmbientVolumeSample sample;
    if (!frame.enabled || frame.params.counts.x == 0u || frame.grid.empty()) {
        return sample;
    }
    const Vec3& minimum = frame.bounds_min;
    const Vec3& maximum = frame.bounds_max;
    if (world.x < minimum.x || world.y < minimum.y || world.z < minimum.z || world.x > maximum.x ||
        world.y > maximum.y || world.z > maximum.z) {
        return sample;
    }
    sample.inside_grid = true;
    const u32 voxel = frame.voxel_index_for(world);
    const u32 stride = frame.grid_stride();
    const u32 stored_count = frame.grid[static_cast<usize>(voxel) * stride];
    const u32 count = std::min(stored_count, frame.max_per_voxel);
    sample.considered = count;
    for (u32 slot = count; slot > 0u; --slot) {
        const u32 index = frame.grid[static_cast<usize>(voxel) * stride + slot];
        if (index >= frame.params.counts.x) {
            continue; // defensive: never read an out-of-range record
        }
        const AmbientVolumeGpuRecord record = record_from_params(frame.params, index);
        const f32 coverage = ambient_volume_coverage(record, world);
        if (coverage <= 0.0f) {
            continue;
        }
        const Vec3 diffuse{record.diffuse_tint_fade.x, record.diffuse_tint_fade.y,
                           record.diffuse_tint_fade.z};
        const Vec3 specular{record.specular_tint_priority.x, record.specular_tint_priority.y,
                            record.specular_tint_priority.z};
        const u32 flags = static_cast<u32>(record.falloff_flags.w + 0.5f);
        if ((flags & kAmbientVolumeFlagAlphaBlend) != 0u) {
            sample.diffuse_tint = mix(sample.diffuse_tint, diffuse, coverage);
            sample.specular_tint = mix(sample.specular_tint, specular, coverage);
        } else {
            sample.diffuse_tint =
                sample.diffuse_tint * mix(Vec3::one(), diffuse, coverage);
            sample.specular_tint =
                sample.specular_tint * mix(Vec3::one(), specular, coverage);
        }
        if ((flags & kAmbientVolumeFlagRadiance) != 0u) {
            const Vec3 radiance{record.radiance_soft.x, record.radiance_soft.y,
                                record.radiance_soft.z};
            sample.radiance = mix(sample.radiance, radiance, coverage);
            sample.radiance_weight =
                sample.radiance_weight + (1.0f - sample.radiance_weight) * coverage;
        }
        if (coverage > sample.coverage) {
            sample.coverage = coverage;
        }
        // The list is walked lowest priority first, so the last covering volume is the
        // highest-priority one even when two volumes have identical coverage.
        sample.volume = index;
    }
    return sample;
}

bool load_ambient_volumes(const std::filesystem::path& path, AmbientVolumeFile& out,
                          std::string* error) {
    out = AmbientVolumeFile{};
    std::ifstream file(path);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open '" + path.string() + "'";
        }
        return false;
    }

    auto fail = [&](std::size_t line, const std::string& message) {
        if (error != nullptr) {
            *error = "line " + std::to_string(line) + ": " + message;
        }
        return false;
    };
    auto read_floats = [](std::istringstream& stream, f32* values, u32 count) {
        for (u32 index = 0; index < count; ++index) {
            if (!(stream >> values[index])) {
                return false;
            }
        }
        return true;
    };

    AmbientVolume current;
    bool in_volume = false;
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(file, line)) {
        ++line_number;
        const std::size_t comment = line.find('#');
        if (comment != std::string::npos) {
            line.erase(comment);
        }
        std::istringstream stream(line);
        std::string key;
        if (!(stream >> key)) {
            continue;
        }
        if (key == "grid") {
            u32 values[3]{};
            if (!(stream >> values[0] >> values[1] >> values[2])) {
                return fail(line_number, "grid needs three integers");
            }
            for (u32 axis = 0; axis < 3; ++axis) {
                if (values[axis] == 0u || values[axis] > kAmbientVolumeMaxGridAxis) {
                    return fail(line_number, "grid axis must be in [1, 64]");
                }
            }
            out.grid_resolution = {values[0], values[1], values[2]};
        } else if (key == "max_per_voxel") {
            u32 value = 0;
            if (!(stream >> value) || value == 0u || value > kAmbientVolumeMaxPerVoxelLimit) {
                return fail(line_number, "max_per_voxel must be in [1, 8]");
            }
            out.max_per_voxel = value;
        } else if (key == "volume") {
            if (in_volume) {
                return fail(line_number, "nested volume block");
            }
            current = AmbientVolume{};
            in_volume = true;
        } else if (key == "end") {
            if (!in_volume) {
                return fail(line_number, "end without volume");
            }
            out.volumes.push_back(current);
            in_volume = false;
            if (out.volumes.size() > kMaxAmbientVolumes) {
                return fail(line_number, "more than 64 volumes");
            }
        } else if (in_volume) {
            if (key == "shape") {
                std::string value;
                if (!(stream >> value)) {
                    return fail(line_number, "shape needs a value");
                }
                if (value == "box") {
                    current.shape = AmbientVolumeShape::Box;
                } else if (value == "sphere") {
                    current.shape = AmbientVolumeShape::Sphere;
                } else {
                    return fail(line_number, "shape must be box or sphere");
                }
            } else if (key == "blend") {
                std::string value;
                if (!(stream >> value)) {
                    return fail(line_number, "blend needs a value");
                }
                if (value == "multiply") {
                    current.blend = AmbientVolumeBlend::Multiply;
                } else if (value == "alpha") {
                    current.blend = AmbientVolumeBlend::Alpha;
                } else {
                    return fail(line_number, "blend must be multiply or alpha");
                }
            } else if (key == "center") {
                f32 values[3];
                if (!read_floats(stream, values, 3)) {
                    return fail(line_number, "center needs three floats");
                }
                current.center = {values[0], values[1], values[2]};
            } else if (key == "half_extent") {
                f32 values[3];
                if (!read_floats(stream, values, 3)) {
                    return fail(line_number, "half_extent needs three floats");
                }
                current.half_extent = {values[0], values[1], values[2]};
            } else if (key == "rotation") {
                f32 values[3];
                if (!read_floats(stream, values, 3)) {
                    return fail(line_number, "rotation needs three floats");
                }
                current.rotation_euler = {values[0], values[1], values[2]};
            } else if (key == "diffuse_tint") {
                f32 values[3];
                if (!read_floats(stream, values, 3)) {
                    return fail(line_number, "diffuse_tint needs three floats");
                }
                current.diffuse_tint = {values[0], values[1], values[2]};
            } else if (key == "specular_tint") {
                f32 values[3];
                if (!read_floats(stream, values, 3)) {
                    return fail(line_number, "specular_tint needs three floats");
                }
                current.specular_tint = {values[0], values[1], values[2]};
            } else if (key == "radiance") {
                f32 values[3];
                if (!read_floats(stream, values, 3)) {
                    return fail(line_number, "radiance needs three floats");
                }
                current.radiance = {values[0], values[1], values[2]};
            } else if (key == "use_radiance") {
                u32 value = 0;
                if (!(stream >> value)) {
                    return fail(line_number, "use_radiance needs 0 or 1");
                }
                current.use_radiance = value != 0u;
            } else if (key == "visible") {
                u32 value = 0;
                if (!(stream >> value)) {
                    return fail(line_number, "visible needs 0 or 1");
                }
                current.visible = value != 0u;
            } else if (key == "soft_transition") {
                if (!(stream >> current.soft_transition)) {
                    return fail(line_number, "soft_transition needs a float");
                }
            } else if (key == "priority") {
                if (!(stream >> current.priority)) {
                    return fail(line_number, "priority needs a float");
                }
            } else if (key == "cull_distance") {
                if (!(stream >> current.cull_distance)) {
                    return fail(line_number, "cull_distance needs a float");
                }
            } else if (key == "cull_fade_range") {
                if (!(stream >> current.cull_fade_range)) {
                    return fail(line_number, "cull_fade_range needs a float");
                }
            } else {
                return fail(line_number, "unknown key '" + key + "'");
            }
        } else {
            return fail(line_number, "expected grid, max_per_voxel or volume, got '" + key + "'");
        }
    }
    if (in_volume) {
        return fail(line_number, "unterminated volume block");
    }
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

std::vector<AmbientVolume> ambient_volume_demo_scene() {
    AmbientVolume warm;
    warm.shape = AmbientVolumeShape::Box;
    warm.center = {-4.0f, 2.0f, 0.0f};
    warm.half_extent = {7.0f, 3.5f, 8.0f};
    warm.diffuse_tint = {1.50f, 0.80f, 0.45f};
    warm.specular_tint = {1.15f, 0.95f, 0.80f};
    // Warm local content (E/pi). The multiply tint then colours the replaced ambient.
    warm.radiance = {0.80f, 0.45f, 0.20f};
    warm.use_radiance = true;
    warm.blend = AmbientVolumeBlend::Multiply;
    warm.soft_transition = 3.0f;
    warm.priority = 4.0f;

    AmbientVolume cool;
    cool.shape = AmbientVolumeShape::Sphere;
    cool.center = {2.5f, 2.5f, 0.0f};
    cool.half_extent = {6.0f, 6.0f, 6.0f};
    cool.diffuse_tint = {0.70f, 0.85f, 1.25f};
    cool.specular_tint = {0.75f, 0.90f, 1.20f};
    // Local indirect content (E/pi): a cool skylight pocket inside the sphere. It replaces the
    // sky/Glint diffuse ambient by the blend weight instead of adding to it.
    cool.radiance = {0.25f, 0.55f, 1.30f};
    cool.use_radiance = true;
    cool.blend = AmbientVolumeBlend::Alpha;
    cool.soft_transition = 4.0f;
    cool.priority = 8.0f;

    return {warm, cool};
}

AmbientVolumeField::AmbientVolumeField() = default;
AmbientVolumeField::~AmbientVolumeField() = default;

bool AmbientVolumeField::create(rhi::Device& device, u32 frames_in_flight,
                                std::array<u32, 3> grid_resolution, u32 max_per_voxel) {
    destroy();
    device_ = &device;
    grid_resolution_ = {std::clamp(grid_resolution[0], 1u, kAmbientVolumeMaxGridAxis),
                        std::clamp(grid_resolution[1], 1u, kAmbientVolumeMaxGridAxis),
                        std::clamp(grid_resolution[2], 1u, kAmbientVolumeMaxGridAxis)};
    max_per_voxel_ = std::clamp(max_per_voxel, 1u, kAmbientVolumeMaxPerVoxelLimit);
    grid_stride_ = max_per_voxel_ + 1u;
    const u64 voxels = static_cast<u64>(grid_resolution_[0]) * grid_resolution_[1] *
                       grid_resolution_[2];
    grid_bytes_ = voxels * grid_stride_ * sizeof(u32);

    static const rhi::DescriptorBinding bindings[] = {
        {kParamsBinding, rhi::DescriptorType::UniformBuffer,
         rhi::ShaderStage::Fragment | rhi::ShaderStage::Compute},
        {kGridBinding, rhi::DescriptorType::StorageBuffer,
         rhi::ShaderStage::Fragment | rhi::ShaderStage::Compute},
    };
    layout_ = device.create_descriptor_set_layout(bindings);
    if (!layout_) {
        WHALE_LOG_ERROR("ambient-volume", "failed to create the descriptor set layout");
        destroy();
        return false;
    }

    AmbientVolumeParams zero_params{};
    zero_params.grid_resolution = {grid_resolution_[0], grid_resolution_[1], grid_resolution_[2], 0};
    zero_params.counts = {0, 0, max_per_voxel_, grid_stride_};

    slots_.resize(std::max(frames_in_flight, 1u));
    for (Slot& slot : slots_) {
        slot.params = device.create_buffer(&zero_params, sizeof(zero_params),
                                           rhi::BufferUsage::Uniform);
        slot.grid = device.create_buffer(nullptr, grid_bytes_, rhi::BufferUsage::StorageDynamic);
        if (!slot.params || !slot.grid) {
            WHALE_LOG_ERROR("ambient-volume", "failed to allocate the per-slot buffers");
            destroy();
            return false;
        }
        slot.set = device.create_descriptor_set(*layout_);
        if (!slot.set) {
            WHALE_LOG_ERROR("ambient-volume", "failed to allocate a descriptor set");
            destroy();
            return false;
        }
        slot.set->write_uniform_buffer(kParamsBinding, *slot.params, sizeof(zero_params));
        slot.set->write_storage_buffer(kGridBinding, *slot.grid, grid_bytes_);
    }
    return true;
}

void AmbientVolumeField::destroy() {
    slots_.clear();
    layout_.reset();
    device_ = nullptr;
    grid_bytes_ = 0;
}

bool AmbientVolumeField::valid() const {
    return device_ != nullptr && layout_ != nullptr && !slots_.empty();
}

rhi::DescriptorSet* AmbientVolumeField::descriptor_set(u32 slot) {
    if (slot >= slots_.size()) {
        return nullptr;
    }
    return slots_[slot].set.get();
}

const rhi::Buffer* AmbientVolumeField::params_buffer(u32 slot) const {
    if (slot >= slots_.size()) {
        return nullptr;
    }
    return slots_[slot].params.get();
}

const rhi::Buffer* AmbientVolumeField::grid_buffer(u32 slot) const {
    if (slot >= slots_.size()) {
        return nullptr;
    }
    return slots_[slot].grid.get();
}

bool AmbientVolumeField::upload(u32 slot_index, const AmbientVolumeFrame& frame) {
    if (!valid() || slot_index >= slots_.size()) {
        return false;
    }
    if (frame.grid_resolution != grid_resolution_) {
        WHALE_LOG_WARN("ambient-volume",
                     "frame grid {}x{}x{} does not match the field {}x{}x{}; skipping upload",
                     frame.grid_resolution[0], frame.grid_resolution[1], frame.grid_resolution[2],
                     grid_resolution_[0], grid_resolution_[1], grid_resolution_[2]);
        return false;
    }
    Slot& slot = slots_[slot_index];
    AmbientVolumeParams params = frame.params;
    params.counts.y = frame.enabled ? 1u : 0u;
    params.counts.z = max_per_voxel_;
    params.counts.w = grid_stride_;
    params.grid_resolution = {grid_resolution_[0], grid_resolution_[1], grid_resolution_[2], 0};
    if (!slot.params->write(&params, sizeof(params))) {
        return false;
    }
    if (!frame.enabled) {
        return true;
    }
    if (frame.grid.size() != static_cast<usize>(grid_bytes_ / sizeof(u32))) {
        WHALE_LOG_WARN("ambient-volume", "frame grid is {} u32, expected {}",
                     frame.grid.size(), grid_bytes_ / sizeof(u32));
        return false;
    }
    return slot.grid->write(frame.grid.data(), grid_bytes_);
}

} // namespace whale::renderer
