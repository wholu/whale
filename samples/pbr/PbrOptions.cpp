#include "PbrOptions.h"

#include "whale/core/Log.h"
#include "whale/renderer/PostReference.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace whale::pbr_sample {

Options parse_options(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        if (std::strcmp(argv[index], "--frames") == 0 && index + 1 < argc) {
            options.frames = static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--frames-in-flight") == 0 && index + 1 < argc) {
            options.frames_in_flight =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 2u, 3u);
        } else if (std::strcmp(argv[index], "--preset") == 0 && index + 1 < argc) {
            options.preset = argv[++index];
        } else if (std::strcmp(argv[index], "--preset-base") == 0 && index + 1 < argc) {
            options.preset_base = argv[++index];
        } else if (std::strcmp(argv[index], "--bench") == 0) {
            options.bench = true;
        } else if (std::strcmp(argv[index], "--warmup") == 0 && index + 1 < argc) {
            options.bench_warmup = static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--scene") == 0 && index + 1 < argc) {
            options.bench_scene = argv[++index];
        } else if (std::strcmp(argv[index], "--quality") == 0 && index + 1 < argc) {
            options.bench_quality = argv[++index];
        } else if (std::strcmp(argv[index], "--present") == 0 && index + 1 < argc) {
            options.bench_present = argv[++index];
        } else if (std::strcmp(argv[index], "--width") == 0 && index + 1 < argc) {
 // Bench and headless share the flag; each mode reads its own field.
            options.width =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 64u, 4096u);
            options.bench_width = options.width;
        } else if (std::strcmp(argv[index], "--height") == 0 && index + 1 < argc) {
            options.height =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 64u, 4096u);
            options.bench_height = options.height;
        } else if (std::strcmp(argv[index], "--seed") == 0 && index + 1 < argc) {
            options.bench_seed = static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--run-index") == 0 && index + 1 < argc) {
            options.bench_run_index = static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--runs") == 0 && index + 1 < argc) {
            options.bench_runs =
                std::max(1u, static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)));
        } else if (std::strcmp(argv[index], "--cold-cache") == 0) {
            options.bench_cold_cache = true;
        } else if (std::strcmp(argv[index], "--render") == 0 && index + 1 < argc) {
            options.bench_render_arg = argv[++index];
            options.bench_render = options.bench_render_arg != "off";
        } else if (std::strcmp(argv[index], "--csv") == 0 && index + 1 < argc) {
            options.bench_csv = argv[++index];
        } else if (std::strcmp(argv[index], "--json") == 0 && index + 1 < argc) {
            options.bench_json = argv[++index];
        } else if ((std::strcmp(argv[index], "--baseline") == 0 ||
                    std::strcmp(argv[index], "--compare") == 0) &&
                   index + 1 < argc) {
            options.bench_baseline = argv[++index];
        } else if (std::strcmp(argv[index], "--label") == 0 && index + 1 < argc) {
            options.bench_label = argv[++index];
        } else if (std::strcmp(argv[index], "--no-validation") == 0) {
            options.validation = false;
        } else if (std::strcmp(argv[index], "--validation") == 0) {
            options.validation = true;
        } else if (std::strcmp(argv[index], "--resize-stress") == 0) {
            options.resize_stress = true;
        } else if (std::strcmp(argv[index], "--no-dynamic") == 0) {
            options.force_render_pass = true;
        } else if (std::strcmp(argv[index], "--shadow-off") == 0) {
            options.shadows = false;
            options.quality_overrides.shadows = false;
        } else if (std::strcmp(argv[index], "--cache-cascades") == 0) {
            options.cache_cascades = true;
        } else if (std::strcmp(argv[index], "--freeze-cascades") == 0) {
            options.freeze_cascades = true;
        } else if (std::strcmp(argv[index], "--debug-shadow-factor") == 0) {
            options.debug_shadow_factor = true;
        } else if (std::strcmp(argv[index], "--debug-shadow-cascades") == 0) {
            options.debug_shadow_cascades = true;
        } else if (std::strcmp(argv[index], "--debug-shadow-map") == 0) {
            options.debug_shadow_map = true;
        } else if (std::strcmp(argv[index], "--cascades") == 0 && index + 1 < argc) {
            options.cascade_count =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 1u, 4u);
            options.quality_overrides.shadow_cascades = options.cascade_count;
        } else if (std::strcmp(argv[index], "--shadow-resolution") == 0 && index + 1 < argc) {
            options.shadow_resolution =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 256u, 4096u);
            options.quality_overrides.shadow_resolution = options.shadow_resolution;
        } else if (std::strcmp(argv[index], "--shadow-normal-bias") == 0 && index + 1 < argc) {
            options.normal_bias = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(argv[index], "--shadow-constant-bias") == 0 && index + 1 < argc) {
            options.constant_bias = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(argv[index], "--shadow-pcss") == 0) {
            options.pcss = true;
        } else if (std::strcmp(argv[index], "--shadow-softness") == 0 && index + 1 < argc) {
            options.shadow_softness =
                std::max(0.0f, static_cast<whale::f32>(std::strtod(argv[++index], nullptr)));
        } else if (std::strcmp(argv[index], "--shadow-blocker-samples") == 0 && index + 1 < argc) {
            options.pcss_blocker_samples =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 1u,
                           whale::renderer::kPcssMaxSamples);
        } else if (std::strcmp(argv[index], "--shadow-filter-samples") == 0 && index + 1 < argc) {
            options.pcss_filter_samples =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 1u,
                           whale::renderer::kPcssMaxSamples);
        } else if (std::strcmp(argv[index], "--umbra") == 0) {
            options.umbra = true;
            options.quality_overrides.umbra = true;
        } else if (std::strcmp(argv[index], "--umbra-debug") == 0) {
            options.umbra = true;
            options.umbra_debug = true;
            options.quality_overrides.umbra = true;
        } else if (std::strcmp(argv[index], "--umbra-pages") == 0 && index + 1 < argc) {
            options.umbra_pages =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 64u,
                           whale::renderer::umbra::kMaxPhysicalPages);
            options.quality_overrides.umbra_pages = options.umbra_pages;
        } else if (std::strcmp(argv[index], "--dump-frame") == 0 && index + 1 < argc) {
            options.dump_frame = argv[++index];
        } else if (std::strcmp(argv[index], "--graph-dot") == 0 && index + 1 < argc) {
            options.graph_dot = argv[++index];
        } else if (std::strcmp(argv[index], "--toon") == 0) {
            options.toon = true;
            options.toon_explicit = true;
        } else if (std::strcmp(argv[index], "--style") == 0 && index + 1 < argc) {
            options.style = argv[++index];
        } else if (std::strcmp(argv[index], "--style-capture") == 0 && index + 1 < argc) {
            options.dump_frame = argv[++index];
            options.deterministic = true;
        } else if (std::strcmp(argv[index], "--courtyard") == 0) {
            options.courtyard = true;
            options.courtyard_explicit = true;
        } else if (std::strcmp(argv[index], "--lava") == 0) {
            options.lava = true;
        } else if (std::strcmp(argv[index], "--decals") == 0) {
            options.decals = true;
        } else if (std::strcmp(argv[index], "--deferred") == 0) {
            options.deferred = true;
            options.quality_overrides.deferred = true;
        } else if (std::strcmp(argv[index], "--glint") == 0) {
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--async-compute") == 0) {
            options.async_compute = true;
        } else if (std::strcmp(argv[index], "--lux") == 0) {
            options.lux = true;
        } else if ((std::strcmp(argv[index], "--lux-budget") == 0 ||
                    std::strcmp(argv[index], "--lux-light-budget") == 0) &&
                   index + 1 < argc) {
            options.lux_budget = std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)),
                                            1u, whale::renderer::lux::kMaxBudget);
        } else if (std::strcmp(argv[index], "--lux-samples") == 0 && index + 1 < argc) {
 // The supported quality ladder is 1/2/4/8 samples. Values between tiers round down.
            const whale::renderer::lux::SampleTier tier = whale::renderer::lux::clamp_sample_tier(
                static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)));
            options.lux_budget = static_cast<whale::u32>(tier);
        } else if (std::strcmp(argv[index], "--lux-count") == 0 && index + 1 < argc) {
            options.lux_count =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 1u, 4096u);
        } else if (std::strcmp(argv[index], "--lux-debug") == 0) {
            options.lux_debug = true;
        } else if (std::strcmp(argv[index], "--lux-shadows") == 0) {
            options.lux = true;
            options.lux_shadows = true;
        } else if (std::strcmp(argv[index], "--lux-shadow-pages") == 0 && index + 1 < argc) {
            options.lux = true;
            options.lux_shadows = true;
            options.lux_shadow_pages =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 1u,
                           whale::renderer::lux::kLocalShadowMaxPages);
        } else if (std::strcmp(argv[index], "--lux-shadow-debug") == 0) {
            options.lux = true;
            options.lux_shadows = true;
            options.lux_shadow_debug = true;
        } else if (std::strcmp(argv[index], "--ember") == 0) {
            options.ember = true;
            options.quality_overrides.ember = true;
        } else if (std::strcmp(argv[index], "--ember-debug") == 0) {
            options.ember_debug = true;
            options.ember = true;
            options.quality_overrides.ember = true;
        } else if (std::strcmp(argv[index], "--ember-lit") == 0) {
            options.ember_lit = true;
            options.ember = true;
            options.quality_overrides.ember = true;
        } else if (std::strcmp(argv[index], "--ember-shadow-debug") == 0) {
            options.ember_shadow_debug = true;
            options.ember_lit = true;
            options.ember = true;
            options.quality_overrides.ember = true;
        } else if (std::strcmp(argv[index], "--ember-sdf-mesh") == 0) {
            options.ember_sdf_mesh = true;
            options.ember = true;
            options.quality_overrides.ember = true;
        } else if (std::strcmp(argv[index], "--ember-light-budget") == 0 && index + 1 < argc) {
            options.ember_light_budget =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 0u, 1024u);
            options.quality_overrides.ember_light_budget = options.ember_light_budget;
        } else if (std::strcmp(argv[index], "--gi-probes") == 0) {
            options.gi_probes = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-bounds") == 0 && index + 1 < argc) {
            const char* cursor = argv[++index];
            whale::f32 values[6]{};
            bool parsed = true;
            for (whale::u32 component = 0; component < 6; ++component) {
                char* end = nullptr;
                values[component] = static_cast<whale::f32>(std::strtod(cursor, &end));
                if (end == cursor) {
                    parsed = false;
                    break;
                }
                cursor = end;
                if (*cursor == ',') {
                    ++cursor;
                }
            }
            if (parsed) {
                options.glint_min = {values[0], values[1], values[2]};
                options.glint_max = {values[3], values[4], values[5]};
            }
        } else if (std::strcmp(argv[index], "--glint-intensity") == 0 && index + 1 < argc) {
            const auto parsed = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
            options.glint_intensity = whale::renderer::glint_clamp_intensity(parsed);
            if (options.glint_intensity != parsed) {
                WHALE_LOG_WARN("app", "--glint-intensity {} is outside [{}, {}]; using {}", parsed,
                               whale::renderer::kGlintMinIntensity, whale::renderer::kGlintMaxIntensity,
                               options.glint_intensity);
            }
        } else if (std::strcmp(argv[index], "--glint-rays") == 0 && index + 1 < argc) {
            options.glint_rays =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 8u, 256u);
            options.quality_overrides.glint_rays = options.glint_rays;
        } else if (std::strcmp(argv[index], "--glint-probe-budget") == 0 && index + 1 < argc) {
            options.glint_probe_budget =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 1u, 65536u);
            options.quality_overrides.glint_probe_budget = options.glint_probe_budget;
        } else if (std::strcmp(argv[index], "--glint-hysteresis") == 0 && index + 1 < argc) {
            options.glint_hysteresis =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 0.95f);
        } else if (std::strcmp(argv[index], "--glint-world") == 0) {
            options.glint_world = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-world-radius") == 0 && index + 1 < argc) {
            options.glint_world_radius =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 1.0f, 4096.0f);
            options.glint_world = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-world-budget") == 0 && index + 1 < argc) {
            options.glint_probe_budget =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 1u,
                           whale::renderer::kGlintWorldMaxBudget);
            options.glint_world_budget_set = true;
            options.quality_overrides.glint_probe_budget = options.glint_probe_budget;
            options.glint_world = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-world-far") == 0 && index + 1 < argc) {
            options.glint_world_far =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 1.0f);
            options.glint_world = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-world-motion") == 0 && index + 1 < argc) {
            options.glint_world_motion =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), -2.0f, 2.0f);
        } else if (std::strcmp(argv[index], "--camera-motion") == 0 && index + 1 < argc) {
            options.camera_motion =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), -4.0f, 4.0f);
        } else if (std::strcmp(argv[index], "--glint-quality") == 0) {
            options.glint_quality = true;
            options.glint_adaptive_rays = true;
            options.glint_denoise = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-denoise") == 0) {
            options.glint_denoise = true;
            options.glint = true;
            options.glint_surfaces = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-denoise-debug") == 0) {
            options.glint_denoise_debug = true;
            options.glint_denoise = true;
            options.glint = true;
            options.glint_surfaces = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-local-lights") == 0) {
            options.glint_local_lights = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-local-shadows") == 0) {
            options.glint_local_shadows = true;
            options.glint_local_lights = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-local-shadow-rays") == 0 && index + 1 < argc) {
            options.glint_local_shadows = true;
            options.glint_local_lights = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
            options.glint_local_shadow_max_rays =
                static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--glint-bounce2") == 0) {
            options.glint_bounce2 = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-bounce2-gain") == 0 && index + 1 < argc) {
            const whale::f32 parsed = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
            options.glint_bounce2_gain = whale::renderer::glint_clamp_bounce2_gain(parsed);
            options.glint_bounce2 = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-near-field") == 0) {
            options.glint_near_field = true;
            options.glint_bounce2 = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-near-field-radius") == 0 && index + 1 < argc) {
            const whale::f32 parsed = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
            options.glint_near_field_radius = whale::renderer::glint_clamp_near_field_radius(parsed);
            options.glint_near_field = true;
            options.glint_bounce2 = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-near-field-strength") == 0 && index + 1 < argc) {
            const whale::f32 parsed = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
            options.glint_near_field_strength = whale::renderer::glint_clamp_near_field_strength(parsed);
            options.glint_near_field = true;
            options.glint_bounce2 = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-near-field-depth") == 0) {
            options.glint_near_field_depth = true;
            options.glint_near_field = true;
            options.glint_bounce2 = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-diffuse") == 0) {
            options.glint_diffuse = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-diffuse-weight") == 0 && index + 1 < argc) {
            const whale::f32 parsed = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
            options.glint_diffuse_weight = whale::renderer::glint_clamp_diffuse_weight(parsed);
            options.glint_diffuse = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-diffuse-debug") == 0) {
            options.glint_diffuse_debug = true;
            options.glint_diffuse = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-clamp") == 0 && index + 1 < argc) {
            const auto parsed = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
            options.glint_clamp = whale::renderer::glint_clamp_tightness(parsed);
            options.glint_clamp_set = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-history") == 0 && index + 1 < argc) {
            const auto parsed = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
            options.glint_history = std::clamp(parsed, 0.0f, whale::renderer::kGlintSurfaceMaxHistory);
            options.glint_history_set = true;
            options.glint_denoise = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-adaptive-rays") == 0) {
            options.glint_adaptive_rays = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-hzb") == 0) {
            options.glint_hzb = true;
            options.glint_reflections = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-quality-debug") == 0) {
            options.glint_quality_debug = true;
            options.glint_quality = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-surfaces") == 0) {
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-reflections") == 0) {
            options.glint_reflections = true;
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-surface-debug") == 0 && index + 1 < argc) {
            options.glint_surface_debug = argv[++index];
            options.glint_surfaces = true;
            options.glint = true;
            options.quality_overrides.glint = true;
        } else if (std::strcmp(argv[index], "--glint-reflection-roughness") == 0 && index + 1 < argc) {
            options.glint_reflection_roughness =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 1.0f);
        } else if (std::strcmp(argv[index], "--glint-reflection-intensity") == 0 && index + 1 < argc) {
            options.glint_reflection_intensity =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 4.0f);
        } else if (std::strcmp(argv[index], "--ambient-volumes") == 0 && index + 1 < argc) {
            options.ambient_volumes = true;
            options.ambient_volumes_file = argv[++index];
        } else if (std::strcmp(argv[index], "--ambient-volume-demo") == 0) {
            options.ambient_volumes = true;
            options.ambient_volume_demo = true;
        } else if (std::strcmp(argv[index], "--ambient-volumes-debug") == 0) {
            options.ambient_volumes = true;
            options.ambient_volumes_debug = true;
        } else if (std::strcmp(argv[index], "--cloth") == 0) {
            options.cloth = true;
        } else if (std::strcmp(argv[index], "--cloth-sync") == 0) {
            options.cloth = true;
            options.cloth_sync = true;
        } else if (std::strcmp(argv[index], "--cloth-debug") == 0) {
            options.cloth = true;
            options.cloth_debug = true;
        } else if (std::strcmp(argv[index], "--cloth-wind") == 0 && index + 1 < argc) {
            const char* cursor = argv[++index];
            whale::f32 values[3]{};
            bool parsed = true;
            for (whale::u32 component = 0; component < 3; ++component) {
                char* end = nullptr;
                values[component] = static_cast<whale::f32>(std::strtod(cursor, &end));
                if (end == cursor) {
                    parsed = false;
                    break;
                }
                cursor = end;
                if (*cursor == ',') {
                    ++cursor;
                }
            }
            if (parsed) {
                options.cloth_wind = {values[0], values[1], values[2]};
                options.cloth = true;
            }
        } else if (std::strcmp(argv[index], "--ssao") == 0) {
            options.ssao = true;
            options.quality_overrides.ssao = true;
        } else if (std::strcmp(argv[index], "--ssao-radius") == 0 && index + 1 < argc) {
            options.ssao_radius =
                std::max(0.05f, static_cast<whale::f32>(std::strtod(argv[++index], nullptr)));
        } else if (std::strcmp(argv[index], "--ssao-intensity") == 0 && index + 1 < argc) {
            options.ssao_intensity =
                std::max(0.0f, static_cast<whale::f32>(std::strtod(argv[++index], nullptr)));
        } else if (std::strcmp(argv[index], "--ssr") == 0) {
            options.ssr = true;
            options.quality_overrides.ssr = true;
        } else if (std::strcmp(argv[index], "--ssr-steps") == 0 && index + 1 < argc) {
            options.ssr_steps =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 4u, 32u);
        } else if (std::strcmp(argv[index], "--ssr-hiz") == 0) {
            options.ssr = true;
            options.quality_overrides.ssr = true;
            options.ssr_hiz = true;
        } else if (std::strcmp(argv[index], "--ssr-cone") == 0) {
            options.ssr = true;
            options.quality_overrides.ssr = true;
            options.ssr_cone = true;
        } else if (std::strcmp(argv[index], "--ssr-hiz-start-level") == 0 && index + 1 < argc) {
            options.ssr_hiz_start_level =
                std::min(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)),
                         whale::renderer::kSsrHzbMaxCells);
        } else if (std::strcmp(argv[index], "--ssr-hiz-max-cells") == 0 && index + 1 < argc) {
            options.ssr_hiz_max_cells =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 1u,
                           whale::renderer::kSsrHzbMaxCells);
        } else if (std::strcmp(argv[index], "--ssr-readback") == 0 && index + 1 < argc) {
            options.ssr = true;
            options.quality_overrides.ssr = true;
            options.ssr_readback_dir = argv[++index];
        } else if (std::strcmp(argv[index], "--ssr-readback-frames") == 0 && index + 1 < argc) {
            options.ssr_readback_frames =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 1u, 64u);
        } else if (std::strcmp(argv[index], "--ssr-readback-force-linear") == 0) {
            options.ssr_readback_force_linear = true;
        } else if (std::strcmp(argv[index], "--ssr-no-temporal") == 0) {
            options.ssr = true;
            options.quality_overrides.ssr = true;
            options.ssr_no_temporal = true;
        } else if (std::strcmp(argv[index], "--debug-view") == 0 && index + 1 < argc) {
            options.debug_view =
                std::min(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 13u);
        } else if (std::strcmp(argv[index], "--no-outline") == 0) {
            options.outline = false;
            options.outline_explicit = true;
        } else if (std::strcmp(argv[index], "--no-toon-ramp") == 0) {
            options.toon_ramp = false;
        } else if (std::strcmp(argv[index], "--outline-width") == 0 && index + 1 < argc) {
            options.outline_width =
                std::max(0.0f, static_cast<whale::f32>(std::strtod(argv[++index], nullptr)));
            options.outline_explicit = true;
        } else if (std::strcmp(argv[index], "--outline-threshold") == 0 && index + 1 < argc) {
            options.outline_threshold =
                std::max(0.0f, static_cast<whale::f32>(std::strtod(argv[++index], nullptr)));
            options.outline_explicit = true;
        } else if (std::strcmp(argv[index], "--outline-mode") == 0 && index + 1 < argc) {
            const char* value = argv[++index];
            whale::renderer::OutlineMode mode = whale::renderer::OutlineMode::Depth;
            if (!whale::renderer::parse_outline_mode(value, mode)) {
                std::fprintf(stderr, "invalid --outline-mode '%s' (off|depth|stencil|both)\n", value);
                options.invalid = true;
            } else {
                options.outline_mode = mode;
                options.outline_mode_explicit = true;
                options.outline = mode != whale::renderer::OutlineMode::Off;
                options.outline_explicit = true;
            }
        } else if (std::strcmp(argv[index], "--outline-normal-threshold") == 0 && index + 1 < argc) {
            options.outline_normal_threshold =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 10.0f);
            options.outline_explicit = true;
        } else if (std::strcmp(argv[index], "--shadow-banding") == 0 && index + 1 < argc) {
            options.shadow_banding_override =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 1.0f);
        } else if (std::strcmp(argv[index], "--outline-color") == 0 && index + 3 < argc) {
            options.outline_color = {static_cast<whale::f32>(std::strtod(argv[++index], nullptr)),
                                     static_cast<whale::f32>(std::strtod(argv[++index], nullptr)),
                                     static_cast<whale::f32>(std::strtod(argv[++index], nullptr))};
            options.outline_explicit = true;
        } else if (std::strcmp(argv[index], "--time-of-day") == 0 && index + 1 < argc) {
            options.time_of_day =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 23.999f);
        } else if (std::strcmp(argv[index], "--latitude") == 0 && index + 1 < argc) {
            options.latitude =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), -80.0f, 80.0f);
        } else if (std::strcmp(argv[index], "--sky-intensity") == 0 && index + 1 < argc) {
            options.sky_intensity =
                std::max(0.0f, static_cast<whale::f32>(std::strtod(argv[++index], nullptr)));
        } else if (std::strcmp(argv[index], "--no-fog") == 0) {
            options.fog = false;
        } else if (std::strcmp(argv[index], "--no-volumetric-fog") == 0) {
            options.volumetric_fog = false;
            options.quality_overrides.volumetric_fog = false;
        } else if (std::strcmp(argv[index], "--fog-density") == 0 && index + 1 < argc) {
            options.fog_density =
                std::max(0.0f, static_cast<whale::f32>(std::strtod(argv[++index], nullptr)));
        } else if (std::strcmp(argv[index], "--fog-height") == 0 && index + 1 < argc) {
            options.fog_height = std::max(1.0f, static_cast<whale::f32>(std::strtod(argv[++index], nullptr)));
        } else if (std::strcmp(argv[index], "--fog-distance") == 0 && index + 1 < argc) {
            options.fog_distance =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 10.0f, 1000.0f);
        } else if (std::strcmp(argv[index], "--fog-anisotropy") == 0 && index + 1 < argc) {
            options.fog_anisotropy =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), -0.9f, 0.9f);
        } else if (std::strcmp(argv[index], "--local-fog") == 0) {
            options.local_fog = true;
        } else if (std::strcmp(argv[index], "--local-fog-calibrate") == 0) {
            options.local_fog = true;
            options.local_fog_calibrate = true;
        } else if (std::strcmp(argv[index], "--clouds") == 0) {
            options.clouds = true;
        } else if (std::strcmp(argv[index], "--no-clouds") == 0) {
            options.clouds = false;
        } else if (std::strcmp(argv[index], "--cloud-coverage") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_coverage =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 1.0f);
        } else if (std::strcmp(argv[index], "--cloud-density") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_density =
                std::max(0.0f, static_cast<whale::f32>(std::strtod(argv[++index], nullptr)));
        } else if (std::strcmp(argv[index], "--cloud-bottom-km") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_bottom_km =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 100.0f);
        } else if (std::strcmp(argv[index], "--cloud-height-km") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_height_km =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.1f, 100.0f);
        } else if (std::strcmp(argv[index], "--cloud-distance-m") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_distance_m =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 100.0f, 100000.0f);
        } else if (std::strcmp(argv[index], "--cloud-wind") == 0 && index + 2 < argc) {
            options.clouds = true;
            options.cloud_wind_x = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
            options.cloud_wind_z = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(argv[index], "--cloud-noise-texture") == 0) {
            options.clouds = true;
            options.cloud_noise_texture = true;
        } else if (std::strcmp(argv[index], "--cloud-per-sample-transmittance") == 0) {
            options.clouds = true;
            options.cloud_per_sample_transmittance = true;
        } else if (std::strcmp(argv[index], "--cloud-second-light") == 0) {
            options.clouds = true;
            options.cloud_second_light = true;
        } else if (std::strcmp(argv[index], "--second-light-elevation") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_second_light = true;
            options.second_light_elevation_degrees =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), -89.0f, 89.0f);
        } else if (std::strcmp(argv[index], "--second-light-azimuth") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_second_light = true;
            options.second_light_azimuth_degrees =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 360.0f);
        } else if (std::strcmp(argv[index], "--second-light-illuminance") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_second_light = true;
            options.second_light_illuminance =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 100.0f);
        } else if (std::strcmp(argv[index], "--second-light-scale") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_second_light = true;
            options.second_light_scale =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 10.0f);
        } else if (std::strcmp(argv[index], "--cloud-local-lights") == 0) {
            options.clouds = true;
            options.cloud_local_lights = true;
        } else if (std::strcmp(argv[index], "--cloud-local-lights-max") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_local_lights = true;
            const unsigned long value = std::strtoul(argv[++index], nullptr, 10);
            options.cloud_local_lights_max =
                static_cast<whale::u32>(std::clamp<unsigned long>(value, 1ul, 4ul));
        } else if (std::strcmp(argv[index], "--cloud-local-lights-shadow-samples") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_local_lights = true;
            options.cloud_local_lights_shadow_samples =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 32.0f);
        } else if (std::strcmp(argv[index], "--cloud-distant-sky-light") == 0) {
            options.clouds = true;
            options.cloud_distant_sky_light = true;
        } else if (std::strcmp(argv[index], "--cloud-distant-sky-light-altitude") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_distant_sky_light = true;
            options.cloud_distant_sky_light_altitude_km =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 60.0f);
        } else if (std::strcmp(argv[index], "--cloud-ground-contribution") == 0) {
            options.clouds = true;
            options.cloud_ground_contribution = true;
        } else if (std::strcmp(argv[index], "--cloud-ground-albedo") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_ground_contribution = true;
            options.cloud_ground_albedo =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 1.0f);
        } else if (std::strcmp(argv[index], "--cloud-shadows") == 0) {
            options.clouds = true;
            options.cloud_shadows = true;
        } else if (std::strcmp(argv[index], "--no-cloud-shadows") == 0) {
            options.cloud_shadows = false;
        } else if (std::strcmp(argv[index], "--cloud-shadow-strength") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_shadows = true;
            options.cloud_shadow_strength =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 1.0f);
        } else if (std::strcmp(argv[index], "--cloud-shadow-extent-km") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_shadows = true;
            options.cloud_shadow_extent_km =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 1.0f, 500.0f);
        } else if (std::strcmp(argv[index], "--cloud-shadow-resolution") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_shadows = true;
            const unsigned long value = std::strtoul(argv[++index], nullptr, 10);
            options.cloud_shadow_resolution =
                static_cast<whale::u32>(std::clamp<unsigned long>(value, 16ul, 2048ul));
        } else if (std::strcmp(argv[index], "--cloud-shadow-depth-bias-km") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_shadows = true;
            options.cloud_shadow_depth_bias_km =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), -10.0f, 10.0f);
        } else if (std::strcmp(argv[index], "--cloud-shadow-spatial") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_shadows = true;
            const unsigned long value = std::strtoul(argv[++index], nullptr, 10);
            options.cloud_shadow_spatial =
                static_cast<whale::u32>(std::clamp<unsigned long>(value, 0ul, 4ul));
        } else if (std::strcmp(argv[index], "--cloud-shadow-temporal-weight") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_shadows = true;
            options.cloud_shadow_temporal_weight =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 1.0f);
        } else if (std::strcmp(argv[index], "--cloud-sky-ao") == 0) {
            options.clouds = true;
            options.cloud_sky_ao = true;
        } else if (std::strcmp(argv[index], "--no-cloud-sky-ao-filtering") == 0) {
            options.cloud_sky_ao_filtering = false;
        } else if (std::strcmp(argv[index], "--cloud-sky-ao-strength") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_sky_ao = true;
            options.cloud_sky_ao_strength =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 1.0f);
        } else if (std::strcmp(argv[index], "--cloud-sky-ao-extent-km") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_sky_ao = true;
            options.cloud_sky_ao_extent_km =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 1.0f, 500.0f);
        } else if (std::strcmp(argv[index], "--cloud-sky-ao-resolution") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_sky_ao = true;
            const unsigned long value = std::strtoul(argv[++index], nullptr, 10);
            options.cloud_sky_ao_resolution =
                static_cast<whale::u32>(std::clamp<unsigned long>(value, 16ul, 2048ul));
        } else if (std::strcmp(argv[index], "--cloud-sky-ao-aperture") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_sky_ao = true;
            options.cloud_sky_ao_aperture =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 1.0f);
        } else if (std::strcmp(argv[index], "--cloud-sky-ao-trace-samples") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_sky_ao = true;
            const unsigned long value = std::strtoul(argv[++index], nullptr, 10);
            options.cloud_sky_ao_trace_samples =
                static_cast<whale::u32>(std::clamp<unsigned long>(value, 1ul, 128ul));
        } else if (std::strcmp(argv[index], "--cloud-sky-ao-snap-km") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_sky_ao = true;
            options.cloud_sky_ao_snap_km =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 100.0f);
        } else if (std::strcmp(argv[index], "--skylight-cloud-ao") == 0) {
 // the reference's bCloudAmbientOcclusion: the component flag alone turns the
 // lane on, exactly like the SkyLight checkbox does.
            options.clouds = true;
            options.cloud_sky_ao = true;
            options.skylight_cloud_ao = true;
        } else if (std::strcmp(argv[index], "--skylight-extent-km") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_sky_ao = true;
            options.skylight_cloud_ao = true;
            options.skylight_extent_km =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.001f, 500.0f);
        } else if (std::strcmp(argv[index], "--skylight-strength") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_sky_ao = true;
            options.skylight_cloud_ao = true;
            options.skylight_strength =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 1.0f);
        } else if (std::strcmp(argv[index], "--skylight-resolution-scale") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_sky_ao = true;
            options.skylight_cloud_ao = true;
            options.skylight_resolution_scale =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 8.0f);
        } else if (std::strcmp(argv[index], "--skylight-aperture") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_sky_ao = true;
            options.skylight_cloud_ao = true;
            options.skylight_aperture =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 1.0f);
        } else if (std::strcmp(argv[index], "--no-cloud-sky-ao-multiscatter") == 0) {
            options.cloud_sky_ao_multiscatter = false;
        } else if (std::strcmp(argv[index], "--cloud-sky-ao-multiscatter-factor") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_sky_ao = true;
            options.cloud_sky_ao_multiscatter = true;
            options.cloud_sky_ao_multiscatter_factor =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 100.0f);
        } else if (std::strcmp(argv[index], "--cloud-sky-ao-multiscatter-samples") == 0 && index + 1 < argc) {
            options.clouds = true;
            options.cloud_sky_ao = true;
            options.cloud_sky_ao_multiscatter = true;
            const unsigned long value = std::strtoul(argv[++index], nullptr, 10);
            options.cloud_sky_ao_multiscatter_samples =
                static_cast<whale::u32>(std::clamp<unsigned long>(value, 1ul, 64ul));
        } else if (std::strcmp(argv[index], "--cloud-sky-ao-multiscatter-high-quality") == 0) {
            options.clouds = true;
            options.cloud_sky_ao = true;
            options.cloud_sky_ao_multiscatter = true;
            options.cloud_sky_ao_multiscatter_high_quality = true;
        } else if (std::strcmp(argv[index], "--profile") == 0) {
            options.profile = true;
        } else if (std::strcmp(argv[index], "--profile-csv") == 0 && index + 1 < argc) {
            options.profile = true;
            options.profile_csv = argv[++index];
        } else if (std::strcmp(argv[index], "--no-bloom") == 0) {
            options.bloom = false;
            options.quality_overrides.bloom = false;
        } else if (std::strcmp(argv[index], "--bloom-threshold") == 0 && index + 1 < argc) {
            options.bloom_threshold = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(argv[index], "--bloom-strength") == 0 && index + 1 < argc) {
            options.bloom_strength = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(argv[index], "--no-auto-exposure") == 0) {
            options.auto_exposure = false;
        } else if (std::strcmp(argv[index], "--exposure-readback") == 0) {
            options.exposure_readback = true;
        } else if (std::strcmp(argv[index], "--exposure-key") == 0 && index + 1 < argc) {
            options.exposure_key = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(argv[index], "--exposure-compensation") == 0 && index + 1 < argc) {
            options.exposure_compensation = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
            options.exposure_compensation_explicit = true;
        } else if (std::strcmp(argv[index], "--ev100") == 0 && index + 1 < argc) {
            options.ev100 = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
            options.ev100_set = true;
        } else if (std::strcmp(argv[index], "--auto-exposure-percentile") == 0 && index + 1 < argc) {
            options.auto_exposure_percentile = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
            options.auto_exposure_percentile_set = true;
        } else if (std::strcmp(argv[index], "--exposure-speed-up") == 0 && index + 1 < argc) {
            options.exposure_speed_up = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(argv[index], "--exposure-speed-down") == 0 && index + 1 < argc) {
            options.exposure_speed_down = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(argv[index], "--tonemap") == 0 && index + 1 < argc) {
            options.tonemap = argv[++index];
            options.tonemap_operator_explicit = true;
        } else if (std::strcmp(argv[index], "--tonemap-exposure") == 0 && index + 1 < argc) {
            options.tonemap_exposure = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
            options.tonemap_exposure_explicit = true;
        } else if (std::strcmp(argv[index], "--tonemap-white-point") == 0 && index + 1 < argc) {
            options.tonemap_white_point = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
            options.tonemap_white_explicit = true;
        } else if (std::strcmp(argv[index], "--tonemap-dither") == 0) {
            options.tonemap_dither = true;
        } else if (std::strcmp(argv[index], "--color-chart") == 0) {
            options.color_chart = true;
        } else if (std::strcmp(argv[index], "--no-taa") == 0) {
            options.taa = false;
            options.quality_overrides.taa = false;
        } else if (std::strcmp(argv[index], "--taa-sharpen") == 0 && index + 1 < argc) {
            options.taa_sharpen = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(argv[index], "--rivet") == 0) {
            options.rivet = true;
            options.quality_overrides.rivet = true;
        } else if (std::strcmp(argv[index], "--rivet-scale") == 0 && index + 1 < argc) {
            options.rivet_scale =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 1.0f, 4.0f);
            options.quality_overrides.rivet_scale = options.rivet_scale;
        } else if (std::strcmp(argv[index], "--render-scale") == 0 && index + 1 < argc) {
            options.render_scale =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.25f, 1.0f);
            options.quality_overrides.render_scale = options.render_scale;
        } else if (std::strcmp(argv[index], "--rivet-sharpness") == 0 && index + 1 < argc) {
            options.rivet_sharpness =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 1.0f);
            options.rivet_sharpness_set = true;
        } else if (std::strcmp(argv[index], "--rivet-mode") == 0 && index + 1 < argc) {
            const char* mode = argv[++index];
            if (std::strcmp(mode, "performance") == 0 || std::strcmp(mode, "perf") == 0) {
                options.rivet_quality = whale::renderer::rivet::RivetQuality::Performance;
            } else if (std::strcmp(mode, "quality") == 0) {
                options.rivet_quality = whale::renderer::rivet::RivetQuality::Quality;
            } else if (std::strcmp(mode, "balanced") == 0) {
                options.rivet_quality = whale::renderer::rivet::RivetQuality::Balanced;
            } else {
                WHALE_LOG_ERROR("app", "unknown --rivet-mode '{}' (performance|balanced|quality)", mode);
                options.invalid = true;
            }
        } else if (std::strcmp(argv[index], "--rivet-debug") == 0 && index + 1 < argc) {
 // 4 is the v2 history-confidence view, 5 the COP candidate mask.
            options.rivet_debug =
                std::min(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 5u);
        } else if (std::strcmp(argv[index], "--rivet-hud") == 0) {
            options.rivet_hud = true;
        } else if (std::strcmp(argv[index], "--rivet-ghost") == 0) {
            options.rivet_ghost = true;
        } else if (std::strcmp(argv[index], "--rivet-thin") == 0) {
            options.rivet_thin = true;
        } else if (std::strcmp(argv[index], "--rivet-cop") == 0) {
            options.rivet_cop = true;
        } else if (std::strcmp(argv[index], "--rivet-cop-radius") == 0 && index + 1 < argc) {
            options.rivet_cop_radius =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 1u, 2u);
        } else if (std::strcmp(argv[index], "--rivet-cop-debug") == 0) {
            options.rivet_cop_debug = true;
            options.rivet_cop = true;
        } else if (std::strcmp(argv[index], "--post-all") == 0) {
            options.post.mask = whale::renderer::kPostEffectAll;
            options.post_explicit = true;
        } else if (std::strcmp(argv[index], "--post-none") == 0) {
            options.post.mask = 0;
            options.post_explicit = true;
        } else if (std::strcmp(argv[index], "--post-motion-blur") == 0) {
            options.post.mask |=
                whale::renderer::post_effect_bit(whale::renderer::PostStackEffect::MotionBlur);
            options.post_explicit = true;
        } else if (std::strcmp(argv[index], "--post-dof") == 0) {
            options.post.mask |=
                whale::renderer::post_effect_bit(whale::renderer::PostStackEffect::DepthOfField);
            options.post_explicit = true;
        } else if (std::strcmp(argv[index], "--post-grade") == 0) {
            options.post.mask |= whale::renderer::post_effect_bit(whale::renderer::PostStackEffect::Grading);
            options.post_explicit = true;
        } else if (std::strcmp(argv[index], "--post-vignette") == 0) {
            options.post.mask |= whale::renderer::post_effect_bit(whale::renderer::PostStackEffect::Vignette);
            options.post_explicit = true;
        } else if (std::strcmp(argv[index], "--post-grain") == 0) {
            options.post.mask |=
                whale::renderer::post_effect_bit(whale::renderer::PostStackEffect::FilmGrain);
            options.post_explicit = true;
        } else if (std::strcmp(argv[index], "--post-sharpen") == 0) {
            options.post.mask |= whale::renderer::post_effect_bit(whale::renderer::PostStackEffect::Sharpen);
            options.post_explicit = true;
        } else if (std::strcmp(argv[index], "--post-sharpen-strength") == 0 && index + 1 < argc) {
            options.post.sharpen =
                std::clamp(static_cast<whale::f32>(std::strtod(argv[++index], nullptr)), 0.0f, 1.0f);
            options.post_explicit = true;
        } else if (std::strcmp(argv[index], "--post-toggle") == 0 && index + 1 < argc) {
            options.post_toggle = argv[++index];
            options.post_explicit = true;
        } else if (std::strcmp(argv[index], "--headless") == 0) {
            options.headless = true;
        } else if (std::strcmp(argv[index], "--gpu-skin") == 0) {
            options.gpu_skin = true;
        } else if (std::strcmp(argv[index], "--anim-ik") == 0) {
            options.anim_ik = true;
        } else if (std::strcmp(argv[index], "--anim-foot") == 0) {
            options.anim_foot = true;
        } else if (std::strcmp(argv[index], "--anim-foot-trace") == 0) {
            options.anim_foot = true;
            options.anim_foot_trace = true;
        } else if (std::strcmp(argv[index], "--deterministic") == 0) {
            options.deterministic = true;
        } else if (std::strcmp(argv[index], "--golden") == 0 && index + 1 < argc) {
            options.golden_reference = argv[++index];
        } else if (std::strcmp(argv[index], "--update-golden") == 0) {
            options.update_golden = true;
        } else if (std::strcmp(argv[index], "--diff-out") == 0 && index + 1 < argc) {
            options.diff_output = argv[++index];
        } else if (std::strcmp(argv[index], "--pixel-tolerance") == 0 && index + 1 < argc) {
            options.pixel_tolerance =
                std::min(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 255u);
        } else if (std::strcmp(argv[index], "--max-bad-pixel-ratio") == 0 && index + 1 < argc) {
            options.max_bad_pixel_ratio = std::clamp(std::strtod(argv[++index], nullptr), 0.0, 1.0);
        } else if (std::strcmp(argv[index], "--min-ssim") == 0 && index + 1 < argc) {
            options.min_ssim = std::clamp(std::strtod(argv[++index], nullptr), 0.0, 1.0);
        } else if (std::strcmp(argv[index], "--cooked") == 0 && index + 1 < argc) {
            options.cooked = argv[++index];
        } else if (std::strcmp(argv[index], "--strata") == 0) {
            options.strata = true;
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-synthetic") == 0) {
            options.strata = true;
            options.strata_synthetic = true;
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-pages") == 0) {
            options.strata = true;
            options.strata_pages = true;
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-geometry-pages") == 0) {
            options.strata = true;
            options.strata_pages = true;
            options.strata_geometry_pages = true;
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-transparent-page") == 0) {
            options.strata = true;
            options.strata_pages = true;
            options.strata_geometry_pages = true;
            options.strata_transparent_page = true;
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-prev-palette") == 0) {
            options.strata = true;
            options.strata_pages = true;
            options.strata_geometry_pages = true;
            options.strata_prev_palette = true;
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-geometry-budget") == 0 && index + 1 < argc) {
            options.strata = true;
            options.strata_pages = true;
            options.strata_geometry_pages = true;
            options.strata_geometry_budget_mb = std::max(0.0, std::strtod(argv[++index], nullptr));
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-pages-debug") == 0) {
            options.strata = true;
            options.strata_pages = true;
            options.strata_pages_debug = true;
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-page-requests") == 0) {
            options.strata = true;
            options.strata_pages = true;
            options.strata_page_requests = true;
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-page-request-interval") == 0 && index + 1 < argc) {
            options.strata = true;
            options.strata_pages = true;
            options.strata_page_requests = true;
            options.quality_overrides.strata = true;
            options.strata_page_request_interval =
                static_cast<whale::u32>(std::max(1.0, std::strtod(argv[++index], nullptr)));
        } else if (std::strcmp(argv[index], "--strata-pages-budget") == 0 && index + 1 < argc) {
            options.strata = true;
            options.strata_pages = true;
            options.strata_pages_budget_mb =
                std::max(0.25, static_cast<whale::f64>(std::strtod(argv[++index], nullptr)));
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--scene-cull") == 0) {
            options.scene_cull = true;
        } else if (std::strcmp(argv[index], "--strata-hzb") == 0) {
            options.strata = true;
            options.strata_hzb = true;
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-hzb-half") == 0) {
            options.strata = true;
            options.strata_hzb = true;
            options.strata_hzb_half = true;
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-hzb-full") == 0) {
            options.strata = true;
            options.strata_hzb = true;
            options.strata_hzb_half = false;
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-hzb-no-repair") == 0) {
            options.strata = true;
            options.strata_hzb = true;
            options.strata_hzb_repair = false;
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-instances") == 0 && index + 1 < argc) {
            options.strata = true;
            options.strata_instances =
                static_cast<whale::u32>(std::max(0L, std::strtol(argv[++index], nullptr, 10)));
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-hzb-dynamic") == 0) {
            options.strata = true;
            options.strata_hzb = true;
            options.strata_hzb_dynamic = true;
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-hzb-demo") == 0) {
            options.strata = true;
            options.strata_hzb = true;
            options.strata_hzb_demo = true;
            options.quality_overrides.strata = true;
        } else if (std::strcmp(argv[index], "--strata-census-frame") == 0 && index + 1 < argc) {
            options.strata_census_frame =
                static_cast<whale::u32>(std::max(0L, std::strtol(argv[++index], nullptr, 10)));
        } else if (std::strcmp(argv[index], "--strata-census-csv") == 0 && index + 1 < argc) {
            options.strata_census_csv = argv[++index];
        } else if (std::strcmp(argv[index], "--strata-error-px") == 0 && index + 1 < argc) {
            options.strata_error_px =
                std::max(0.01f, static_cast<whale::f32>(std::strtod(argv[++index], nullptr)));
            options.quality_overrides.strata_error_px = options.strata_error_px;
        } else if (std::strcmp(argv[index], "--strata-sw") == 0) {
            options.strata_sw = true;
        } else if (std::strcmp(argv[index], "--strata-sw-gbuffer") == 0) {
            options.strata_sw = true;
            options.strata_sw_gbuffer = true;
 // The GBuffer path needs the deterministic fixture so the visible triangles are the
 // ones the mesh path can draw for A/B. It also selects the head-on camera.
            options.strata_sw_ab = true;
        } else if (std::strcmp(argv[index], "--strata-sw-ab") == 0) {
            options.strata_sw_ab = true;
        } else if (std::strcmp(argv[index], "--strata-sw-skin") == 0) {
 // Selects the fixture only; the visibility run still opts in with --strata-sw and
 // --strata-sw-gbuffer. The mesh reference run must not create the debug preview.
            options.strata_sw_ab = true;
            options.strata_sw_skin = true;
        } else if (std::strcmp(argv[index], "--strata-sw-skin-alpha") == 0) {
 // Skinned cutout variant of the A/B fixture. The item keeps the two-bone palette
 // and the world-position offset and adds the hole alpha mask, so the deferred
 // GBuffer draws it through the ALPHA_MASK permutation (flat or paged).
            options.strata_sw_ab = true;
            options.strata_sw_skin = true;
            options.strata_sw_skin_alpha = true;
        } else if (std::strcmp(argv[index], "--strata-sw-res") == 0 && index + 1 < argc) {
            const char* text = argv[++index];
            char* end = nullptr;
            const unsigned long sw_width = std::strtoul(text, &end, 10);
            unsigned long sw_height = 0;
            if (end != text && (*end == 'x' || *end == 'X')) {
                const char* height_text = end + 1;
                char* height_end = nullptr;
                sw_height = std::strtoul(height_text, &height_end, 10);
                if (height_end != height_text && *height_end == '\0') {
                    options.strata_sw = true;
                    options.strata_sw_width = static_cast<whale::u32>(sw_width);
                    options.strata_sw_height = static_cast<whale::u32>(sw_height);
                }
            }
            if (!options.strata_sw || options.strata_sw_width == 0u || options.strata_sw_height == 0u) {
                options.strata_sw_width = 0u;
                options.strata_sw_height = 0u;
                WHALE_LOG_WARN("app", "--strata-sw-res expects WxH; using the output extent");
            }
        } else if (std::strcmp(argv[index], "--strata-sw-mode") == 0 && index + 1 < argc) {
            options.strata_sw = true;
            const char* mode = argv[++index];
            if (std::strcmp(mode, "clusters") == 0) {
                options.strata_sw_mode = whale::renderer::strata::kStrataSwResolveClusters;
            } else if (std::strcmp(mode, "depth") == 0) {
                options.strata_sw_mode = whale::renderer::strata::kStrataSwResolveDepth;
            } else {
                options.strata_sw_mode = whale::renderer::strata::kStrataSwResolveTriangles;
            }
        } else if (std::strcmp(argv[index], "--vtex") == 0) {
            options.vtex = true;
        } else if (std::strcmp(argv[index], "--vtex-debug") == 0) {
            options.vtex = true;
            options.vtex_debug = true;
 // Optional view id: `--vtex-debug 5` selects the page heat map.
 // The bare flag keeps the legacy split view.
            if (index + 1 < argc && std::isdigit(static_cast<unsigned char>(argv[index + 1][0])) != 0) {
                options.vtex_debug_view = static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10));
            }
        } else if (std::strcmp(argv[index], "--vtex-aniso") == 0 && index + 1 < argc) {
            options.vtex = true;
            options.vtex_aniso = std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)),
                                            1u, whale::asset::kVtexMaxAnisoTaps);
        } else if (std::strcmp(argv[index], "--vtex-file") == 0 && index + 1 < argc) {
            options.vtex = true;
            options.vtex_file = argv[++index];
        } else if (std::strcmp(argv[index], "--vtex-budget-mb") == 0 && index + 1 < argc) {
            options.vtex_budget_mb = std::clamp(std::strtod(argv[++index], nullptr), 0.02, 4096.0);
        } else if (std::strcmp(argv[index], "--vtex-uploads") == 0 && index + 1 < argc) {
            options.vtex_uploads =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 1u, 1024u);
        } else if (std::strcmp(argv[index], "--vtex-tile") == 0 && index + 1 < argc) {
            options.vtex_tile =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 4u, 64u);
        } else if (std::strcmp(argv[index], "--vtex-surfaces") == 0 && index + 1 < argc) {
            options.vtex_surfaces =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 1u, 2u);
        } else if (std::strcmp(argv[index], "--lamina") == 0) {
            options.lamina = true;
        } else if (std::strcmp(argv[index], "--lamina-debug") == 0) {
            options.lamina = true;
            options.lamina_debug = true;
        } else if (std::strcmp(argv[index], "--lamina-closures") == 0) {
            options.lamina = true;
            options.lamina_closures = true;
        } else if (std::strcmp(argv[index], "--lamina-layers") == 0 && index + 1 < argc) {
            options.lamina = true;
            options.lamina_closures = true;
            options.lamina_layers =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 1u, 4u);
        } else if (std::strcmp(argv[index], "--bindless") == 0) {
            options.bindless = true;
        } else if (std::strcmp(argv[index], "--bindless-capacity") == 0 && index + 1 < argc) {
            options.bindless_capacity =
                std::clamp(static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10)), 2u, 4096u);
        } else if (std::strcmp(argv[index], "--help") == 0) {
            std::printf(
                "usage: whale_pbr [--frames N] [--validation|--no-validation] "
                "[--preset low|medium|high|ultra|custom] "
                "[--preset-base low|medium|high|ultra] [--render-scale F] "
                "[--resize-stress] [--no-dynamic] [--shadow-off] [--freeze-cascades] [--cache-cascades] "
                "[--debug-shadow-factor] [--debug-shadow-cascades] [--debug-shadow-map] "
                "[--cascades 1..4] "
                "[--shadow-resolution N] [--shadow-normal-bias F] "
                "[--shadow-constant-bias F] [--shadow-pcss] [--shadow-softness F] "
                "[--shadow-blocker-samples N] [--shadow-filter-samples N] "
                "[--umbra] [--umbra-debug] [--umbra-pages N] "
                "[--profile] [--profile-csv out.csv] "
                "[--no-bloom] [--bloom-threshold F] [--bloom-strength F] "
                "[--no-auto-exposure] [--exposure-readback] [--exposure-key F] "
                "[--exposure-compensation F] [--no-taa] [--taa-sharpen F] "
                "[--ev100 F] [--auto-exposure-percentile F] "
                "[--exposure-speed-up F] [--exposure-speed-down F] "
                "[--tonemap aces|agx|neutral] [--tonemap-exposure F] "
                "[--tonemap-white-point F] [--tonemap-dither] [--color-chart] "
                "[--rivet] [--rivet-scale F] [--rivet-mode NAME] [--rivet-sharpness F] "
                "[--rivet-debug N] "
                "[--rivet-hud] [--rivet-ghost] [--rivet-thin] "
                "[--rivet-cop] [--rivet-cop-radius N] [--rivet-cop-debug] "
                "[--headless] [--deterministic] [--gpu-skin] [--anim-ik] [--anim-foot] "
                "[--anim-foot-trace] "
                "[--frames-in-flight 2|3] "
                "[--width N] [--height N] "
                "[--dump-frame out.png] [--golden ref.png] [--update-golden] "
                "[--graph-dot graph.dot] [--camera-motion F] "
                "[--diff-out diff.png] [--pixel-tolerance N] "
                "[--max-bad-pixel-ratio F] [--min-ssim F] "
                "[--toon] [--style anime|realistic|hybrid|path.whalestyle] "
                "[--style-capture out.png] "
                "[--no-outline] [--no-toon-ramp] [--outline-width F] "
                "[--outline-threshold F] [--outline-normal-threshold F] "
                "[--outline-mode off|depth|stencil|both] [--outline-color R G B] "
                "[--shadow-banding F] "
                "[--deferred] [--debug-view N] [--courtyard] [--decals] "
                "[--ember] [--ember-debug] [--ember-lit] [--ember-shadow-debug] "
                "[--ember-sdf-mesh] [--ember-light-budget N] "
                "[--glint] [--gi-probes] [--glint-bounds x0,y0,z0,x1,y1,z1] "
                "[--async-compute] "
                "[--glint-intensity F] [--glint-rays N] [--glint-probe-budget N] "
                "[--glint-hysteresis F] "
                "[--glint-world] [--glint-world-radius F] [--glint-world-budget N] "
                "[--glint-world-far F] [--glint-world-motion F] "
                "[--glint-quality] [--glint-denoise] [--glint-denoise-debug] "
                "[--glint-clamp F] [--glint-history F] [--glint-adaptive-rays] "
                "[--glint-hzb] [--glint-quality-debug] "
                "[--glint-surfaces] [--glint-local-lights] [--glint-local-shadows] "
                "[--glint-local-shadow-rays N] [--glint-reflections] "
                "[--glint-diffuse] [--glint-diffuse-weight F] [--glint-diffuse-debug] "
                "[--ambient-volumes file] [--ambient-volume-demo] [--ambient-volumes-debug] "
                "[--glint-reflection-roughness F] [--glint-reflection-intensity F] "
                "[--glint-surface-debug cards|pages|radiosity|reflection|denoise] "
                "[--lux] [--lux-budget N] [--lux-light-budget N] [--lux-samples 1|2|4|8] "
                "[--lux-count N] [--lux-debug] [--lux-shadows] [--lux-shadow-pages N] "
                "[--lux-shadow-debug] "
                "[--ssao] [--ssao-radius F] [--ssao-intensity F] "
                "[--ssr] [--ssr-steps N] [--ssr-hiz] [--ssr-cone] "
                "[--ssr-hiz-start-level N] "
                "[--ssr-hiz-max-cells N] [--ssr-no-temporal] [--ssr-readback dir] "
                "[--ssr-readback-frames N] [--ssr-readback-force-linear] "
                "[--post-all] [--post-none] [--post-motion-blur] [--post-dof] "
                "[--post-grade] [--post-vignette] [--post-grain] [--post-sharpen] "
                "[--post-sharpen-strength F] [--post-toggle <name>] "
                "[--cloth] [--cloth-sync] [--cloth-debug] [--cloth-wind X,Y,Z] "
                "[--time-of-day H] [--latitude DEG] [--sky-intensity F] "
                "[--no-fog] [--no-volumetric-fog] [--fog-density F] "
                "[--fog-height M] [--fog-distance M] [--fog-anisotropy F] "
                "[--local-fog] [--local-fog-calibrate] "
                "[--clouds] [--no-clouds] [--cloud-coverage F] [--cloud-density F] "
                "[--cloud-bottom-km F] [--cloud-height-km F] [--cloud-distance-m M] "
                "[--cloud-wind X Z] [--cloud-noise-texture] "
                "[--cloud-per-sample-transmittance] "
                "[--cloud-second-light] [--second-light-elevation F] "
                "[--second-light-azimuth F] [--second-light-illuminance F] "
                "[--second-light-scale F] "
                "[--cloud-local-lights] [--cloud-local-lights-max N] "
                "[--cloud-local-lights-shadow-samples F] "
                "[--cloud-distant-sky-light] [--cloud-distant-sky-light-altitude F] "
                "[--cloud-ground-contribution] [--cloud-ground-albedo F] "
                "[--cloud-shadows] [--no-cloud-shadows] "
                "[--cloud-shadow-strength F] [--cloud-shadow-extent-km F] "
                "[--cloud-shadow-resolution N] [--cloud-shadow-depth-bias-km F] "
                "[--cloud-shadow-spatial N] [--cloud-shadow-temporal-weight F] "
                "[--cloud-sky-ao] [--no-cloud-sky-ao-filtering] "
                "[--cloud-sky-ao-strength F] [--cloud-sky-ao-extent-km F] "
                "[--cloud-sky-ao-resolution N] [--cloud-sky-ao-aperture F] "
                "[--cloud-sky-ao-trace-samples N] [--cloud-sky-ao-snap-km F] "
                "[--skylight-cloud-ao] [--skylight-extent-km F] [--skylight-strength F] "
                "[--skylight-resolution-scale F] [--skylight-aperture F] "
                "[--no-cloud-sky-ao-multiscatter] "
                "[--cloud-sky-ao-multiscatter-factor F] "
                "[--cloud-sky-ao-multiscatter-samples N] "
                "[--cloud-sky-ao-multiscatter-high-quality] "
                "[--cooked <dir|pak>] [--strata] [--strata-hzb] [--strata-synthetic] "
                "[--strata-pages] [--strata-pages-budget MB] [--strata-pages-debug] "
                "[--strata-geometry-pages] [--strata-prev-palette] [--strata-transparent-page] "
                "[--strata-geometry-budget MB] "
                "[--strata-hzb-half] [--strata-hzb-full] [--strata-hzb-no-repair] "
                "[--strata-hzb-demo] [--strata-hzb-dynamic] [--strata-instances N] "
                "[--strata-census-frame N] [--strata-census-csv path] "
                "[--strata-error-px F] [--strata-sw] [--strata-sw-res WxH] "
                "[--strata-sw-mode triangles|clusters|depth] [--strata-sw-gbuffer] "
                "[--strata-sw-ab] [--strata-sw-skin] [--strata-sw-skin-alpha] "
                "[--vtex] [--vtex-debug [0|1|2|5]] [--vtex-aniso 1|2|4|8] "
                "[--vtex-file path.kvtex] [--vtex-budget-mb N] "
                "[--vtex-uploads N] [--vtex-tile N] [--vtex-surfaces 1|2] [--lamina] "
                "[--lamina-closures] [--lamina-layers 1..4] [--lamina-debug] "
                "[--bindless] [--bindless-capacity N]\n"
                "bench: --bench [--frames N] [--warmup N] [--scene pbr|neutral|empty] "
                "[--width N --height N] [--quality low|medium|high] [--seed N] "
                "[--csv out.csv] [--json out.json] [--baseline baseline.json] "
                "[--run-index N] [--label text]\n"
                "ssr: --ssr-hiz enables only the SSR Hi-Z trace over a depth pyramid; "
                "it does not enable\n"
                "     Strata HZB occlusion or repair (use --strata-hzb / "
                "--strata-hzb-no-repair).\n"
                "     --ssr-cone enables the opt-in 8x8 tile-classified cone trace; "
                "combine with\n"
                "     --ssr-hiz to use the pyramid for complex tiles.\n");
        }
    }

    if (!options.post_toggle.empty()) {
        bool found = false;
        for (const whale::renderer::PostToggleCase& entry : whale::renderer::post_toggle_matrix()) {
            if (entry.name == options.post_toggle) {
                options.post.mask = entry.enabled;
                found = true;
                break;
            }
        }
        if (!found) {
            std::fprintf(stderr, "--post-toggle '%s' is not a row of the toggle matrix\n",
                         options.post_toggle.c_str());
            options.invalid_post_toggle = true;
        }
    }

    if (!options.ssr_readback_dir.empty()) {
        if (!options.deferred) {
            std::fprintf(stderr, "--ssr-readback requires --deferred (the production GBuffer)\n");
            options.invalid = true;
        }
        if (!options.headless || !options.deterministic || options.frames == 0) {
            std::fprintf(stderr, "--ssr-readback is deterministic only with --headless --deterministic "
                                 "and a fixed --frames count\n");
        }
        if (options.ssr_readback_frames > options.frames) {
            std::fprintf(stderr, "--ssr-readback-frames %u needs at least that many --frames (got %u)\n",
                         options.ssr_readback_frames, options.frames);
            options.invalid = true;
        }
    } else if (options.ssr_readback_frames != 1u) {
        std::fprintf(stderr, "--ssr-readback-frames requires --ssr-readback <dir>\n");
        options.invalid = true;
    }
    if (options.ssr_readback_force_linear) {
        if (options.ssr_readback_dir.empty()) {
            std::fprintf(stderr, "--ssr-readback-force-linear requires --ssr-readback <dir>\n");
            options.invalid = true;
        }
        if (!options.ssr_hiz) {
            std::fprintf(stderr, "--ssr-readback-force-linear requires --ssr-hiz\n");
            options.invalid = true;
        }
    }
    if (options.tonemap != "aces" && options.tonemap != "agx" && options.tonemap != "neutral") {
        std::fprintf(stderr, "--tonemap '%s' is not aces, agx or neutral; using aces\n",
                     options.tonemap.c_str());
        options.tonemap = "aces";
    }
    if (options.ev100_set) {
 // EV100 selects manual exposure. The histogram percentile flag turns automatic
 // metering back on and takes precedence when both are present.
        options.auto_exposure = false;
    }
    if (options.auto_exposure_percentile_set) {
        options.auto_exposure = true;
        options.auto_exposure_percentile = std::clamp(options.auto_exposure_percentile, 0.01f, 0.99f);
    }

 // Quality presets resolve one profile into every costly feature. Explicit CLI knobs were
 // recorded in the sparse override block while parsing, so they win regardless of their
 // position relative to --preset. Colour-chart and benchmark mode post-processing below may
 // still pin measurement settings (a subtraction baseline stays feature-free).
    if (!options.preset.empty() && !(options.bench && options.bench_scene == "empty")) {
        whale::renderer::QualityOverrides overrides = options.quality_overrides;
        if (!options.preset_base.empty()) {
            whale::renderer::QualityLevel base = whale::renderer::QualityLevel::Medium;
            if (!whale::renderer::parse_quality_level(options.preset_base, base) ||
                base == whale::renderer::QualityLevel::Custom) {
                options.preset_invalid = true;
                options.preset_error = "--preset-base must be low, medium, high or ultra";
            } else {
                overrides.base = base;
            }
        }
        if (!options.preset_invalid) {
            whale::renderer::QualityResolved resolved;
            std::string error;
            if (!whale::renderer::resolve_quality_preset(options.preset, overrides, resolved, &error)) {
                options.preset_invalid = true;
                options.preset_error = std::move(error);
            } else {
                options.preset_active = true;
                options.quality_resolved = resolved;
                const whale::renderer::QualityPreset& quality = resolved.preset;
                options.shadows = quality.shadows;
                options.cascade_count = quality.shadow_cascades;
                options.shadow_resolution = quality.shadow_resolution;
                options.taa = quality.taa;
                options.rivet = quality.rivet;
                options.rivet_scale = quality.rivet_scale;
                options.glint = quality.glint;
                options.glint_rays = quality.glint_rays;
                options.glint_probe_budget = quality.glint_probe_budget;
                options.strata = quality.strata;
                options.strata_error_px = quality.strata_error_px;
                options.umbra = quality.umbra;
                options.umbra_pages = quality.umbra_pages;
                options.ember = quality.ember;
                options.ember_light_budget = quality.ember_light_budget;
                options.bloom = quality.bloom;
                options.ssao = quality.ssao;
                options.ssr = quality.ssr;
                options.volumetric_fog = quality.volumetric_fog;
                options.deferred = quality.deferred;
                options.render_scale = quality.render_scale;
 // The benchmark metadata identifies the preset instead of the legacy quality row.
                if (options.bench) {
                    options.bench_quality = quality.name;
                }
            }
        }
        if (options.preset_invalid) {
            std::fprintf(stderr, "--preset '%s': %s\n", options.preset.c_str(), options.preset_error.c_str());
        }
    }
    if (options.color_chart) {
        if (options.deferred || options.lamina) {
            std::fprintf(stderr, "--color-chart uses emissive patches on the forward path; "
                                 "deferred/Lamina is ignored\n");
        }
 // The reference chart is a measurement target: no bloom or temporal filtering, and a
 // fixed exposure (EV100 0 -> 1.0) unless the caller chose one.
        options.bloom = false;
        options.taa = false;
        options.rivet = false;
        options.fog = false;
        options.volumetric_fog = false;
        if (!options.ev100_set && !options.auto_exposure_percentile_set) {
            options.ev100 = 0.0f;
            options.ev100_set = true;
        }
        if (!options.auto_exposure_percentile_set) {
            options.auto_exposure = false;
        }
    }

    if (options.bench) {
 // In benchmark mode `--frames` means measured frames, not total frames.
        if (options.frames != 0) {
            options.bench_frames = options.frames;
        }
        options.frames = 0;

        if (options.preset.empty()) {
            if (options.bench_quality == "low") {
                options.cascade_count = 2;
                options.shadow_resolution = 1024;
                options.bloom = false;
                options.taa = false;
            } else if (options.bench_quality == "high") {
                options.cascade_count = 4;
                options.shadow_resolution = 4096;
                options.bloom = true;
                options.taa = true;
            } else if (options.bench_quality == "medium") {
                options.cascade_count = 4;
                options.shadow_resolution = 2048;
                options.bloom = true;
                options.taa = true;
            }
        }
 // Empty is the subtraction baseline: no scene geometry, shadows, post, or exposure.
        if (options.bench_scene == "empty") {
            options.shadows = false;
            options.bloom = false;
            options.taa = false;
            options.auto_exposure = false;
        }
    }

 // Deterministic parity capture: no wall-clock, temporal, or input variance. The hidden
 // window keeps the swapchain valid, the fixed 60 Hz step makes simulation independent of
 // machine speed, and the caller pins the frame count so both paths capture the same frame.
    if (options.deterministic) {
        options.headless = true;
        options.taa = false;
        options.rivet = false;
        options.auto_exposure = false;
 // Resize stress is a capture/test input, not a source of wall-clock variance: keep it
 // enabled so a deterministic headless run can exercise the resize path.
        if (options.frames == 0) {
            options.frames = 3;
        }
    }

 // Golden capture is a deterministic, offscreen baseline: a hidden window, a
 // fixed 60 Hz simulation step, no temporal jitter, and fixed manual exposure.
    if (!options.golden_reference.empty() || options.update_golden) {
        options.headless = true;
        options.taa = false;
        options.rivet = false;
        options.auto_exposure = false;
        if (options.frames == 0) {
            options.frames = 30;
        }
    }
    if (options.vtex && options.deferred) {
        WHALE_LOG_INFO("app", "virtual texturing drives the deferred GBuffer permutation (gbuffer_vtex, "
                              "vtex set 2)");
    }
    if (options.vtex_debug && !options.vtex) {
        options.vtex = true;
    }
    if (options.headless && options.frames == 0) {
        options.frames = 1;
    }
 // Rivet and TAA are mutually exclusive: Rivet owns its own jitter, history and resolve.
    if (options.rivet) {
        options.taa = false;
        if (options.rivet_ghost || options.rivet_thin) {
            options.courtyard = true;
            options.auto_exposure = false;
        }
        if (options.rivet_cop_debug) {
            options.rivet_debug = 5;
        }
    } else {
        options.rivet_debug = 0;
        options.rivet_ghost = false;
        options.rivet_thin = false;
        options.rivet_hud = false;
        options.rivet_cop = false;
        options.rivet_cop_radius = 1;
        options.rivet_cop_debug = false;
    }
    if (options.lux) {
 // Lux extends the deferred GBuffer lighting path; there is no forward permutation.
        options.deferred = true;
    }
    if (options.update_golden && options.golden_reference.empty()) {
        std::fprintf(stderr, "--update-golden requires --golden <reference.png>\n");
    }

 // Style profiles are applied after every other option so a profile can drive the display
 // transform, grading, outline and material features without a second renderer path. An
 // explicit CLI knob for the same field still wins.
    if (!options.style.empty()) {
        whale::renderer::StyleProfile profile;
        std::string error;
        if (!whale::renderer::load_style_profile_or_builtin(options.style, profile, &error)) {
            options.style_invalid = true;
            options.style_error = std::move(error);
        } else {
            options.style_profile = profile;
            options.style_uniforms = whale::renderer::resolve_style_profile(profile);
            options.style_active = true;

            if (!options.tonemap_operator_explicit) {
                options.tonemap =
                    std::string(whale::renderer::style_tonemap_key(options.style_uniforms.tonemap));
            }
            if (!options.tonemap_exposure_explicit) {
                options.tonemap_exposure = options.style_uniforms.exposure;
            }
            if (!options.tonemap_white_explicit) {
                options.tonemap_white_point = options.style_uniforms.white_point;
            }
            if (!options.toon_explicit) {
                options.toon = options.style_uniforms.shading_model != whale::renderer::ShadingModel::Pbr;
            }
            if (!options.outline_explicit) {
                options.outline = options.style_uniforms.outline_enabled;
                options.outline_mode = options.style_uniforms.outline_mode;
                options.outline_width = options.style_uniforms.outline_width;
                options.outline_threshold = options.style_uniforms.outline_depth_threshold;
                options.outline_normal_threshold = options.style_uniforms.outline_normal_threshold;
                options.outline_color = options.style_uniforms.outline_color;
            }

            options.post.grade_exposure = options.style_uniforms.grade_exposure;
            options.post.grade_contrast = options.style_uniforms.grade_contrast;
            options.post.grade_saturation = options.style_uniforms.grade_saturation;
            options.post.grade_gamma = options.style_uniforms.grade_gamma;
            options.post.grade_gain = options.style_uniforms.grade_gain;
            options.post.grade_white_balance_r = options.style_uniforms.grade_tint.x;
            options.post.grade_white_balance_g = options.style_uniforms.grade_tint.y;
            options.post.grade_white_balance_b = options.style_uniforms.grade_tint.z;
            if (!options.post_explicit) {
                whale::renderer::ColorGradingParams grading;
                grading.exposure = options.style_uniforms.grade_exposure;
                grading.contrast = options.style_uniforms.grade_contrast;
                grading.saturation = options.style_uniforms.grade_saturation;
                grading.gamma = options.style_uniforms.grade_gamma;
                grading.gain = options.style_uniforms.grade_gain;
                grading.white_balance = options.style_uniforms.grade_tint;
                if (!whale::renderer::grading_is_identity(grading)) {
                    options.post.mask |=
                        whale::renderer::post_effect_bit(whale::renderer::PostStackEffect::Grading);
                }
            }
        }
    }
    return options;
}

} // namespace whale::pbr_sample
