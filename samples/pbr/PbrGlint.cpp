#include "PbrGlint.h"

#include "PbrSampleUtils.h"
#include "whale/core/Log.h"

#include <cmath>

namespace whale::pbr_sample {

bool setup_glint_volume(const Options& options, bool& glint_enabled, renderer::GlintVolume& volume) {
    if (glint_enabled) {
        volume.origin = options.glint_min;
        volume.extent = options.glint_max - options.glint_min;
        volume.rays = options.glint_rays;
        volume.update_budget = options.glint_probe_budget;
        volume.intensity = options.glint_intensity;
        volume.hysteresis = options.glint_hysteresis;
        volume.max_ray_radiance = renderer::kGlintMaxRayRadiance;
        if (options.glint_world) {
            volume.world = true;
            volume.world_radius = options.glint_world_radius;
            volume.far_field_weight = options.glint_world_far;
            if (options.glint_world_budget_set) {
                volume.update_budget = options.glint_probe_budget;
            }
        }
        if (options.glint_quality) {
            volume.quality |= renderer::kGlintQualityClamp | renderer::kGlintQualityConfidence;
        }
        if (options.glint_clamp_set) {
            volume.quality |= renderer::kGlintQualityClamp;
            volume.clamp_expand = options.glint_clamp;
        }
        if (options.glint_adaptive_rays) {
            volume.quality |= renderer::kGlintQualityAdaptive;
        }
        if (options.glint_denoise) {
            volume.quality |= renderer::kGlintQualityDenoise;
        }
        if (options.glint_hzb) {
            volume.quality |= renderer::kGlintQualityHzb;
        }
        if (options.glint_quality_debug) {
            volume.quality |= renderer::kGlintQualityDebug;
        }
        if (options.glint_diffuse) {
            volume.quality |= renderer::kGlintQualityDiffuse;
        }
        if (!volume.valid()) {
            WHALE_LOG_WARN("app", "--glint-bounds is degenerate; Glint is disabled");
            glint_enabled = false;
        } else {
            WHALE_LOG_INFO("app", "glint probe ambient replaces the IBL diffuse term (intensity {})",
                           volume.intensity);
        }
    }
    return glint_enabled;
}

f32 glint_lava_emissive(u64 frame_number) {
    constexpr f32 kPeak = 3.0f;
    constexpr f32 kTwoPi = 6.28318530718f;
    const f32 t = static_cast<f32>(frame_number % 16u) / 16.0f;
    return kPeak * (0.5f - 0.5f * std::cos(kTwoPi * t));
}

void GlintScene::destroy() {
    reflections_pass.destroy();
    surface_pass.destroy();
    pass.destroy();
}

bool setup_glint(const GlintSceneInputs& inputs, GlintScene& scene, bool& glint_enabled) {
    if (!glint_enabled) {
        return true;
    }
    setup_glint_volume(inputs.options, glint_enabled, scene.volume);
    if (!glint_enabled) {
        return true;
    }
    {
        for (const DrawItem& item : inputs.draw_items) {
            if (item.alpha_mask || !item.bounds.is_valid()) {
                continue;
            }
            renderer::GlintBox box;
            box.min = item.bounds.min;
            box.max = item.bounds.max;
            box.albedo = item.albedo;
            scene.boxes.push_back(box);
        }
        // Ground bounce. The courtyard mesh already contains its ground plane; the slab keeps the
        // synthetic PBR scene and the open ends of the volume from returning sky through the floor.
        scene.boxes.push_back({Vec3(inputs.options.glint_min.x, -0.25f, inputs.options.glint_min.z),
                               Vec3(inputs.options.glint_max.x, 0.0f, inputs.options.glint_max.z),
                               Vec3(0.30f, 0.28f, 0.25f), 0.0f});
        // --lava: a pool on the floor whose emissive pulses with the frame index. The pulse rides
        // the box proxy list (both the probe tracer and the surface capture read it), so the demo
        // needs no scene-graph support - and the box only exists under the flag, so the flag-off
        // frames are unchanged. Emissive here is the phase-0 value; the frame loop rewrites it.
        if (inputs.options.lava) {
            scene.boxes.push_back({Vec3(-2.5f, 0.0f, 2.0f), Vec3(2.5f, 0.3f, 6.0f), Vec3(0.25f, 0.08f, 0.05f),
                                   glint_lava_emissive(0)});
            scene.lava_box_index = scene.boxes.size() - 1u;
        }
        scene.sun.direction = inputs.sun.direction;
        scene.sun.color = inputs.sun.color * inputs.sun.direct_intensity;
        scene.sun.ambient = inputs.sun.sky_illuminance() * 0.25f;
        if (!scene.pass.create(inputs.device, inputs.paths.shaders / "glint_probe_trace.comp.spv",
                               inputs.paths.shaders / "glint_probe_update.comp.spv",
                               inputs.paths.shaders / "glint_probe_border.comp.spv",
                               inputs.paths.shaders / "glint_probe_bounds.comp.spv") ||
            !scene.pass.configure(scene.volume, scene.boxes, scene.sun)) {
            WHALE_LOG_WARN("app", "Glint is unavailable on this device; using the IBL fallback");
            scene.pass.destroy();
            glint_enabled = false;
        }
    }

    // --- Glint L2 surface cache and reflections ---------------------------------
    // The cache is card-based: every opaque draw AABB contributes up to six face cards (one
    // 128 x 128 page each). It is built by the same box-proxy scene the probe tracer uses, which
    // keeps the CPU reference, the GPU capture and the L1 fallback in one coordinate system.
    scene.surface_config.reflections = inputs.options.glint_reflections;
    scene.surface_config.capture_budget = renderer::kGlintSurfaceDefaultCaptureBudget;
    scene.surface_config.probe_spacing = renderer::kGlintSurfaceDefaultProbeSpacing;
    scene.surface_config.reflection_max_roughness = inputs.options.glint_reflection_roughness;
    scene.surface_config.reflection_intensity = inputs.options.glint_reflection_intensity;
    scene.surface_config.denoise = inputs.options.glint_denoise;
    scene.surface_config.history = inputs.options.glint_history;
    scene.surface_config.hzb = inputs.options.glint_hzb;
    scene.surface_config.diffuse = inputs.options.glint_diffuse;
    scene.surface_config.diffuse_weight = inputs.options.glint_diffuse_weight;
    scene.surface_config.bounce2 = inputs.options.glint_bounce2;
    scene.surface_config.bounce2_gain = inputs.options.glint_bounce2_gain;
    scene.surface_config.near_field = inputs.options.glint_near_field;
    scene.surface_config.near_field_radius = inputs.options.glint_near_field_radius;
    scene.surface_config.near_field_strength = inputs.options.glint_near_field_strength;
    scene.surface_config.near_field_depth = inputs.options.glint_near_field_depth;
    scene.surface_config.quality = scene.volume.quality;
    if (inputs.options.glint_denoise_debug) {
        scene.surface_config.denoise = true;
        scene.surface_config.debug = renderer::GlintSurfaceDebugView::Denoise;
    }
    if (!inputs.options.glint_surface_debug.empty()) {
        if (!renderer::parse_glint_surface_debug(inputs.options.glint_surface_debug.c_str(),
                                                 scene.surface_config.debug)) {
            WHALE_LOG_WARN("app", "unknown --glint-surface-debug '{}'; using cards",
                           inputs.options.glint_surface_debug);
            scene.surface_config.debug = renderer::GlintSurfaceDebugView::Cards;
        }
        if (scene.surface_config.debug == renderer::GlintSurfaceDebugView::Reflections) {
            scene.surface_config.reflections = true;
        }
    }
    if (glint_enabled && (inputs.options.glint_surfaces || inputs.options.glint_reflections)) {
        const std::vector<renderer::GlintSurfaceCard> cards = renderer::glint_cards_from_boxes(scene.boxes);
        if (cards.empty()) {
            WHALE_LOG_WARN("app", "Glint surface cache has no cards; staying on the L1 probe path");
        } else if (!scene.surface_pass.create(inputs.device,
                                              inputs.paths.shaders / "glint_surface_capture.comp.spv",
                                              inputs.paths.shaders / "glint_surface_mip.comp.spv",
                                              inputs.paths.shaders / "glint_surface_light.comp.spv",
                                              inputs.paths.shaders / "glint_surface_probe.comp.spv",
                                              inputs.paths.shaders / "glint_surface_integrate.comp.spv",
                                              inputs.paths.shaders / "glint_surface_denoise.comp.spv",
                                              inputs.paths.shaders / "glint_surface_bounce2.comp.spv") ||
                   !scene.surface_pass.configure(scene.surface_config, cards, scene.boxes, scene.volume,
                                                 scene.sun)) {
            WHALE_LOG_WARN("app", "Glint surface cache is unavailable; staying on the L1 probe path");
            scene.surface_pass.destroy();
        } else {
            scene.surface_pass.set_probe_resources(scene.pass.irradiance_atlas(), scene.pass.depth_atlas(),
                                                   scene.pass.probe_state_buffer());
            scene.surfaces_enabled = true;
            if (scene.surface_config.reflections ||
                scene.surface_config.debug != renderer::GlintSurfaceDebugView::Off) {
                if (!scene.reflections_pass.create(inputs.device,
                                                   inputs.paths.shaders / "glint_reflection_trace.comp.spv",
                                                   inputs.paths.shaders / "glint_reflection_denoise.comp.spv",
                                                   inputs.paths.shaders / "glint_surface_composite.comp.spv",
                                                   inputs.paths.shaders / "glint_hzb_build.comp.spv")) {
                    WHALE_LOG_WARN("app", "Glint reflections are unavailable; surface cache stays on");
                    scene.reflections_pass.destroy();
                    scene.surface_config.reflections = false;
                    scene.surface_config.debug = renderer::GlintSurfaceDebugView::Off;
                }
            }
            WHALE_LOG_INFO(
                "app", "glint surface cache {} MB, reflections {}, diffuse {} (weight {}), denoise {}",
                static_cast<f64>(scene.surface_pass.memory_bytes()) / (1024.0 * 1024.0),
                scene.surface_config.reflections ? "on" : "off", scene.surface_config.diffuse ? "on" : "off",
                scene.surface_config.diffuse_weight, scene.surface_config.denoise ? "on" : "off");
        }
    }
    return true;
}

} // namespace whale::pbr_sample
