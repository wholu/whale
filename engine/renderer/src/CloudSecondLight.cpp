#include "whale/renderer/CloudSecondLight.h"

#include "whale/renderer/CloudPerSampleTransmittance.h"

#include <algorithm>

namespace whale::renderer {

bool cloud_second_light_enabled_for_cloud(const CloudSecondLightParams* light) {
    if (light == nullptr || !light->present) {
        // ScenePrivate.h:1012-1017: no second light in the scene.
        return false;
    }
    // RendererScene.cpp:1479-1483: an all-zero scale means the light cannot
    // contribute to the clouds, and the march is not allowed to pay for it.
    const Vec3& scale = light->cloud_scattered_luminance_scale;
    return scale.x > 0.0f || scale.y > 0.0f || scale.z > 0.0f;
}

Vec3 cloud_second_light_illuminance_final(const CloudSecondLightParams* light,
                                          bool per_sample_transmittance) {
    if (light == nullptr || !light->present) {
        return Vec3::zero();
    }
    // VolumetricCloud.usf:626-632: the illuminance source follows the per-sample
    // permutation, and the scattered-luminance scale multiplies it.
    const f32 illuminance = per_sample_transmittance
                                ? std::max(light->outer_illuminance, 0.0f)
                                : std::max(light->illuminance, 0.0f);
    const Vec3& scale = light->cloud_scattered_luminance_scale;
    return Vec3{std::max(scale.x, 0.0f), std::max(scale.y, 0.0f), std::max(scale.z, 0.0f)} *
           illuminance;
}

Vec3 cloud_second_light_transmittance(const Vec3& position_m, const CloudSecondLightParams* light,
                                      bool per_sample_transmittance, f32 bottom_radius_km,
                                      f32 top_radius_km) {
    if (light == nullptr || !light->present || !per_sample_transmittance) {
        // VolumetricCloud.usf:883-885: without the per-sample permutation the
        // term is exactly 1.
        return Vec3::one();
    }
    // VolumetricCloud.usf:878-882: the same GetAtmosphereTransmittance the sun
    // uses, evaluated along light1's direction. The atmosphere is direction
    // dependent, not light dependent, so the light0 evaluation is reused.
    CloudPerSampleTransmittanceParams params;
    params.enabled = true;
    params.bottom_radius_km = bottom_radius_km;
    params.top_radius_km = top_radius_km;
    return cloud_atmosphere_transmittance_to_light(position_m, light->direction, params);
}

} // namespace whale::renderer
