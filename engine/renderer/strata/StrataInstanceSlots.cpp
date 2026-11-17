// Device-free specification for the per-instance argument slots (lane C.3). See the header for the
// contract; the shader in strata_cull.comp mirrors these rules.

#include "strata/StrataInstanceSlots.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace whale::renderer::strata {
namespace {

[[nodiscard]] bool finite_mat(const Mat4& model) {
    for (f32 value : model.m) {
        if (!std::isfinite(value)) {
            return false;
        }
    }
    return true;
}

} // namespace

f32 strata_instance_scale(const Mat4& model) {
    // The largest axis length, exactly as strata_cull.comp computes it:
    // max(length(model[0].xyz), length(model[1].xyz), length(model[2].xyz)).
    const f32 x = std::sqrt(model.m[0] * model.m[0] + model.m[1] * model.m[1] +
                            model.m[2] * model.m[2]);
    const f32 y = std::sqrt(model.m[4] * model.m[4] + model.m[5] * model.m[5] +
                            model.m[6] * model.m[6]);
    const f32 z = std::sqrt(model.m[8] * model.m[8] + model.m[9] * model.m[9] +
                            model.m[10] * model.m[10]);
    const f32 scale = std::max({x, y, z});
    return std::isfinite(scale) ? scale : 1.0f;
}

bool strata_sphere_visible(std::span<const f32> planes, const Vec3& center, f32 radius) {
    if (!std::isfinite(radius) || radius < 0.0f) {
        return false;
    }
    if (planes.empty()) {
        return true;
    }
    if (planes.size() % 4u != 0u) {
        // A malformed plane list cannot be trusted, so it must not reject anything.
        return true;
    }
    for (usize index = 0; index + 3 < planes.size(); index += 4) {
        const f32 distance =
            planes[index] * center.x + planes[index + 1] * center.y + planes[index + 2] * center.z +
            planes[index + 3];
        if (distance < -radius) {
            return false;
        }
    }
    return true;
}

u32 strata_pack_instance_models(std::span<const Mat4> models, std::span<f32> out) {
    if (models.empty()) {
        return 0u;
    }
    const usize wanted = std::min<usize>(models.size(), kStrataMaxInstances);
    if (out.size() < wanted * 16u) {
        return 0u;
    }
    for (usize index = 0; index < wanted; ++index) {
        const Mat4& model = models[index];
        if (finite_mat(model)) {
            std::memcpy(out.data() + index * 16u, model.m, sizeof(f32) * 16u);
        } else {
            const Mat4 identity = Mat4::identity();
            std::memcpy(out.data() + index * 16u, identity.m, sizeof(f32) * 16u);
        }
    }
    return static_cast<u32>(wanted);
}

u32 strata_instanced_visible_pairs(std::span<const Vec3> cluster_centers,
                                   std::span<const f32> cluster_radii,
                                   std::span<const Mat4> models, std::span<const f32> planes,
                                   std::vector<StrataVisiblePair>& out) {
    out.clear();
    if (cluster_centers.empty() || cluster_centers.size() != cluster_radii.size() ||
        models.empty()) {
        return 0u;
    }
    const usize instance_count = std::min<usize>(models.size(), kStrataMaxInstances);
    for (usize cluster = 0; cluster < cluster_centers.size(); ++cluster) {
        const Vec3& local = cluster_centers[cluster];
        const f32 radius = cluster_radii[cluster];
        for (usize instance = 0; instance < instance_count; ++instance) {
            const Mat4& model = models[instance];
            const Vec3 world = model.transform_point(local);
            const f32 scaled = radius * strata_instance_scale(model);
            if (!strata_sphere_visible(planes, world, scaled)) {
                continue;
            }
            out.push_back(StrataVisiblePair{static_cast<u32>(cluster),
                                            static_cast<u32>(instance)});
        }
    }
    return static_cast<u32>(out.size());
}

void strata_write_slot_table(std::span<const StrataVisiblePair> pairs, std::span<u32> out) {
    const usize slots = std::min<usize>(pairs.size(), out.size() / kStrataSlotWords);
    for (usize slot = 0; slot < slots; ++slot) {
        out[slot * kStrataSlotWords + 0u] = pairs[slot].cluster;
        out[slot * kStrataSlotWords + 1u] = pairs[slot].instance;
    }
}

bool strata_read_slot_table(std::span<const u32> table, u32 slot, StrataVisiblePair& out) {
    const usize offset = static_cast<usize>(slot) * kStrataSlotWords;
    if (offset + kStrataSlotWords > table.size()) {
        return false;
    }
    out.cluster = table[offset];
    out.instance = table[offset + 1u];
    return true;
}

} // namespace whale::renderer::strata
