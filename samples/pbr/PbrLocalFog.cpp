// Opt-in `--local-fog` sample data: ground-mist volumes placed in the courtyard in front of the
// demo camera, plus the per-frame view build that publishes them to the fog pass. Every value is
// in metres; the axis basis is the identity (right-handed, Y-up) so the height axis is +Y.

#include "PbrLocalFog.h"

#include <utility>

namespace whale::pbr_sample {
namespace {

const whale::renderer::local_fog::Volume make_mist(Vec3 center, f32 radius, f32 radial,
                                                 f32 height, f32 falloff, f32 offset,
                                                 Vec3 albedo, Vec3 emissive, f32 phase_g,
                                                 u32 priority, f32 start_distance) {
    whale::renderer::local_fog::Volume volume;
    volume.center = center;
    volume.scale = radius;
    volume.start_distance = start_distance;
    volume.radial_extinction = radial;
    volume.height_extinction = height;
    volume.height_falloff = falloff;
    volume.height_offset = offset;
    volume.albedo = albedo;
    volume.emissive = emissive;
    volume.phase_g = phase_g;
    volume.sort_priority = priority;
    return volume;
}

// The courtyard demo camera sits at (0, 1.70, 12.80) and looks toward -Z, so the mist occupies
// the courtyard floor beyond the 10 m global start distance. Every volume carries BOTH a radial
// and a height extinction: the froxel injection combines the two modes through their
// transmittances (`A - A*B + B`), so a single-mode volume contributes no extinction there —
// exactly as the reference voxel path does. Each fog bank is a separate volume so the
// priority/distance sort and the tile culling are exercised.
const std::array<whale::renderer::local_fog::Volume, 5u> kVolumes = {{
    make_mist(Vec3(0.0f, 0.60f, -8.0f), 6.0f, 0.10f, 0.05f, 0.30f, 0.5f,
              Vec3(0.90f, 0.94f, 1.00f), Vec3(0.0f, 0.0f, 0.0f), 0.20f, 2u, 0.0f),
    make_mist(Vec3(-7.0f, 0.80f, -14.0f), 5.0f, 0.12f, 0.06f, 0.40f, 0.6f,
              Vec3(0.86f, 0.92f, 1.00f), Vec3(0.0f, 0.0f, 0.0f), 0.30f, 1u, 0.0f),
    make_mist(Vec3(8.0f, 1.00f, -18.0f), 6.0f, 0.14f, 0.07f, 0.50f, 0.8f,
              Vec3(0.94f, 0.90f, 0.84f), Vec3(0.0f, 0.0f, 0.0f), 0.25f, 0u, 1.5f),
    make_mist(Vec3(0.0f, 0.30f, -26.0f), 10.0f, 0.08f, 0.04f, 0.25f, 0.4f,
              Vec3(0.82f, 0.88f, 0.98f), Vec3(0.0f, 0.0f, 0.0f), 0.10f, 0u, 0.0f),
    make_mist(Vec3(-9.5f, 1.10f, -2.0f), 4.0f, 0.10f, 0.03f, 0.30f, 2.2f,
              Vec3(1.00f, 0.92f, 0.78f), Vec3(0.050f, 0.020f, 0.008f), -0.35f, 3u, 0.0f),
}};

} // namespace

std::span<const whale::renderer::local_fog::Volume> local_fog_demo_volumes() {
    return std::span<const whale::renderer::local_fog::Volume>(kVolumes.data(), kVolumes.size());
}

whale::u32 update_local_fog_view(const whale::renderer::local_fog::Volume* volumes, whale::usize count,
                               const whale::renderer::local_fog::ViewCamera& camera,
                               whale::u32 viewport_width, whale::u32 viewport_height,
                               whale::renderer::local_fog::View& out) {
    whale::renderer::local_fog::build_view(volumes, count, camera, viewport_width, viewport_height,
                                         whale::renderer::local_fog::kDefaultTilePixelSize,
                                         whale::renderer::local_fog::kMaxVolumesPerTile, out);
    return out.record_count;
}

} // namespace whale::pbr_sample
