#include "FunctionSystem.h"
#include "PbrAssetPipeline.h"
#include "PbrBench.h"
#include "PbrCapture.h"
#include "PbrAtmosphere.h"
#include "PbrBenchmark.h"
#include "PbrCamera.h"
#include "PbrCharacterDemo.h"
#include "PbrClothDemo.h"
#include "PbrCloudShadows.h"
#include "PbrCloudSkyAO.h"
#include "PbrClouds.h"
#include "PbrCullSetup.h"
#include "PbrDecalAtlas.h"
#include "PbrDecals.h"
#include "PbrDemoScenes.h"
#include "PbrDescriptorLayouts.h"
#include "PbrEmber.h"
#include "PbrGBuffer.h"
#include "PbrGlint.h"
#include "PbrLocalFog.h"
#include "PbrLux.h"
#include "PbrMeshes.h"
#include "PbrMultiScatter.h"
#include "PbrOptions.h"
#include "PbrPipelines.h"
#include "PbrPost.h"
#include "PbrRuntimeState.h"
#include "PbrSampleUtils.h"
#include "PbrSamplers.h"
#include "PbrStrataSoftware.h"
#include "PbrSceneBuilder.h"
#include "PbrSceneComposite.h"
#include "PbrSceneContent.h"
#include "PbrSceneCull.h"
#include "PbrSceneTypes.h"
#include "PbrScreenSpace.h"
#include "PbrShadowDebug.h"
#include "PbrSsrReadback.h"
#include "PbrStrataAb.h"
#include "PbrStrataSetup.h"
#include "PbrTextures.h"
#include "PbrUmbraSetup.h"
#include "PbrVirtualTexturing.h"
#include "cluster/ClusterCuller.h"
#include "cull/CascadeCache.h"
#include "lux/LocalShadowAtlas.h"
#include "lux/Lux.h"
#include "lux/LuxEmissiveProxies.h"
#include "rivet/Rivet.h"
#include "strata/StrataClusterTable.h"
#include "strata/StrataCuller.h"
#include "strata/StrataDynamicOccluders.h"
#include "strata/StrataHzbPass.h"
#include "strata/StrataInstanceSlots.h"
#include "strata/StrataPageDraw.h"
#include "strata/StrataPageRequests.h"
#include "strata/StrataSwPass.h"
#include "umbra/PagedShadowMap.h"
#include "whale/animation/FootPlacement.h"
#include "whale/animation/Ik.h"
#include "whale/animation/Player.h"
#include "whale/animation/Pose.h"
#include "whale/animation/StateMachine.h"
#include "whale/asset/AssetTable.h"
#include "whale/asset/ContentManager.h"
#include "whale/asset/CookedMesh.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/Gltf.h"
#include "whale/asset/Image.h"
#include "whale/asset/Manifest.h"
#include "whale/asset/MeshAsset.h"
#include "whale/asset/Strata.h"
#include "whale/asset/VirtualTexture.h"
#include "whale/cloth/Cloth.h"
#include "whale/cloth/ClothCharacter.h"
#include "whale/core/Log.h"
#include "whale/editor/SceneInspector.h"
#include "whale/ember/MeshSdf.h"
#include "whale/golden/Image.h"
#include "whale/math/Mat4.h"
#include "whale/math/Math.h"
#include "whale/math/Vec.h"
#include "whale/platform/Window.h"
#include "whale/profiling/Bench.h"
#include "whale/profiling/Counters.h"
#include "whale/renderer/AmbientVolume.h"
#include "whale/renderer/AssetStreamer.h"
#include "whale/renderer/AssetUpload.h"
#include "whale/renderer/AssetUploadTracker.h"
#include "whale/renderer/AutoExposure.h"
#include "whale/renderer/BindlessTextures.h"
#include "whale/renderer/Bloom.h"
#include "whale/renderer/Camera.h"
#include "whale/renderer/CloudNoiseVolume.h"
#include "whale/renderer/ColorGrading.h"
#include "whale/renderer/ColorPipeline.h"
#include "whale/renderer/Decal.h"
#include "whale/renderer/DeferredLighting.h"
#include "whale/renderer/DepthOfField.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/GBuffer.h"
#include "whale/renderer/Glint.h"
#include "whale/renderer/GlintLocalLights.h"
#include "whale/renderer/GlintReflections.h"
#include "whale/renderer/GlintSurfaces.h"
#include "whale/renderer/GpuCloth.h"
#include "whale/renderer/GpuSkinCache.h"
#include "whale/renderer/Ibl.h"
#include "whale/renderer/LayeredMaterial.h"
#include "whale/renderer/LightFunction.h"
#include "whale/renderer/LocalFogCalibration.h"
#include "whale/renderer/LocalFogSplatPass.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/renderer/MotionBlur.h"
#include "whale/renderer/Outline.h"
#include "whale/renderer/PbrMath.h"
#include "whale/renderer/Pcss.h"
#include "whale/renderer/PostReference.h"
#include "whale/renderer/PostStack.h"
#include "whale/renderer/Profiler.h"
#include "whale/renderer/QualityPreset.h"
#include "whale/renderer/RenderPhases.h"
#include "whale/renderer/RenderScale.h"
#include "whale/renderer/SceneData.h"
#include "whale/renderer/SceneRenderer.h"
#include "whale/renderer/ScreenSpace.h"
#include "whale/renderer/ShaderLibrary.h"
#include "whale/renderer/Shadow.h"
#include "whale/renderer/Sky.h"
#include "whale/renderer/StyleProfile.h"
#include "whale/renderer/Taa.h"
#include "whale/renderer/Tonemap.h"
#include "whale/renderer/VirtualTexture.h"
#include "whale/renderer/VolumetricFog.h"
#include "whale/renderer/ember/Ember.h"
#include "whale/rhi/Device.h"
#include "whale/scene/Systems.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#include <vulkan/vulkan.h>

int main(int argc, char** argv) {
    using namespace whale;
 // Sample helpers live in the whale::pbr_sample namespace, one file per concern:
 // PbrOptions CLI parsing and quality/style resolution
 // PbrDescriptorLayouts / PbrSamplers the descriptor set family
 // PbrMeshes / PbrTextures / PbrSceneBuilder procedural geometry and GPU resources
 // PbrDemoScenes the demo content (ghost sweep, HZB wall, chart, courtyard, Lamina, stress mesh)
 // PbrStrata* / PbrCullSetup / PbrSsrReadback the feature setup families
 //
 // This file is the frame: it wires the pieces in one order and keeps the flat names the
 // later call sites use. The order below is the contract between them.
 //
 // 1. option gates (which pass, scene and demo each flag turns on)
 // 2. platform + device (window, Vulkan device, bindless/material mode)
 // 3. resources (layouts, samplers, textures, meshes, materials, draw list)
 // 4. pipelines (shader libraries and the pass pipelines they feed)
 // 5. per-frame data (camera, lights, sky, atmosphere, feature parameters)
 // 6. frame loop (update, record, capture/benchmark, teardown)
    using namespace whale::pbr_sample;

    const auto process_start = std::chrono::steady_clock::now();
    log_init("whale-pbr", LogLevel::Info);
    const whale::pbr_sample::Options options = whale::pbr_sample::parse_options(argc, argv);
    if (options.preset_invalid) {
        WHALE_LOG_ERROR("quality", "quality preset rejected: {}", options.preset_error);
        return 2;
    }
    if (options.invalid) {
        return 2;
    }
    if (options.preset_active) {
        const whale::renderer::QualityPreset& preset = options.quality_resolved.preset;
        WHALE_LOG_INFO("quality", "preset '{}' ({}) hash {:08x}", preset.name,
                       whale::renderer::quality_level_name(preset.level), options.quality_resolved.hash);
        WHALE_LOG_INFO("quality",
                       "shadows={} cascades={} shadow-res={} taa={} rivet={} rivet-scale={:.2f} "
                       "glint={} glint-rays={} glint-budget={} strata={} strata-error-px={:.2f} "
                       "umbra={} umbra-pages={} ember={} ember-lights={} bloom={} ssao={} ssr={} "
                       "volumetric-fog={} deferred={} render-scale={:.2f}",
                       preset.shadows, preset.shadow_cascades, preset.shadow_resolution, preset.taa,
                       preset.rivet, preset.rivet_scale, preset.glint, preset.glint_rays,
                       preset.glint_probe_budget, preset.strata, preset.strata_error_px, preset.umbra,
                       preset.umbra_pages, preset.ember, preset.ember_light_budget, preset.bloom, preset.ssao,
                       preset.ssr, preset.volumetric_fog, preset.deferred, preset.render_scale);
    }
    const AssetPaths paths = resolve_paths(argv[0]);
 // Toon forces forward. Strata clusters draw through whichever opaque geometry pass is
 // active; Lamina needs the deferred lighting pass and does not support Strata yet.
    const bool deferred_enabled = (options.deferred || options.lamina) && !options.toon &&
                                  !options.color_chart && !(options.lamina && options.strata);
    const bool lamina_enabled = options.lamina && deferred_enabled;
    const bool courtyard_scene = options.toon || options.courtyard;
 // PBR courtyard look-dev only. The toon courtyard keeps its authored data and output, and
 // the Rivet ghost/thin demos force the courtyard geometry without asking for the hero look.
    const bool courtyard_look = options.courtyard_explicit && !options.toon && !lamina_enabled;
    const bool color_chart_scene = options.color_chart;
 // The default PBR scene is the metallic/roughness sweep plus the demo props. The Lamina
 // scene below replaces it with four layered-material spheres on a studio floor.
 // The neutral scene is the portable same-scene benchmark: a small set that the glTF exporter
 // in tools/same-scene can reproduce for external engines.
    const bool neutral_scene = options.bench_scene == "neutral";
    const bool default_pbr_scene =
        !courtyard_scene && !lamina_enabled && !color_chart_scene && !neutral_scene;
 // Each draw item owns one culler, so a mesh reused under several transforms
 // keeps a distinct indirect count/args slice. The same cull pass feeds the forward and
 // deferred geometry passes; only the draw pipeline and render targets differ.
    const bool strata_enabled = options.strata;
    if (options.strata && options.deferred && !options.toon) {
        WHALE_LOG_INFO("app", "Strata clusters fill the deferred GBuffer");
    }
    if (options.lamina && !deferred_enabled) {
        WHALE_LOG_WARN("app", "--lamina needs the deferred path; --toon/--strata keep their "
                              "existing scene");
    }
    const bool decals_enabled = options.decals && deferred_enabled;
    bool glint_enabled = options.glint && deferred_enabled;
    if (options.decals && !deferred_enabled) {
        WHALE_LOG_WARN("app", "--decals needs --deferred and is ignored with toon/forward: decals "
                              "write the deferred DBuffer");
    }
    if (options.glint && !deferred_enabled) {
        WHALE_LOG_WARN("app", "--glint needs --deferred and is ignored with toon/forward: probes are "
                              "sampled by the deferred lighting pass");
    }
    if (options.deferred && options.toon) {
        WHALE_LOG_WARN("app", "--deferred is ignored with --toon: toon materials stay on the forward path");
    }
    if (options.lux && !deferred_enabled) {
        WHALE_LOG_WARN("app", "--lux needs --deferred and is ignored with --toon/--strata");
    }
    bool lux_enabled = options.lux && deferred_enabled;
    const whale::renderer::lux::Budget lux_budget = whale::renderer::lux::clamp_budget(options.lux_budget);

    if (options.update_golden && options.golden_reference.empty()) {
        WHALE_LOG_ERROR("app", "--update-golden requires --golden <reference.png>");
        return 1;
    }
    if (options.invalid_post_toggle) {
        return 1;
    }
    if (options.style_invalid) {
        WHALE_LOG_ERROR("style", "{}", options.style_error);
        log_shutdown();
        return 1;
    }
    if (options.style_active) {
        WHALE_LOG_INFO("style",
                       "profile '{}' v{} shading={} tonemap={} outline={}/{} grade={:.3f}/{:.3f}/"
                       "{:.3f} hash={:08x}",
                       options.style_profile.name, options.style_uniforms.version,
                       renderer::shading_model_name(options.style_uniforms.shading_model), options.tonemap,
                       options.style_uniforms.outline_enabled ? "on" : "off",
                       renderer::outline_mode_name(options.style_uniforms.outline_mode),
                       options.style_uniforms.grade_saturation, options.style_uniforms.grade_contrast,
                       options.style_uniforms.grade_gamma, options.style_uniforms.hash);
    }
    if (options.bench) {
 // Scenes that need content or paths this sample does not own fail fast instead of
 // producing a meaningless timing. M28 defines exit 4 for unsupported configurations.
        if (options.bench_scene != "pbr" && options.bench_scene != "neutral" &&
            options.bench_scene != "empty") {
            WHALE_LOG_ERROR("bench",
                            "scene '{}' is not implemented by whale_pbr; supported: pbr, "
                            "neutral, empty",
                            options.bench_scene);
            log_shutdown();
            return 4;
        }
        if (!options.bench_render) {
            WHALE_LOG_ERROR(
                "bench", "--render off has no CPU-only workload in whale_pbr; use the ecs/physics harness");
            log_shutdown();
            return 4;
        }
        if (options.bench_present != "fifo") {
            WHALE_LOG_WARN("bench", "present mode '{}' requested but the RHI is FIFO-only; recording fifo",
                           options.bench_present);
        }
        if (options.bench_runs > 1) {
            WHALE_LOG_WARN("bench",
                           "--runs {}: this process records one run; invoke it {} times and compare with "
                           "--run-index",
                           options.bench_runs, options.bench_runs);
        }
        if (options.bench_cold_cache) {
            WHALE_LOG_WARN("bench", "--cold-cache has no PSO cache to clear; timing includes normal startup");
        }
        WHALE_LOG_INFO("bench", "scene={} {}x{} quality={} warmup={} frames={}", options.bench_scene,
                       options.bench_width, options.bench_height, options.bench_quality, options.bench_warmup,
                       options.bench_frames);
    }

    if (!platform::Window::initialize()) {
        WHALE_LOG_ERROR("app", "failed to initialize the platform layer");
        return 1;
    }

    platform::Window window;
    platform::WindowDesc window_desc;
    window_desc.title = options.bench ? "whale - PBR benchmark" : "whale - PBR";
    window_desc.width = options.bench ? options.bench_width : (options.headless ? options.width : 1280);
    window_desc.height = options.bench ? options.bench_height : (options.headless ? options.height : 720);
    window_desc.resizable = !options.headless;
    window_desc.hidden = options.headless;
    if (!window.create(window_desc)) {
        WHALE_LOG_ERROR("app", "failed to create the window");
        platform::Window::shutdown();
        log_shutdown();
        return options.bench ? 4 : 1;
    }

    rhi::Device device;
    rhi::DeviceDesc device_desc;
    device_desc.window_handle = window.native_handle();
    device_desc.width = window.width();
    device_desc.height = window.height();
    device_desc.enable_validation = options.validation;
    device_desc.force_render_pass = options.force_render_pass;
    device_desc.frames_in_flight = options.frames_in_flight;
    device_desc.enable_async_compute = options.async_compute;
    device_desc.application_name = "whale-pbr";
    if (!device.create(device_desc)) {
        WHALE_LOG_ERROR("app", "failed to create the Vulkan device");
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
 // M28 exit 4: the configuration is unsupported (no usable Vulkan device).
        return options.bench ? 4 : 1;
    }
    WHALE_LOG_INFO("app", "frames in flight: {} (requested {})", device.frames_in_flight(),
                   options.frames_in_flight);

 // Async compute is decided once, at device creation: the queue is part of VkDeviceCreateInfo.
 // Without --async-compute, or when the ring is unavailable, the Glint probe passes stay in the
 // graphics command buffer and the frame is byte-identical.
    const rhi::AsyncComputeSupport async_support = device.async_compute_support();
    const bool async_compute_enabled = options.async_compute && async_support.enabled;
    if (options.async_compute) {
        if (!async_support.enabled) {
            WHALE_LOG_WARN("app",
                           "--async-compute is unavailable ({}); Glint stays on the graphics "
                           "queue",
                           async_support.reason);
        } else {
            WHALE_LOG_INFO("app", "async compute: {} (queue family {}, graphics family {}, overlap {})",
                           async_support.overlaps ? "dedicated" : "overlay", async_support.queue_family,
                           device.graphics_queue_family(), async_support.overlaps);
        }
    }

 // Headless frames are tonemapped into a persistent offscreen target so the captured
 // pixels never depend on swapchain acquire/present behavior. The hidden window only
 // exists because the current RHI creates its device from an SDL Vulkan surface.
    std::unique_ptr<rhi::Texture> offscreen_target;
    if (options.headless) {
        rhi::TextureDesc offscreen_desc;
        offscreen_desc.width = device.width();
        offscreen_desc.height = device.height();
        offscreen_desc.format = device.swapchain_format();
        offscreen_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc;
        offscreen_desc.name = "headless_output";
        offscreen_target = device.create_texture(offscreen_desc);
        if (!offscreen_target) {
            WHALE_LOG_ERROR("app", "failed to create the headless output texture");
            device.destroy();
            window.destroy();
            platform::Window::shutdown();
            return 1;
        }
    }

    if (deferred_enabled && !renderer::gbuffer_formats_supported(device)) {
        WHALE_LOG_ERROR("app", "deferred rendering is not supported by this device");
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

 // Bindless material textures. The request is resolved once, before layouts, so every
 // material, pipeline and draw uses the same path. A conflict or missing feature logs the
 // reason and keeps the per-material descriptor sets, which stay the default.
    const char* bindless_conflict = "";
 // `--scene-cull` needs the bindless material array: one indirect call draws items with different
 // materials, so the fragment stage samples the shared texture array and takes each item's slots from
 // the per-item table. Without it the batch could only hold items that share one material set. The two
 // paths render identically (verified by capture), so requesting the array does not change the image.
    const bool bindless_requested = options.bindless || options.scene_cull;
    if (options.scene_cull && !options.bindless) {
        WHALE_LOG_INFO("scene-cull", "requesting the bindless material path (needed by the batch family)");
    }
    const renderer::MaterialPath material_path =
        renderer::select_material_path(bindless_requested, device.capabilities(), options.vtex, options.umbra,
                                       options.gpu_skin, &bindless_conflict);
    const bool bindless_active = material_path == renderer::MaterialPath::Bindless;
    if (bindless_requested && !bindless_active) {
        WHALE_LOG_WARN("bindless", "--bindless ignored: {}; keeping per-material sets", bindless_conflict);
    }
    renderer::BindlessTextureTable bindless_textures;

    renderer::Profiler profiler;
    {
        renderer::ProfilerDesc profiler_desc;
        profiler_desc.enabled = options.profile || options.bench || options.umbra || options.lux_shadows;
 // Benchmark CSV is written by the harness (frame counters included); do not let the
 // pass CSV overwrite it.
 // One common type on both arms: a std::filesystem::path and a std::string are not
 // convertible to each other in a way clang accepts in a conditional expression.
        profiler_desc.csv_path = options.bench ? std::filesystem::path{}
                                               : std::filesystem::path(options.profile_csv);
        if (!profiler.create(device, profiler_desc)) {
            WHALE_LOG_ERROR("app", "failed to create the profiler");
            return 1;
        }
    }

 // --- benchmark metadata -----------------------------------------------------
 // Moved to PbrBenchmark.cpp (describe_benchmark): the metadata header is filled
 // from the options, the device and the profiler, exactly as it was inline. The
 // report stays mutable: the measured phase below records its passes and frames
 // into it.
    whale::profiling::Report bench_report = whale::pbr_sample::describe_benchmark(options, device, profiler);
 // --- descriptor layouts, samplers, defaults ---------------------------------
 // The layout family moved to PbrDescriptorLayouts.cpp; the aliases below keep
 // every later call site unchanged.
    DescriptorLayouts layouts;
    if (!create_descriptor_layouts(device, options, bindless_active, layouts)) {
        return 1;
    }
    auto& camera_layout = layouts.camera_layout;
    auto& material_layout = layouts.material_layout;
    auto& ibl_layout = layouts.ibl_layout;
    auto& shadow_receiver_layout = layouts.shadow_receiver_layout;
    auto& shadow_depth_layout = layouts.shadow_depth_layout;
    auto& material_bindless_layout = layouts.material_bindless_layout;
    auto& bindless_empty_layout = layouts.bindless_empty_layout;
    auto& empty_layout = layouts.empty_layout;
    auto& vtex_layout = layouts.vtex_layout;
    const rhi::DescriptorSetLayout* active_material_layout = layouts.active_material_layout;

 // --- AmbientVolume local ambient zones ---------------------------------------
 // The field is always created so the forward (set 6) and deferred (set 8) descriptor sets stay
 // valid; the feature gate only decides whether the frame has volumes. With no volumes the
 // header has enabled=0 and the shader returns the identity sample.
    renderer::AmbientVolumeField ambient_volume_field;
    renderer::AmbientVolumeFile ambient_volume_file;
    if (options.ambient_volumes && !options.ambient_volume_demo && !options.ambient_volumes_file.empty()) {
        std::string ambient_error;
        if (!renderer::load_ambient_volumes(options.ambient_volumes_file, ambient_volume_file,
                                            &ambient_error)) {
            WHALE_LOG_ERROR("app", "failed to load ambient volumes '{}': {}", options.ambient_volumes_file,
                            ambient_error);
            return 1;
        }
    } else if (options.ambient_volumes) {
        ambient_volume_file.volumes = renderer::ambient_volume_demo_scene();
    }
    if (!ambient_volume_field.create(device, device.frames_in_flight(), ambient_volume_file.grid_resolution,
                                     ambient_volume_file.max_per_voxel)) {
        WHALE_LOG_ERROR("app", "failed to create the AmbientVolume field");
        return 1;
    }
    if (options.ambient_volumes) {
        WHALE_LOG_INFO("app", "ambient volumes: {} zones, {}x{}x{} grid, {} per voxel, {}",
                       ambient_volume_file.volumes.size(), ambient_volume_field.grid_resolution()[0],
                       ambient_volume_field.grid_resolution()[1], ambient_volume_field.grid_resolution()[2],
                       ambient_volume_field.max_per_voxel(),
                       deferred_enabled ? "deferred set 8" : "forward set 6");
    }
    const rhi::DescriptorSetLayout* ambient_volume_layout = ambient_volume_field.descriptor_layout();

 // The sampler family and the shadow depth array moved to PbrSamplers.cpp; the
 // aliases below keep every later call site unchanged.
    SamplerSet samplers;
    if (!create_samplers(device, options, samplers)) {
        return 1;
    }
    auto& material_sampler = samplers.material_sampler;
    auto& ibl_sampler = samplers.ibl_sampler;
    auto& lut_sampler = samplers.lut_sampler;
    auto& shadow_sampler = samplers.shadow_sampler;
    auto& raw_shadow_sampler = samplers.raw_shadow_sampler;
    auto& shadow_texture = samplers.shadow_texture;

 // R12 cloud noise: one baked flipbook shared by the view trace and the light-space shadow
 // trace, so the two cannot describe different shape/detail fields. The volume is only made
 // with the cloud gate; without --cloud-noise-texture it stays a 1x1 white texel and both
 // passes take the procedural branch.
    renderer::CloudNoiseVolume cloud_noise;
    if (options.clouds) {
        std::string noise_error;
        if (!cloud_noise.create(device, options.cloud_noise_texture, {}, &noise_error)) {
            WHALE_LOG_WARN("app", "cloud noise texture unavailable: {}", noise_error);
        } else if (cloud_noise.baked()) {
            const renderer::CloudNoiseLayout& layout = cloud_noise.layout();
            WHALE_LOG_INFO("app", "cloud noise flipbook: {}x{} RGBA8, {} frames of {}^2, domain {:.1f}",
                           layout.width(), layout.height(), layout.frame_count, layout.tile_size,
                           layout.domain);
        }
    }

 // Volumetric cloud shadows are opt-in with the cloud gate. The fallback is always created
 // because set-3 declarations include bindings 4/5 in both the CSM and UMBRA permutations;
 // it binds a white map and a zeroed strength block when the feature is off.
    CloudShadowSetup cloud_shadows;
    if (!setup_cloud_shadows(device, paths.shaders, options, cloud_noise, cloud_shadows)) {
        return 1;
    }

 // Cloud SkyAO is the opt-in ground-level companion of the shadow map. It shares the cloud
 // gate and the noise volume; the visible sky pass owns the disabled-path white fallback.
    CloudSkyAOSetup cloud_sky_ao;
    if (!setup_cloud_sky_ao(device, paths.shaders, options, cloud_noise, cloud_sky_ao)) {
        return 1;
    }

 // The paged shadow atlas (Umbra cascades + Lux local pages in one depth array) lives in
 // `PbrUmbraSetup.cpp`. Each refusal turns off only its own path.
    pbr_sample::UmbraSetup umbra_setup;
    umbra_setup.build(device, options, lux_enabled);
    renderer::umbra::UmbraConfig& umbra_config = umbra_setup.umbra_config;
    bool& umbra_active = umbra_setup.umbra_active;
    renderer::lux::LocalShadowConfig& local_shadow_config = umbra_setup.local_shadow_config;
    std::unique_ptr<rhi::Texture>& umbra_atlas = umbra_setup.atlas;
    renderer::umbra::PagedShadowMap& paged_shadow = umbra_setup.paged_shadow;
    renderer::lux::LocalShadowAtlas& local_shadow_atlas = umbra_setup.local_shadow_atlas;
    std::unique_ptr<rhi::DescriptorSetLayout>& umbra_receiver_layout = umbra_setup.receiver_layout;
    bool& lux_shadows_active = umbra_setup.lux_shadows_active;

    TextureStore texture_store;
    rhi::Texture* white_srgb =
        make_solid(device, texture_store, rhi::TextureFormat::Rgba8Srgb, {255, 255, 255, 255}, "white");
    rhi::Texture* flat_normal = make_solid(device, texture_store, rhi::TextureFormat::Rgba8Unorm,
                                           {128, 128, 255, 255}, "flat_normal");
 // glTF defaults: absent metallic/roughness and occlusion maps read as (R=1, G=1, B=1) so the
 // material factors pass through unchanged.
    rhi::Texture* default_orm = make_solid(device, texture_store, rhi::TextureFormat::Rgba8Unorm,
                                           {255, 255, 255, 255}, "default_orm");
    rhi::Texture* black_emissive =
        make_solid(device, texture_store, rhi::TextureFormat::Rgba8Srgb, {0, 0, 0, 255}, "black_emissive");
    rhi::Texture* toon_ramp = options.style_active
                                  ? make_style_ramp(device, texture_store, options.style_uniforms.toon_ramp)
                                  : make_toon_ramp(device, texture_store);
    if (white_srgb == nullptr || flat_normal == nullptr || default_orm == nullptr ||
        black_emissive == nullptr || toon_ramp == nullptr) {
        WHALE_LOG_ERROR("app", "failed to create fallback textures");
        return 1;
    }

    if (bindless_active) {
        if (!bindless_textures.create(device, options.bindless_capacity, *white_srgb, *material_sampler)) {
            WHALE_LOG_WARN("bindless", "texture array creation failed; keeping per-material sets");
 // select_material_path() already succeeded, so this is a real allocation failure.
            return 1;
        }
        WHALE_LOG_INFO("bindless", "material path: bindless texture array ({} slots, {} reserved)",
                       bindless_textures.capacity(), bindless_textures.bound_slots());
    } else {
        WHALE_LOG_INFO("bindless", "material path: per-material descriptor sets (fallback)");
    }

 // --- meshes -----------------------------------------------------------------
    std::vector<renderer::MeshVertex> sphere_vertices;
    std::vector<u32> sphere_indices;
    build_uv_sphere(sphere_vertices, sphere_indices, 48, 24);

    std::vector<renderer::MeshVertex> plane_vertices;
    std::vector<u32> plane_indices;
    build_plane(plane_vertices, plane_indices, 30.0f, 10.0f);

    std::vector<renderer::MeshVertex> neutral_plane_vertices;
    std::vector<u32> neutral_plane_indices;
    build_plane(neutral_plane_vertices, neutral_plane_indices, kNeutralFloorHalfExtent, kNeutralFloorUvTiles);

    std::vector<renderer::MeshVertex> chart_vertices;
    std::vector<u32> chart_indices;
    build_chart_quad(chart_vertices, chart_indices, kColorChartPatchSize);

    std::vector<renderer::MeshVertex> box_vertices;
    std::vector<u32> box_indices;
    build_box(box_vertices, box_indices, 0.6f);

    pbr_sample::SceneBuilder scene_builder(options.scene_cull);
    std::vector<std::unique_ptr<renderer::strata::StrataCuller>> strata_cullers;
 // The Strata setup (cull module, geometry pages, depth pyramid) lives in `PbrStrataSetup.cpp`. The frame
 // keeps flat names for it because the lambdas below capture them by reference.
    pbr_sample::StrataSetup strata_setup;
    strata_setup.build(device, paths.shaders, options, strata_enabled, bindless_active);
    renderer::strata::StrataClusterTable& shared_cluster_tables = strata_setup.cluster_tables;
    std::vector<u8>& strata_spirv = strata_setup.spirv;
    bool strata_geometry_enabled = strata_setup.geometry_enabled;
    std::vector<u8>& strata_geometry_args_spirv = strata_setup.geometry_args_spirv;
    std::unique_ptr<rhi::DescriptorSetLayout>& strata_geometry_layout = strata_setup.geometry_layout;
    renderer::strata::StrataHzbPass& strata_hzb_pass = strata_setup.hzb_pass;
    bool strata_hzb_enabled = strata_setup.hzb_enabled;
    const bool strata_hzb_occlusion = strata_setup.hzb_occlusion;
    const bool strata_repair_enabled = strata_setup.repair_enabled;

 // Strata software raster. Two consumers share the same visibility target:
 // * the debug preview (--strata-sw, a deterministic clip-space mosaic), and
 // * the deferred GBuffer resolve (--strata-sw-gbuffer), which uses the same A/B mesh that
 // the mesh path can draw so the two captures describe identical triangles.
 // The pass itself is created after the camera exists because the GBuffer path needs the
 // scene view-projection. The A/B mesh and its cooked geometry pages are built here, before
 // the material/draw-item builders run.
    const bool strata_sw_gbuffer_enabled = options.strata_sw_gbuffer && deferred_enabled;
    if (options.strata_sw_gbuffer && !deferred_enabled) {
        WHALE_LOG_WARN("app", "--strata-sw-gbuffer needs --deferred; keeping the debug preview");
    }
    renderer::strata::StrataSwPass strata_sw_pass;
    bool strata_sw_ready = false;
    bool strata_sw_gbuffer_active = false;
    const bool strata_sw_ab_needed = options.strata_sw_ab || strata_sw_gbuffer_enabled;
 // The A/B fixture (mesh + cooked pages) is built in `PbrStrataAb.cpp`; the frame keeps flat names for it.
    pbr_sample::StrataSwAbFixture strata_sw_ab;
    strata_sw_ab.build(strata_sw_ab_needed, options.strata_sw_skin);
    std::vector<renderer::MeshVertex>& strata_sw_ab_vertices = strata_sw_ab.vertices;
    std::vector<u32>& strata_sw_ab_indices = strata_sw_ab.indices;
    bool strata_sw_ab_ready = strata_sw_ab.ready;
    StrataSwAbTextureSet strata_sw_ab_textures;
    usize strata_sw_ab_item = std::numeric_limits<usize>::max();

 // One culler per draw item keeps its own indirect count/args. That is
 // required when two items share a mesh but use different model transforms.
    const auto make_strata_from_cooked = [&](const asset::CookedMesh& cooked,
                                             u32 max_instances = 0u) -> renderer::strata::StrataCuller* {
        if (!strata_enabled || strata_spirv.empty()) {
            return nullptr;
        }
        asset::StrataAsset strata;
        std::string error;
        if (!asset::build_cluster_hierarchy(cooked, strata, {}, &error)) {
            WHALE_LOG_WARN("app", "--strata could not build clusters: {}", error);
            return nullptr;
        }
        renderer::strata::StrataCullerDesc desc;
        desc.clusters = strata.clusters;
        desc.shared_clusters = shared_cluster_tables.acquire(device, strata.clusters);
        desc.compute_spirv = strata_spirv;
        desc.frame_slots = device.frames_in_flight();
        desc.max_instances = max_instances;
        if (options.strata_pages) {
            desc.pages = strata.pages;
 // Lane C.6: the cut records the pages it had to fall back on; main feeds the merged list
 // back into the residency update a few frames later.
            desc.page_requests = options.strata_page_requests;
            desc.page_budget_bytes = static_cast<u64>(options.strata_pages_budget_mb * 1024.0 * 1024.0);
            if (strata_geometry_enabled && strata.has_geometry()) {
                desc.geometry_pages = strata.geometry_pages;
                desc.geometry_data = strata.geometry_data;
                desc.geometry_cluster_offsets = strata.geometry_cluster_offsets;
                desc.geometry_args_spirv = strata_geometry_args_spirv;
                desc.geometry_layout = strata_geometry_layout.get();
                if (options.strata_geometry_budget_mb > 0.0) {
                    desc.page_budget_bytes =
                        static_cast<u64>(options.strata_geometry_budget_mb * 1024.0 * 1024.0);
                }
            }
        }
        if (strata_hzb_enabled) {
            for (u32 slot = 0; slot < strata_hzb_pass.slot_count(); ++slot) {
                desc.hzb_buffers[slot] = strata_hzb_pass.buffer_for_slot(slot);
            }
        }
        auto culler = std::make_unique<renderer::strata::StrataCuller>(device, desc);
        if (!culler->valid()) {
            WHALE_LOG_WARN("app", "--strata culler creation failed; using the mesh path");
            return nullptr;
        }
        renderer::strata::StrataCuller* pointer = culler.get();
        strata_cullers.push_back(std::move(culler));
        return pointer;
    };

    const auto make_strata = [&](const std::vector<renderer::MeshVertex>& vertices,
                                 const std::vector<u32>& indices,
                                 const std::vector<renderer::Submesh>& submeshes, bool skinned_hint = false,
                                 u32 max_instances = 0u) -> renderer::strata::StrataCuller* {
        if (!strata_enabled || strata_spirv.empty()) {
            return nullptr;
        }
        asset::CookedMesh cooked;
        cooked.vertices.reserve(vertices.size());
        for (const renderer::MeshVertex& source : vertices) {
            asset::MeshVertex vertex;
            vertex.position = source.position;
            vertex.normal = source.normal;
            vertex.uv = source.uv;
            vertex.tangent = source.tangent;
            vertex.joints = source.joints;
            vertex.weights = source.weights;
            cooked.vertices.push_back(vertex);
 // The procedural fixture does not carry the importer's skinned
 // flag, so detect the joint/weight stream from the attributes. The
 // explicit hint covers a rigid one-bone mesh whose joints are all 0
 // and whose weights are (1,0,0,0).
            cooked.skinned = cooked.skinned || skinned_hint || source.joints.x != 0.0f ||
                             source.joints.y != 0.0f || source.joints.z != 0.0f || source.joints.w != 0.0f ||
                             source.weights.y != 0.0f || source.weights.z != 0.0f || source.weights.w != 0.0f;
        }
        cooked.indices = indices;
        cooked.submeshes.reserve(submeshes.size());
        for (const renderer::Submesh& source : submeshes) {
            cooked.submeshes.push_back({source.first_index, source.index_count, source.material_index, 0});
        }
        if (!cooked.vertices.empty()) {
            cooked.bounds_min = cooked.vertices.front().position;
            cooked.bounds_max = cooked.vertices.front().position;
            for (const asset::MeshVertex& vertex : cooked.vertices) {
                cooked.bounds_min = {std::min(cooked.bounds_min.x, vertex.position.x),
                                     std::min(cooked.bounds_min.y, vertex.position.y),
                                     std::min(cooked.bounds_min.z, vertex.position.z)};
                cooked.bounds_max = {std::max(cooked.bounds_max.x, vertex.position.x),
                                     std::max(cooked.bounds_max.y, vertex.position.y),
                                     std::max(cooked.bounds_max.z, vertex.position.z)};
            }
        }
        asset::CookedMeshLod lod0;
        lod0.vertex_count = static_cast<u32>(cooked.vertices.size());
        lod0.index_count = static_cast<u32>(cooked.indices.size());
        lod0.submesh_count = static_cast<u32>(cooked.submeshes.size());
        cooked.lods.push_back(lod0);
        return make_strata_from_cooked(cooked, max_instances);
    };

 // Meshes (and the CPU arena copies `--scene-cull` needs) are owned by `SceneBuilder`; this stays the
 // name every builder below calls, so the call sites did not move.
    const auto add_mesh = [&](std::vector<renderer::MeshVertex> vertices, std::vector<u32> indices,
                              const std::vector<renderer::Submesh>& submeshes) -> renderer::Mesh* {
        return scene_builder.add_mesh(device, std::move(vertices), std::move(indices), submeshes);
    };

    const std::vector<renderer::Submesh> single_submesh = {{0, static_cast<u32>(sphere_indices.size()), 0}};
    renderer::Mesh* sphere_mesh = add_mesh(sphere_vertices, sphere_indices, single_submesh);
    const std::vector<renderer::Submesh> plane_submesh = {{0, static_cast<u32>(plane_indices.size()), 0}};
    renderer::Mesh* plane_mesh = add_mesh(plane_vertices, plane_indices, plane_submesh);
    const std::vector<renderer::Submesh> neutral_plane_submesh = {
        {0, static_cast<u32>(neutral_plane_indices.size()), 0}};
    renderer::Mesh* neutral_plane_mesh =
        add_mesh(neutral_plane_vertices, neutral_plane_indices, neutral_plane_submesh);
    const std::vector<renderer::Submesh> box_submesh = {{0, static_cast<u32>(box_indices.size()), 0}};
    renderer::Mesh* box_mesh = add_mesh(box_vertices, box_indices, box_submesh);
    const std::vector<renderer::Submesh> chart_submesh = {{0, static_cast<u32>(chart_indices.size()), 0}};
    renderer::Mesh* chart_quad_mesh = add_mesh(chart_vertices, chart_indices, chart_submesh);
    if (sphere_mesh == nullptr || plane_mesh == nullptr || neutral_plane_mesh == nullptr ||
        box_mesh == nullptr || chart_quad_mesh == nullptr) {
        WHALE_LOG_ERROR("app", "failed to create procedural meshes");
        return 1;
    }

 // --- material builders ------------------------------------------------------
 // Emitted colour per material, recorded as the material is created. The Lux emissive proxies
 // need to know which materials emit, and `renderer::Material` keeps its uniforms on the device,
 // so this is the only place the CPU still sees the value. Keyed by the pointer the draw items
 // hold, because one material can be reached from several items.
    std::vector<DrawItem> draw_items;
    usize floor_item = std::numeric_limits<usize>::max();
 // Packed slab records for --lamina. Id 0 is reserved, so every layered material gets a
 // 1-based id that the GBuffer flags byte carries to the lighting pass.
    renderer::LayeredMaterialLibrary layered_library;

 // The material factory (toon/style uniform packing, emissive bookkeeping, ownership) lives in
 // `SceneBuilder::add_material`; this keeps the name the scene builders already call.
    pbr_sample::MaterialContext material_context{&device,
                                                 active_material_layout,
                                                 material_sampler.get(),
                                                 bindless_active ? &bindless_textures : nullptr,
                                                 toon_ramp,
                                                 &options,
                                                 options.strata_prev_palette};
    const auto add_material = [&](renderer::MaterialUniforms uniforms, renderer::MaterialTextures textures,
                                  bool double_sided) -> renderer::Material* {
        return scene_builder.add_material(material_context, uniforms, textures, double_sided);
    };

 // Deterministic A/B draw item. Both --strata-sw-ab (mesh GBuffer) and
 // --strata-sw-gbuffer (visibility GBuffer) render exactly this textured grid; the GBuffer
 // pass skips every other item so lighting, shadows and the sky are the only other inputs.
    if (strata_sw_ab_needed && strata_sw_ab_ready) {
        strata_sw_ab_textures = make_strata_sw_ab_textures(device, texture_store);
        const std::vector<renderer::Submesh> ab_submesh = {
            {0u, static_cast<u32>(strata_sw_ab_indices.size()), 0u}};
        if (renderer::Mesh* ab_mesh = add_mesh(strata_sw_ab_vertices, strata_sw_ab_indices, ab_submesh)) {
            renderer::MaterialUniforms uniforms;
            const bool skin_fixture = options.strata_sw_skin;
 // The alpha-masked variant of the skinned fixture: the same two-bone palette and
 // world-position offset, plus the hole alpha mask of the static cutout fixture.
            const bool skin_alpha_fixture = options.strata_sw_skin_alpha;
            const bool transparent_fixture = options.strata_transparent_page;
            const bool cutout_fixture = (!skin_fixture || skin_alpha_fixture) && !transparent_fixture;
            uniforms.model = skin_fixture ? Mat4::translation(strata_sw_ab_wpo()) : Mat4::identity();
            uniforms.prev_model = uniforms.model;
            uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
            uniforms.base_color = {0.55f, 0.42f, 0.30f, transparent_fixture ? 0.5f : 1.0f};
            uniforms.params = {0.10f, 0.55f, 1.0f, 1.0f};
            uniforms.alpha_cutoff = 0.5f;
            uniforms.flags = renderer::MaterialFlagNormalMap | renderer::MaterialFlagOcclusion;
            if (cutout_fixture) {
                uniforms.flags |= renderer::MaterialFlagAlphaMask;
            }
            renderer::MaterialTextures textures;
            textures.base_color =
                strata_sw_ab_textures.albedo != nullptr ? strata_sw_ab_textures.albedo : white_srgb;
            textures.normal =
                strata_sw_ab_textures.normal != nullptr ? strata_sw_ab_textures.normal : flat_normal;
            textures.orm = strata_sw_ab_textures.orm != nullptr ? strata_sw_ab_textures.orm : default_orm;
            textures.emissive = black_emissive;
            if (renderer::Material* ab_material = add_material(uniforms, textures, false)) {
                strata_sw_ab_item = draw_items.size();
                const AABB ab_bounds = AABB::from_min_max({-1.8f, -1.0f, -2.0f}, {1.8f, 1.0f, 2.0f});
                draw_items.push_back({ab_mesh, 0, ab_material, false, cutout_fixture, true, true, ab_bounds});
                draw_items.back().model = uniforms.model;
                draw_items.back().transparent = transparent_fixture;
 // The cutout fixture is the alpha-page capture/A/B item: when the geometry
 // tier is live it gets its own culler so the page ALPHA_MASK permutation can
 // draw exactly the same mesh. Without --strata the culler stays null and the
 // ordinary flat mesh path is unchanged. The skinned cutout variant needs the
 // same culler: the cooker writes the joint stream because the fixture
 // carries joint/weight attributes.
                if ((cutout_fixture || transparent_fixture) && strata_geometry_enabled) {
                    draw_items.back().strata =
                        make_strata(strata_sw_ab_vertices, strata_sw_ab_indices, ab_submesh);
                }
                if (skin_fixture) {
                    draw_items.back().skinned = true;
 // The skinned cutout variant stays in the deferred GBuffer so the alpha
 // permutation (flat or paged) shades it; the plain skinned fixture keeps
 // the forward overlay.
                    draw_items.back().alpha_mask_deferred = skin_alpha_fixture;
                    const std::vector<Mat4> palette = strata_sw_ab_mesh_palette();
                    if (!ab_material->update_palette(palette)) {
                        WHALE_LOG_WARN("app", "skinned A/B palette upload failed");
                    }
                } else {
 // The mesh GBuffer must produce the same cutout as the visibility raster, so
 // the masked fixture item opts into the deferred alpha-test permutation instead
 // of the forward overlay.
                    draw_items.back().alpha_mask_deferred = true;
                }
            }
        }
    }

 // Checker floor (PBR and neutral scenes; the toon scene uses the courtyard ground).
    rhi::Texture* checker = nullptr;
    {
        asset::Image image;
        if (asset::load_image(paths.directory / "checker.png", image, nullptr) && image.valid()) {
            checker =
                make_image_texture(device, texture_store, image, rhi::TextureFormat::Rgba8Srgb, "checker");
        }
    }
    if (default_pbr_scene || neutral_scene) {
        renderer::MaterialUniforms uniforms;
        uniforms.model = Mat4::identity();
        uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
        uniforms.base_color = {0.95f, 0.95f, 0.95f, 1.0f};
        uniforms.params = {0.0f, 0.38f, 1.0f, 1.0f};
        uniforms.flags = renderer::MaterialFlagOcclusion;
        renderer::MaterialTextures textures;
        textures.base_color = checker != nullptr ? checker : white_srgb;
        textures.normal = flat_normal;
        textures.orm = default_orm;
        textures.emissive = black_emissive;
        if (auto* material = add_material(uniforms, textures, false)) {
            floor_item = draw_items.size();
            const f32 floor_extent = neutral_scene ? kNeutralFloorHalfExtent : 30.0f;
            const AABB floor_bounds = AABB::from_min_max({-floor_extent, -0.01f, -floor_extent},
                                                         {floor_extent, 0.01f, floor_extent});
            draw_items.push_back({neutral_scene ? neutral_plane_mesh : plane_mesh, 0, material, false, false,
                                  true, true, floor_bounds});
            draw_items.back().model = uniforms.model;
            draw_items.back().strata =
                neutral_scene
                    ? make_strata(neutral_plane_vertices, neutral_plane_indices, neutral_plane_submesh)
                    : make_strata(plane_vertices, plane_indices, plane_submesh);
        }
    }

 // Metallic/roughness sweep: rows are roughness 0..1, columns metallic 0..1.
    if (default_pbr_scene) {
        for (u32 metallic_index = 0; metallic_index < kGridSize; ++metallic_index) {
            for (u32 roughness_index = 0; roughness_index < kGridSize; ++roughness_index) {
                const f32 metallic = static_cast<f32>(metallic_index) / static_cast<f32>(kGridSize - 1);
                const f32 roughness = static_cast<f32>(roughness_index) / static_cast<f32>(kGridSize - 1);
                const f32 x = (static_cast<f32>(metallic_index) - 3.0f) * kGridSpacing;
                const f32 z = (static_cast<f32>(roughness_index) - 3.0f) * kGridSpacing;

                renderer::MaterialUniforms uniforms;
                uniforms.model = Mat4::translation({x, 0.55f, z});
                uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
                uniforms.base_color = {0.92f, 0.92f, 0.92f, 1.0f};
                uniforms.params = {metallic, roughness, 1.0f, 1.0f};
                uniforms.flags = renderer::MaterialFlagOcclusion;

                renderer::MaterialTextures textures;
                textures.base_color = white_srgb;
                textures.normal = flat_normal;
                textures.orm = default_orm;
                textures.emissive = black_emissive;
                if (auto* material = add_material(uniforms, textures, false)) {
                    draw_items.push_back({sphere_mesh, 0, material, false, false, true, true,
                                          AABB::from_center_extents({x, 0.55f, z}, {0.5f, 0.5f, 0.5f})});
                    draw_items.back().model = uniforms.model;
                    draw_items.back().strata = make_strata(sphere_vertices, sphere_indices, single_submesh);
                }
            }
        }
    }

 // The coloured boxes are content, not frame setup: `PbrSceneContent.cpp` appends them.
    if (default_pbr_scene) {
        const std::vector<pbr_sample::ColoredBox> boxes = {
            {{-5.6f, 0.6f, 3.2f}, {0.78f, 0.24f, 0.16f}},
            {{5.6f, 0.6f, 3.0f}, {0.20f, 0.45f, 0.78f}},
            {{5.2f, 0.6f, -3.6f}, {0.85f, 0.65f, 0.18f}},
            {{-5.2f, 0.6f, -3.2f}, {0.25f, 0.65f, 0.32f}},
        };
        const pbr_sample::ContentTextures content_textures{white_srgb, flat_normal, default_orm,
                                                           black_emissive};
        const pbr_sample::StrataFactory box_strata =
            [&](const std::vector<renderer::MeshVertex>& v, const std::vector<u32>& i,
                const std::vector<renderer::Submesh>& s) { return make_strata(v, i, s); };
        pbr_sample::append_colored_boxes(scene_builder, material_context, content_textures, *box_mesh,
                                         box_vertices, box_indices, box_submesh, boxes, draw_items,
                                         box_strata);
    }

 // Lane C.3b demo: one culler, many copies. Every box in the grid shares one cluster table, one
 // argument buffer and one indirect draw; the cut emits a record per (cluster, instance) and the page
 // vertex stage resolves firstInstance through the slot table, so N copies cost N * clusters records
 // instead of N cullers, N cluster tables and N indirect draws. Needs the geometry page tier: the flat
 // path draws through per-item material uniforms that cannot vary per instance.
    if (options.strata_instances > 0u) {
        if (!strata_geometry_enabled) {
            WHALE_LOG_WARN("app", "--strata-instances needs --strata --strata-pages --strata-geometry-pages");
        } else {
            const u32 wanted = options.strata_instances;
            const u32 count = std::min(wanted, renderer::strata::kStrataMaxInstances);
            if (count != wanted) {
                WHALE_LOG_WARN("app", "--strata-instances {} clamped to {}", wanted, count);
            }
            const u32 columns = std::max(1u, static_cast<u32>(std::ceil(std::sqrt(static_cast<f32>(count)))));
            std::vector<Mat4> instance_models;
            instance_models.reserve(count);
            AABB instance_bounds{};
            for (u32 index = 0; index < count; ++index) {
                const f32 x =
                    (static_cast<f32>(index % columns) - 0.5f * static_cast<f32>(columns - 1u)) * 1.7f;
                const f32 z =
                    (static_cast<f32>(index / columns) - 0.5f * static_cast<f32>(columns - 1u)) * 1.7f;
                const Vec3 position{x, 0.6f, z};
                const Mat4 model = Mat4::translation(position);
                instance_models.push_back(model);
                instance_bounds.expand(AABB::from_center_extents(position, {0.6f, 0.6f, 0.6f}));
            }
            renderer::MaterialUniforms uniforms;
            uniforms.model = Mat4::identity();
            uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
            uniforms.base_color = {0.32f, 0.55f, 0.78f, 1.0f};
            uniforms.params = {0.0f, 0.45f, 1.0f, 1.0f};
            uniforms.flags = renderer::MaterialFlagOcclusion;
            renderer::MaterialTextures textures;
            textures.base_color = white_srgb;
            textures.normal = flat_normal;
            textures.orm = default_orm;
            textures.emissive = black_emissive;
            if (auto* material = add_material(uniforms, textures, false)) {
                renderer::strata::StrataCuller* culler =
                    make_strata(box_vertices, box_indices, box_submesh, false, count);
                if (culler == nullptr || !culler->set_instances(instance_models)) {
                    WHALE_LOG_WARN("app", "--strata-instances could not create the instanced culler");
                } else {
                    draw_items.push_back({box_mesh, 0, material, false, false, true, true, instance_bounds});
                    draw_items.back().model = uniforms.model;
                    draw_items.back().strata = culler;
                }
            }
        }
    }

 // Neutral same-scene content: six spheres sweeping metallic/roughness, three boxes and the
 // checker floor. The layout is deliberately engine-neutral so tools/same-scene/export_scene.py
 // can emit the identical transforms and materials as glTF 2.0.
    if (neutral_scene) {
        for (u32 index = 0; index < kNeutralSphereCount; ++index) {
            const f32 t = static_cast<f32>(index) / static_cast<f32>(kNeutralSphereCount - 1u);
            const f32 x = (static_cast<f32>(index) - 2.5f) * kNeutralSphereSpacing;
            const f32 metallic = t;
            const f32 roughness = 0.12f + 0.76f * t;
            renderer::MaterialUniforms uniforms;
            uniforms.model = Mat4::translation({x, kNeutralSphereY, 0.0f});
            uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
            uniforms.base_color = {0.92f, 0.92f, 0.92f, 1.0f};
            uniforms.params = {metallic, roughness, 1.0f, 1.0f};
            uniforms.flags = renderer::MaterialFlagOcclusion;
            renderer::MaterialTextures textures;
            textures.base_color = white_srgb;
            textures.normal = flat_normal;
            textures.orm = default_orm;
            textures.emissive = black_emissive;
            if (auto* material = add_material(uniforms, textures, false)) {
                draw_items.push_back(
                    {sphere_mesh, 0, material, false, false, true, true,
                     AABB::from_center_extents({x, kNeutralSphereY, 0.0f}, {0.5f, 0.5f, 0.5f})});
                draw_items.back().model = uniforms.model;
                draw_items.back().strata = make_strata(sphere_vertices, sphere_indices, single_submesh);
            }
        }
        const Vec3 box_positions[] = {{-4.3f, 0.6f, 0.6f}, {4.3f, 0.6f, 0.6f}, {0.0f, 0.6f, -3.8f}};
        const Vec3 box_colors[] = {{0.72f, 0.16f, 0.14f}, {0.18f, 0.55f, 0.24f}, {0.16f, 0.28f, 0.72f}};
        for (usize index = 0; index < 3; ++index) {
            renderer::MaterialUniforms uniforms;
            uniforms.model = Mat4::translation(box_positions[index]);
            uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
            uniforms.base_color = Vec4(box_colors[index], 1.0f);
            uniforms.params = {0.0f, 0.55f, 1.0f, 1.0f};
            uniforms.flags = renderer::MaterialFlagOcclusion;
            renderer::MaterialTextures textures;
            textures.base_color = white_srgb;
            textures.normal = flat_normal;
            textures.orm = default_orm;
            textures.emissive = black_emissive;
            if (auto* material = add_material(uniforms, textures, false)) {
                draw_items.push_back({box_mesh, 0, material, false, false, true, true,
                                      AABB::from_center_extents(box_positions[index], {0.6f, 0.6f, 0.6f})});
                draw_items.back().model = uniforms.model;
                draw_items.back().strata = make_strata(box_vertices, box_indices, box_submesh);
            }
        }
    }

 // Textured glTF cube: exercises the importer, tangents, sRGB decode and ORM defaults.
    if (default_pbr_scene) {
        asset::Model model;
        std::string error;
        if (asset::load_gltf(paths.gltf, model, &error)) {
            std::vector<renderer::MeshVertex> vertices;
            vertices.reserve(model.vertices.size());
            for (const asset::MeshVertex& source : model.vertices) {
                vertices.push_back({source.position, source.normal, source.uv, source.tangent, source.joints,
                                    source.weights});
            }
            std::vector<renderer::Submesh> submeshes;
            submeshes.reserve(model.submeshes.size());
            for (const asset::Submesh& source : model.submeshes) {
                submeshes.push_back({source.first_index, source.index_count, source.material_index});
            }
            AABB local_bounds;
            for (const renderer::MeshVertex& vertex : vertices) {
                local_bounds.expand(vertex.position);
            }
            renderer::Mesh* cube_mesh = add_mesh(vertices, model.indices, submeshes);
            if (cube_mesh != nullptr) {
                const Mat4 placement = Mat4::translation({-3.1f, 0.75f, 0.0f}) * model.transform;
                const AABB cube_bounds = local_bounds.transformed(placement);
                for (u32 submesh_index = 0; submesh_index < cube_mesh->submesh_count(); ++submesh_index) {
                    const renderer::Submesh& range = cube_mesh->submesh(submesh_index);
                    const asset::Material* source = range.material_index < model.materials.size()
                                                        ? &model.materials[range.material_index]
                                                        : nullptr;
                    renderer::MaterialUniforms uniforms;
                    uniforms.model = placement;
                    uniforms.normal_matrix = renderer::normal_matrix(placement);
                    renderer::MaterialTextures textures;
                    textures.base_color = white_srgb;
                    textures.normal = flat_normal;
                    textures.orm = default_orm;
                    textures.emissive = black_emissive;
                    bool double_sided = false;
                    bool alpha_mask = false;
                    if (source != nullptr) {
                        uniforms.base_color = source->base_color;
                        uniforms.emissive = Vec4(source->emissive * source->emissive_strength, 1.0f);
                        uniforms.params = {source->metallic, source->roughness, source->normal_scale,
                                           source->occlusion_strength};
                        uniforms.alpha_cutoff = source->alpha_cutoff;
                        double_sided = source->double_sided;

                        if (source->alpha_mode == asset::AlphaMode::Mask) {
                            uniforms.flags |= renderer::MaterialFlagAlphaMask;
                            alpha_mask = true;
                        } else if (source->alpha_mode == asset::AlphaMode::Blend) {
                            WHALE_LOG_WARN("app", "glTF BLEND material falls back to MASK (deferred to M7)");
                            uniforms.flags |= renderer::MaterialFlagAlphaMask;
                            alpha_mask = true;
                        }
                        if (double_sided) {
                            uniforms.flags |= renderer::MaterialFlagDoubleSided;
                        }

                        asset::Image image;
                        if (load_ref_image(source->base_color_texture, image) && image.valid()) {
                            if (auto* texture =
                                    make_image_texture(device, texture_store, image,
                                                       rhi::TextureFormat::Rgba8Srgb, "gltf_base")) {
                                textures.base_color = texture;
                            }
                        }
                        if (load_ref_image(source->normal_texture, image) && image.valid()) {
                            if (auto* texture =
                                    make_image_texture(device, texture_store, image,
                                                       rhi::TextureFormat::Rgba8Unorm, "gltf_normal")) {
                                textures.normal = texture;
                                uniforms.flags |= renderer::MaterialFlagNormalMap;
                            }
                        }
                        if (load_ref_image(source->emissive_texture, image) && image.valid()) {
                            if (auto* texture =
                                    make_image_texture(device, texture_store, image,
                                                       rhi::TextureFormat::Rgba8Srgb, "gltf_emissive")) {
                                textures.emissive = texture;
                                uniforms.flags |= renderer::MaterialFlagEmissive;
                            }
                        }
                        if (auto* orm = pack_orm(device, texture_store, *source)) {
                            textures.orm = orm;
                            uniforms.flags |= renderer::MaterialFlagOcclusion;
                        }
                    }
                    if (auto* material = add_material(uniforms, textures, double_sided)) {
                        draw_items.push_back({cube_mesh, submesh_index, material, double_sided, alpha_mask,
                                              true, true, cube_bounds});
                        draw_items.back().model = uniforms.model;
 // Emitted radiance for the Lux emissive proxy. The material block already
 // folds the glTF emissive strength into uniforms.emissive, so this is the
 // same quantity the GBuffer packs into its luminance channel. A material
 // without the emissive flag keeps the zero default.
                        if ((uniforms.flags & renderer::MaterialFlagEmissive) != 0u) {
                            draw_items.back().emissive =
                                Vec3{uniforms.emissive.x, uniforms.emissive.y, uniforms.emissive.z};
                        }
                        draw_items.back().strata =
                            make_strata(vertices, model.indices, submeshes, model.skinned);
                    }
                }
            }
        } else {
            WHALE_LOG_WARN("app", "failed to load '{}': {}", paths.gltf.string(), error);
        }
    }

 // --- T1 synthetic moving object ----------------------------------------------
 // A saturated emissive box that sweeps across the view at a fixed speed. It makes the
 // ghosting gate measurable: the object is the only strongly red content, so a trailing
 // red pixel outside its current bounding box is history bleed. Created only with
 // `--rivet-ghost` / `--rivet-thin`; the default scene is untouched.
    const pbr_sample::ContentTextures demo_textures{white_srgb, flat_normal, default_orm, black_emissive};
    const pbr_sample::StrataFactory demo_strata =
        [&](const std::vector<renderer::MeshVertex>& v, const std::vector<u32>& i,
            const std::vector<renderer::Submesh>& s) { return make_strata(v, i, s); };
    const pbr_sample::StrataHintFactory demo_strata_hint =
        [&](const std::vector<renderer::MeshVertex>& v, const std::vector<u32>& i,
            const std::vector<renderer::Submesh>& s,
            bool skinned_hint) { return make_strata(v, i, s, skinned_hint); };
    const pbr_sample::ProceduralMeshes demo_meshes{
 *box_mesh, box_vertices, box_indices, box_submesh, *sphere_mesh,
        sphere_vertices, sphere_indices, single_submesh, *plane_mesh, *chart_quad_mesh};
    const pbr_sample::DemoSceneContext demo_context{
        device,      texture_store,    paths,   scene_builder, material_context, demo_textures,
        demo_strata, demo_strata_hint, options, draw_items,    demo_meshes,      strata_enabled};
    pbr_sample::GhostSweep ghost = pbr_sample::append_ghost_sweep(demo_context);
    const bool ghost_object = ghost.active;
 // --- R11b dynamic-occluder demo ---------------------------------------------
 // A wall sweeps right at 0.5 units/frame in front of a small grid of Strata boxes. The
 // previous-frame HZB rejects the covered boxes; the current-frame repair pass restores the
 // left column the wall just uncovered, on the same frame. Deterministic: frame index only.
    pbr_sample::StrataHzbDemo strata_demo = pbr_sample::append_strata_hzb_demo(demo_context);
 // --- 24-patch reference chart -------------------------------------------------
 // Every patch is pure emission so the captured centre is exactly
 // tonemap(patch_linear * exposure): no shadow, IBL or specular term can move it. The chart
 // scene disables bloom/TAA and the sun (see main) so a Delta-E measurement is meaningful.
    if (color_chart_scene) {
        pbr_sample::append_color_chart(demo_context);
    }

 // --- skinned animated character --------------------------------------------
 // Setup is one pass in `PbrCharacterDemo.cpp`; everything it produces outlives the frame loop
 // because the palette, the skin cache and the foot solver are driven per frame.
    pbr_sample::CharacterDemo character;
    if (!neutral_scene) {
        const pbr_sample::CharacterSceneInputs character_inputs{
            device,           paths,          options,          courtyard_scene, scene_builder,
            material_context, demo_textures,  demo_strata_hint, draw_items,      *sphere_mesh,
            sphere_vertices,  sphere_indices, single_submesh};
        (void)pbr_sample::setup_character(character_inputs, character);
    }

 // --- C1 cloth cape ----------------------------------------------------------
 // The cape, its solver and the debug overlay live in `PbrClothDemo.cpp`; both frame paths there
 // keep the synchronous and asynchronous geometry identical.
    pbr_sample::ClothDemo cloth;
    if (options.cloth && character.ready) {
        const pbr_sample::ClothSceneInputs cloth_inputs{device,           paths,         options,
                                                        courtyard_scene,  character,     scene_builder,
                                                        material_context, demo_textures, draw_items};
        (void)pbr_sample::setup_cloth(cloth_inputs, cloth);
    }
 // --- courtyard --------------------------------------------------------------
 // M14's self-authored courtyard is the toon environment and the R4 decal demo surface. It is
 // world-space and split into one primitive per material, so each submesh becomes one draw.
 // `--courtyard` without `--toon` keeps the same geometry with PBR materials.
    if (courtyard_scene) {
        pbr_sample::append_courtyard(demo_context, courtyard_look);
    }
 // --- S1 Lamina-lite scene -------------------------------------------------
 // Four layered spheres over a neutral floor: a three-layer metal/coat stack, a thin-film
 // layer, a spatial coverage mask, and an additive fuzz stack. Every object is drawn by the
 // unchanged GBuffer pass; only the material id in the flags byte and the packed slab buffer
 // are new.
    if (lamina_enabled) {
        pbr_sample::append_lamina_scene(demo_context, layered_library);
    }

 // The packed records are static for the sample; the lighting pass binds this storage buffer
 // for every frame. Without --lamina the pass binds its built-in empty record.
    std::unique_ptr<rhi::Buffer> layered_material_buffer;
    if (lamina_enabled && layered_library.count() > 0) {
        layered_material_buffer =
            device.create_buffer(layered_library.data(), layered_library.bytes(), rhi::BufferUsage::Storage);
        if (!layered_material_buffer) {
            WHALE_LOG_ERROR("app", "failed to create the layered material buffer");
            return 1;
        }
    }
 // --- optional 1M-triangle Strata stress mesh --------------------------------
    if (strata_enabled && options.strata_synthetic) {
        pbr_sample::append_strata_stress_mesh(demo_context, checker);
    }

 // --- cooked asset set (M16d) ------------------------------------------------
 // `--cooked <dir|pak>` adds the cooked products on top of the built-in scene.
 // The default path above is unchanged; a missing or invalid cooked set logs a
 // warning and leaves the glTF/procedural fallback in place.
    asset::ContentManager cooked_content;
    std::unique_ptr<renderer::AssetUploader> cooked_uploader;
    std::vector<std::unique_ptr<renderer::Mesh>> cooked_meshes;
    std::vector<std::unique_ptr<rhi::Texture>> cooked_textures;
    const usize cooked_item_start = draw_items.size();
    const usize cooked_material_start = scene_builder.material_count();
    bool cooked_watch = false;
    bool cooked_dirty = false;

    const auto retire_cooked = [&](u64 drop_frame) {
        if (cooked_uploader) {
            for (auto& mesh : cooked_meshes) {
                cooked_uploader->retire_mesh(std::move(mesh), drop_frame);
            }
            for (auto& texture : cooked_textures) {
                cooked_uploader->retire_texture(std::move(texture), drop_frame);
            }
            for (auto& material : scene_builder.release_materials_from(cooked_material_start)) {
                cooked_uploader->retire_material(std::move(material), drop_frame);
            }
        }
        cooked_meshes.clear();
        cooked_textures.clear();
        if (draw_items.size() > cooked_item_start) {
            draw_items.erase(draw_items.begin() + static_cast<std::ptrdiff_t>(cooked_item_start),
                             draw_items.end());
        }
    };

    const auto load_cooked = [&]() -> bool {
        if (!cooked_uploader) {
            return false;
        }

        asset::ContentManagerConfig config;
        asset::ContentMount mount;
        mount.path = options.cooked;
        std::error_code directory_code;
        mount.watch = std::filesystem::is_directory(mount.path, directory_code);
        mount.manifest = "manifest.whalebin";
        config.mounts.push_back(mount);

        std::string error;
        if (!cooked_content.open(config, &error)) {
            WHALE_LOG_WARN("app", "failed to open cooked assets '{}': {}", options.cooked, error);
            return false;
        }

        const asset::CookedManifest manifest = cooked_content.manifest();
        if (manifest.assets.empty()) {
            WHALE_LOG_WARN("app", "cooked assets '{}' have no manifest or products", options.cooked);
            return false;
        }

        usize loaded_meshes = 0;
        for (const asset::ManifestAsset& source_asset : manifest.assets) {
            std::map<u32, rhi::Texture*> textures;
            std::map<u32, asset::TextureAlphaMode> alpha_modes;
            std::map<u32, u32> alpha_cutoffs;

            for (const asset::ProductInfo& product : source_asset.products) {
                if (product.kind != asset::ProductKind::Texture) {
                    continue;
                }
                const asset::AssetBlobHandle blob =
                    cooked_content.resolve(source_asset.id, product.kind, product.sub, &error);
                if (blob == nullptr) {
                    WHALE_LOG_WARN("app", "cooked texture '{}' is missing: {}", product.path, error);
                    continue;
                }
                asset::CookedTexture cooked_texture;
                if (!asset::parse_cooked_texture(blob->bytes, cooked_texture, &error)) {
                    WHALE_LOG_WARN("app", "invalid cooked texture '{}': {}", product.path, error);
                    continue;
                }
                std::unique_ptr<rhi::Texture> texture =
                    cooked_uploader->upload_texture(cooked_texture, product.path, &error);
                if (!texture) {
                    WHALE_LOG_WARN("app", "upload failed for '{}': {}", product.path, error);
                    continue;
                }
                rhi::Texture* pointer = texture.get();
                cooked_textures.push_back(std::move(texture));
                textures[product.sub] = pointer;
                alpha_modes[product.sub] = cooked_texture.alpha_mode;
                alpha_cutoffs[product.sub] = cooked_texture.alpha_cutoff;
            }

            for (const asset::ProductInfo& product : source_asset.products) {
                if (product.kind != asset::ProductKind::Mesh) {
                    continue;
                }
                const asset::AssetBlobHandle blob =
                    cooked_content.resolve(source_asset.id, product.kind, product.sub, &error);
                if (blob == nullptr) {
                    WHALE_LOG_WARN("app", "cooked mesh '{}' is missing: {}", product.path, error);
                    continue;
                }
                asset::CookedMesh cooked_mesh;
                if (!asset::parse_cooked_mesh(blob->bytes, cooked_mesh, &error)) {
                    WHALE_LOG_WARN("app", "invalid cooked mesh '{}': {}", product.path, error);
                    continue;
                }
                std::unique_ptr<renderer::Mesh> mesh =
                    cooked_uploader->upload_mesh(cooked_mesh, product.path, &error);
                if (!mesh) {
                    WHALE_LOG_WARN("app", "upload failed for '{}': {}", product.path, error);
                    continue;
                }
                renderer::Mesh* mesh_pointer = mesh.get();
                cooked_meshes.push_back(std::move(mesh));
                const AABB bounds = AABB::from_min_max(
                    Vec3{cooked_mesh.bounds_min.x, cooked_mesh.bounds_min.y, cooked_mesh.bounds_min.z},
                    Vec3{cooked_mesh.bounds_max.x, cooked_mesh.bounds_max.y, cooked_mesh.bounds_max.z});

                for (u32 submesh_index = 0; submesh_index < mesh_pointer->submesh_count(); ++submesh_index) {
                    renderer::MaterialUniforms uniforms;
                    uniforms.model = Mat4::identity();
                    uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
                    uniforms.base_color = {1.0f, 1.0f, 1.0f, 1.0f};
                    uniforms.params = {0.0f, 0.55f, 1.0f, 1.0f};

                    renderer::MaterialTextures material_textures;
                    const auto base = textures.find(0);
                    material_textures.base_color = base != textures.end() ? base->second : white_srgb;
                    const auto normal = textures.find(1);
                    material_textures.normal = normal != textures.end() ? normal->second : flat_normal;
                    const auto orm = textures.find(2);
                    material_textures.orm = orm != textures.end() ? orm->second : default_orm;
                    const auto emissive = textures.find(3);
                    material_textures.emissive =
                        emissive != textures.end() ? emissive->second : black_emissive;

                    bool alpha_mask = false;
                    if (base != textures.end()) {
                        const auto mode = alpha_modes.find(0);
                        if (mode != alpha_modes.end() && mode->second == asset::TextureAlphaMode::Mask) {
                            uniforms.flags |= renderer::MaterialFlagAlphaMask;
                            const auto cutoff = alpha_cutoffs.find(0);
                            if (cutoff != alpha_cutoffs.end()) {
                                uniforms.alpha_cutoff = static_cast<f32>(cutoff->second) / 255.0f;
                            }
                            alpha_mask = true;
                        }
                    }
                    if (normal != textures.end()) {
                        uniforms.flags |= renderer::MaterialFlagNormalMap;
                    }
                    if (orm != textures.end()) {
                        uniforms.flags |= renderer::MaterialFlagOcclusion;
                    }
                    if (emissive != textures.end()) {
                        uniforms.flags |= renderer::MaterialFlagEmissive;
                    }

                    if (auto* material = add_material(uniforms, material_textures, false)) {
                        draw_items.push_back(
                            {mesh_pointer, submesh_index, material, false, alpha_mask, true, true, bounds});
                        draw_items.back().model = uniforms.model;
                        draw_items.back().strata = make_strata_from_cooked(cooked_mesh);
                    }
                }
                ++loaded_meshes;
            }
        }

        if (loaded_meshes == 0) {
            WHALE_LOG_WARN("app", "cooked assets '{}' contain no usable meshes", options.cooked);
            return false;
        }
        cooked_watch = cooked_content.watching();
        WHALE_LOG_INFO("app", "cooked assets '{}': {} mesh(es), {} texture(s){}", options.cooked,
                       loaded_meshes, cooked_textures.size(), cooked_watch ? ", watching" : "");
        return true;
    };

    if (!options.cooked.empty()) {
        cooked_uploader = std::make_unique<renderer::AssetUploader>(device);
        if (!load_cooked()) {
            WHALE_LOG_WARN("app", "cooked asset load failed; keeping the glTF default path");
            cooked_content.close();
            retire_cooked(device.frame_index() + device.frames_in_flight());
        }
    }

 // Empty benchmark drops scene geometry after loading, so load time still includes asset
 // decode but the measured frames contain only the sky/exposure/tonemap chain.
    if (options.bench && options.bench_scene == "empty") {
        draw_items.clear();
        character.ready = false;
    }

 // --- R10 time of day + IBL bake ---------------------------------------------
    renderer::TimeOfDay time_of_day;
    time_of_day.hours = options.time_of_day;
    time_of_day.latitude_degrees = options.latitude;
    renderer::SunLighting sun = time_of_day.evaluate();

    renderer::IblTextures ibl;
    std::string ibl_error;
    renderer::IblDesc ibl_desc;
    ibl_desc.sun_direction = sun.direction;
    ibl_desc.sun_color = sun.sky_illuminance();
    ibl_desc.sky_intensity = 1.0f;
 // The atmosphere bake is heavier than the old gradient; 256/128 keeps startup short while
 // still resolving the horizon band in the specular probe.
    ibl_desc.sky_size = 256;
    ibl_desc.prefilter_size = 128;
    ibl_desc.prefilter_mips = 8;
    if (!renderer::bake_ibl(device, paths.shaders, ibl, ibl_desc, &ibl_error)) {
        WHALE_LOG_ERROR("app", "IBL bake failed: {}", ibl_error);
        return 1;
    }

    auto ibl_set = device.create_descriptor_set(*ibl_layout);
    if (!ibl_set) {
        WHALE_LOG_ERROR("app", "failed to allocate the IBL descriptor set");
        return 1;
    }
    ibl_set->write_combined_image_sampler(0, *ibl.irradiance, *ibl_sampler);
    ibl_set->write_combined_image_sampler(1, *ibl.prefiltered, *ibl_sampler);
    ibl_set->write_combined_image_sampler(2, *ibl.brdf_lut, *lut_sampler);

 // --- per-frame camera/light/view data --------------------------------------
    struct FrameResources {
        std::unique_ptr<rhi::Buffer> camera;
        std::unique_ptr<rhi::Buffer> lights;
        std::unique_ptr<rhi::Buffer> view;
        std::unique_ptr<rhi::DescriptorSet> set;
        std::unique_ptr<rhi::Buffer> shadow;
        std::unique_ptr<rhi::DescriptorSet> shadow_set;
        pbr_sample::UmbraReceiverSlot umbra;
        std::unique_ptr<rhi::Buffer> lux_light_function_records;
        std::array<std::unique_ptr<rhi::Buffer>, kMaxShadowCascades> cascade;
        std::array<std::unique_ptr<rhi::DescriptorSet>, kMaxShadowCascades> cascade_set;
    };
    std::array<FrameResources, kMaxFramesInFlight> frames;

 // Light-function records are indexed by the canonical light-buffer position. The Lux culler
 // accepts up to max(2048, lux_count + 2) lights, so the buffers must cover that range.
    const u32 lux_record_capacity = std::max(2048u, options.lux_count + 2u);

 // Declared before the slot loop because it owns the local-shadow record buffers; declared
 // after `device` so its buffers die while the device is still alive.
    pbr_sample::LuxShadowScheduler lux_shadows(local_shadow_config, local_shadow_atlas);

    for (u32 slot = 0; slot < device.frames_in_flight(); ++slot) {
        FrameResources& frame = frames[slot];
        frame.camera = device.create_buffer(nullptr, sizeof(CameraUniforms), rhi::BufferUsage::Uniform);
        frame.lights = device.create_buffer(nullptr, sizeof(LightUniforms), rhi::BufferUsage::Uniform);
        frame.view = device.create_buffer(nullptr, sizeof(ViewParams), rhi::BufferUsage::Uniform);
        frame.set = device.create_descriptor_set(*camera_layout);
        frame.shadow =
            device.create_buffer(nullptr, sizeof(renderer::ShadowUniforms), rhi::BufferUsage::Uniform);
        frame.shadow_set = device.create_descriptor_set(*shadow_receiver_layout);
        if (!frame.camera || !frame.lights || !frame.view || !frame.set || !frame.shadow ||
            !frame.shadow_set) {
            WHALE_LOG_ERROR("app", "failed to create per-frame resources");
            return 1;
        }
        frame.set->write_uniform_buffer(0, *frame.camera, sizeof(CameraUniforms));
        frame.set->write_uniform_buffer(1, *frame.lights, sizeof(LightUniforms));
        frame.set->write_uniform_buffer(2, *frame.view, sizeof(ViewParams));
        frame.shadow_set->write_uniform_buffer(0, *frame.shadow, sizeof(renderer::ShadowUniforms));
        frame.shadow_set->write_combined_image_sampler(1, *shadow_texture, *shadow_sampler);
        frame.shadow_set->write_combined_image_sampler(2, *shadow_texture, *raw_shadow_sampler);
        write_cloud_shadow_bindings(*frame.shadow_set, cloud_shadows, slot);

        if (umbra_active) {
            if (!pbr_sample::create_umbra_receiver_slot(device, umbra_setup, frame.umbra, *shadow_sampler,
 *raw_shadow_sampler)) {
                WHALE_LOG_ERROR("app", "failed to create per-frame UMBRA resources");
                return 1;
            }
 // The cloud-shadow map is a storage image from its own module, so its binding is added
 // here instead of inside the atlas setup.
            write_cloud_shadow_bindings(*frame.umbra.set, cloud_shadows, slot);
        }
        if (lux_shadows_active && !lux_shadows.create_slot_buffers(device, slot)) {
            WHALE_LOG_ERROR("app", "failed to create the Lux local-shadow page buffers");
            return 1;
        }
        if (lux_enabled) {
            frame.lux_light_function_records = device.create_buffer(
                nullptr, static_cast<u64>(lux_record_capacity) * sizeof(renderer::light_function::Record),
                rhi::BufferUsage::StorageDynamic);
            if (!frame.lux_light_function_records) {
                WHALE_LOG_ERROR("app", "failed to create the Lux light-function record buffer");
                return 1;
            }
        }

        for (u32 cascade = 0; cascade < kMaxShadowCascades; ++cascade) {
            frame.cascade[cascade] = device.create_buffer(nullptr, sizeof(Mat4), rhi::BufferUsage::Uniform);
            frame.cascade_set[cascade] = device.create_descriptor_set(*shadow_depth_layout);
            if (!frame.cascade[cascade] || !frame.cascade_set[cascade]) {
                WHALE_LOG_ERROR("app", "failed to create cascade depth resources");
                return 1;
            }
            frame.cascade_set[cascade]->write_uniform_buffer(0, *frame.cascade[cascade], sizeof(Mat4));
        }
    }

 // --- shaders / pipelines ----------------------------------------------------
 // Vertex input and the base library descriptor stay in the frame: the pass pipelines below
 // reuse them, so they must describe the same vertex input the libraries were loaded with.
    renderer::ShaderLibraryDesc shader_desc;
    shader_desc.vertex_path = paths.shaders / "pbr.vert.spv";
    shader_desc.skinned_vertex_path = paths.shaders / "pbr_skinned.vert.spv";
    shader_desc.fragment_directory = paths.shaders;
    const rhi::VertexAttribute attributes[] = {
        {0, static_cast<u32>(offsetof(renderer::MeshVertex, position)), rhi::VertexFormat::Float3},
        {1, static_cast<u32>(offsetof(renderer::MeshVertex, normal)), rhi::VertexFormat::Float3},
        {2, static_cast<u32>(offsetof(renderer::MeshVertex, uv)), rhi::VertexFormat::Float2},
        {3, static_cast<u32>(offsetof(renderer::MeshVertex, tangent)), rhi::VertexFormat::Float4},
        {4, static_cast<u32>(offsetof(renderer::MeshVertex, joints)), rhi::VertexFormat::Float4},
        {5, static_cast<u32>(offsetof(renderer::MeshVertex, weights)), rhi::VertexFormat::Float4},
    };
    const rhi::VertexAttribute static_attributes[] = {attributes[0], attributes[1], attributes[2],
                                                      attributes[3]};
    shader_desc.attributes = static_attributes;
    shader_desc.skinned_attributes = attributes;
    const rhi::DescriptorSetLayout* pbr_layouts[] = {
        camera_layout.get(), material_layout.get(), ibl_layout.get(),     shadow_receiver_layout.get(),
        empty_layout.get(),  empty_layout.get(),    ambient_volume_layout};
    shader_desc.set_layouts = pbr_layouts;
    shader_desc.vertex_stride = sizeof(renderer::MeshVertex);
 // `--scene-cull` draws through the instanced vertex module, which takes the model matrix from
 // per-instance vertex attributes instead of the material UBO. That is what lets one indirect draw
 // carry a different transform per item (firstInstance selects the model row). The module is optional:
 // when the SPIR-V is missing every library still loads and the flag stays inactive.
    const rhi::VertexAttribute instance_attributes[] = {
        {6, 0u, rhi::VertexFormat::Float4},
        {7, 16u, rhi::VertexFormat::Float4},
        {8, 32u, rhi::VertexFormat::Float4},
        {9, 48u, rhi::VertexFormat::Float4},
    };
    if (std::filesystem::exists(paths.shaders / "pbr_instanced.vert.spv")) {
        shader_desc.instanced_vertex_path = paths.shaders / "pbr_instanced.vert.spv";
        shader_desc.instance_attributes = instance_attributes;
        shader_desc.instance_stride = sizeof(Mat4);
    }

 // The library family lives in `PbrPipelines.cpp`; the aliases below keep every later call site
 // unchanged.
    pbr_sample::PipelineLibraries pipelines(device);
    const pbr_sample::PipelineInputs pipeline_inputs{
        shader_desc,
        paths,
        layouts,
        options,
        ambient_volume_layout,
        umbra_receiver_layout ? umbra_receiver_layout.get() : nullptr,
        strata_geometry_layout ? strata_geometry_layout.get() : nullptr,
        bindless_active ? &bindless_textures.layout() : nullptr,
        character.gpu_skin_active ? &character.skin_cache.descriptor_layout() : nullptr,
        bindless_active,
        umbra_active,
        strata_geometry_enabled};
    if (!pipelines.load(pipeline_inputs)) {
        return 1;
    }
 // A page vertex stage that refused to load downgrades the geometry tier, exactly as the inline
 // gate did.
    strata_geometry_enabled = pipelines.strata_geometry_enabled;
    renderer::ShaderLibrary& shaders = pipelines.shaders;
    renderer::ShaderLibrary& strata_page_shaders = pipelines.strata_page_shaders;
    renderer::ShaderLibrary& strata_page_skinned_shaders = pipelines.strata_page_skinned_shaders;
    renderer::ShaderLibrary& strata_page_vtex_shaders = pipelines.strata_page_vtex_shaders;
    renderer::ShaderLibrary& strata_page_skinned_vtex_shaders = pipelines.strata_page_skinned_vtex_shaders;
    renderer::ShaderLibrary& bindless_shaders = pipelines.bindless_shaders;
    renderer::ShaderLibrary& bindless_umbra_shaders = pipelines.bindless_umbra_shaders;
    renderer::ShaderLibrary& bindless_vtex_shaders = pipelines.bindless_vtex_shaders;
    renderer::ShaderLibrary& vtex_shaders = pipelines.vtex_shaders;
    renderer::ShaderLibrary& vtex_umbra_shaders = pipelines.vtex_umbra_shaders;
    renderer::ShaderLibrary& bindless_vtex_umbra_shaders = pipelines.bindless_vtex_umbra_shaders;
    renderer::ShaderLibrary& scene_cull_shaders = pipelines.scene_cull_shaders;
    renderer::ShaderLibrary& umbra_shaders = pipelines.umbra_shaders;
    renderer::ShaderLibrary& skin_shaders = pipelines.skin_shaders;
    renderer::ShaderLibrary& skin_umbra_shaders = pipelines.skin_umbra_shaders;
    bool& strata_page_shaders_ready = pipelines.strata_page_shaders_ready;
    bool& strata_page_skinned_shaders_ready = pipelines.strata_page_skinned_shaders_ready;
    bool& strata_page_prev_palette_ready = pipelines.strata_page_prev_palette_ready;
    bool& strata_page_vtex_ready = pipelines.strata_page_vtex_ready;
    bool& strata_page_skinned_vtex_ready = pipelines.strata_page_skinned_vtex_ready;
    std::array<bool, 2>& transparent_page_ready = pipelines.transparent_page_ready;
    std::array<std::unique_ptr<rhi::Pipeline>, 2>& transparent_page_pipeline =
        pipelines.transparent_page_pipeline;
    std::unique_ptr<rhi::DescriptorSetLayout>& scene_cull_material_layout =
        pipelines.scene_cull_material_layout;

 // --- P1 virtual texturing ---------------------------------------------------
 // A virtual product replaces a surface's base colour. Every surface owns its
 // own residency model, page table, atlas and feedback plane; the forward and
 // deferred permutations share the same descriptor set, so there is no second
 // CPU page table. The feature-off run never creates these objects.
    pbr_sample::VtexScenes vtex;
    if (options.vtex) {
 // Every surface is created here or the run aborts: a half-built virtual product would bind a
 // set 4 with no residency behind it.
        const pbr_sample::VtexSceneInputs vtex_inputs{
            device,  paths,         options,       vtex_layout.get(), draw_items, floor_item,
            checker, demo_textures, scene_builder, material_context,  *plane_mesh};
        if (!pbr_sample::build_vtex_scenes(vtex_inputs, vtex)) {
            return 1;
        }
    }

 // Depth-only shadow pipelines: opaque (no fragment stage) and alpha-masked variants.
    const std::vector<u8> shadow_vertex_code =
        pbr_sample::read_binary_file(paths.shaders / "shadow_depth.vert.spv");
    const std::vector<u8> shadow_skinned_vertex_code =
        pbr_sample::read_binary_file(paths.shaders / "shadow_depth_skinned.vert.spv");
 // Cache vertex modules stay empty when --gpu-skin is off, so the palette path
 // never pays for the extra shader load or pipeline layout.
    std::vector<u8> shadow_skin_cache_vertex_code;
    std::vector<u8> umbra_shadow_skin_cache_vertex_code;
    if (character.gpu_skin_active) {
        shadow_skin_cache_vertex_code =
            pbr_sample::read_binary_file(paths.shaders / "shadow_depth_skincache.vert.spv");
        if (umbra_active || lux_shadows_active) {
            umbra_shadow_skin_cache_vertex_code =
                pbr_sample::read_binary_file(paths.shaders / "shadow_depth_umbra_skincache.vert.spv");
        }
        if (shadow_skin_cache_vertex_code.empty() ||
            ((umbra_active || lux_shadows_active) && umbra_shadow_skin_cache_vertex_code.empty())) {
            WHALE_LOG_ERROR("app", "failed to read the GPU skin cache shadow shaders");
            return 1;
        }
    }
    const std::vector<u8> shadow_fragment_code =
        pbr_sample::read_binary_file(paths.shaders / "shadow_depth.frag.spv");
    if (shadow_vertex_code.empty() || shadow_skinned_vertex_code.empty() || shadow_fragment_code.empty()) {
        WHALE_LOG_ERROR("app", "failed to read shadow depth shaders");
        return 1;
    }
    renderer::ShadowPipelineCache shadow_pipelines;
    renderer::OutlinePass outline_pass;
    if (options.toon && !outline_pass.create(device, paths.shaders / "fullscreen.vert.spv",
                                             paths.shaders / "outline_edge.frag.spv")) {
        WHALE_LOG_ERROR("app", "failed to create the outline pass");
        return 1;
    }
    renderer::OutlineMaskPass outline_mask_pass;
    renderer::OutlineMode active_outline_mode = options.outline_mode;
    const bool wants_stencil = active_outline_mode == renderer::OutlineMode::Stencil ||
                               active_outline_mode == renderer::OutlineMode::Both;
    if (options.toon && wants_stencil) {
        const bool skin_cache_mask = character.gpu_skin_active;
        if (!outline_mask_pass.create(
                device, paths.shaders / "pbr.vert.spv", paths.shaders / "pbr_skinned.vert.spv",
                skin_cache_mask ? paths.shaders / "pbr_skincache_gbuffer.vert.spv" : std::filesystem::path{},
                paths.shaders / "outline_mask.frag.spv", *camera_layout, *active_material_layout,
                skin_cache_mask ? &character.skin_cache.descriptor_layout() : nullptr)) {
            WHALE_LOG_WARN("app", "object-mask outline unavailable; falling back to depth edges");
            active_outline_mode = renderer::OutlineMode::Depth;
        }
    }
    const rhi::VertexAttribute shadow_attributes[] = {
        {0, static_cast<u32>(offsetof(renderer::MeshVertex, position)), rhi::VertexFormat::Float3},
        {2, static_cast<u32>(offsetof(renderer::MeshVertex, uv)), rhi::VertexFormat::Float2},
        {4, static_cast<u32>(offsetof(renderer::MeshVertex, joints)), rhi::VertexFormat::Float4},
        {5, static_cast<u32>(offsetof(renderer::MeshVertex, weights)), rhi::VertexFormat::Float4},
    };
    const rhi::VertexAttribute shadow_static_attributes[] = {shadow_attributes[0], shadow_attributes[1]};
    renderer::ShadowPipelineDesc shadow_pipeline_desc;
    shadow_pipeline_desc.vertex_spirv = shadow_vertex_code;
    shadow_pipeline_desc.skinned_vertex_spirv = shadow_skinned_vertex_code;
    shadow_pipeline_desc.skin_cache_vertex_spirv = shadow_skin_cache_vertex_code;
    shadow_pipeline_desc.skin_cache_layout =
        character.gpu_skin_active ? &character.skin_cache.descriptor_layout() : nullptr;
    shadow_pipeline_desc.alpha_fragment_spirv = shadow_fragment_code;
    shadow_pipeline_desc.attributes = shadow_static_attributes;
    shadow_pipeline_desc.skinned_attributes = shadow_attributes;
 // GPU-driven casters (`--scene-cull`): the depth-only module that takes the model matrix from
 // per-instance attributes, so one indirect draw can cover a whole cascade. Optional; without the
 // module every caster keeps the per-item draw.
    std::vector<u8> shadow_instanced_vertex_code =
        pbr_sample::read_binary_file(paths.shaders / "shadow_depth_instanced.vert.spv");
    const rhi::VertexAttribute shadow_instance_attributes[] = {
        {6, 0u, rhi::VertexFormat::Float4},
        {7, 16u, rhi::VertexFormat::Float4},
        {8, 32u, rhi::VertexFormat::Float4},
        {9, 48u, rhi::VertexFormat::Float4},
    };
    shadow_pipeline_desc.instanced_vertex_spirv = shadow_instanced_vertex_code;
    shadow_pipeline_desc.instance_attributes = shadow_instance_attributes;
    shadow_pipeline_desc.instance_stride = static_cast<u32>(sizeof(Mat4));
    shadow_pipeline_desc.shadow_layout = shadow_depth_layout.get();
    shadow_pipeline_desc.material_layout = active_material_layout;
    shadow_pipeline_desc.vertex_stride = sizeof(renderer::MeshVertex);
    shadow_pipeline_desc.cull_front_faces = false;
    if (!shadow_pipelines.create(device, shadow_pipeline_desc)) {
        WHALE_LOG_ERROR("app", "failed to create the shadow pipeline cache");
        return 1;
    }

 // Paged shadow pages use the same depth-only vertex modules compiled with push constants.
 // The pipeline cache stores spans into these vectors, so they must outlive the cache.
    renderer::ShadowPipelineCache umbra_shadow_pipelines;
    std::vector<u8> umbra_vertex_code;
    std::vector<u8> umbra_skinned_vertex_code;
    if (umbra_active || lux_shadows_active) {
        umbra_vertex_code = pbr_sample::read_binary_file(paths.shaders / "shadow_depth_umbra.vert.spv");
        umbra_skinned_vertex_code =
            pbr_sample::read_binary_file(paths.shaders / "shadow_depth_umbra_skinned.vert.spv");
        if (umbra_vertex_code.empty() || umbra_skinned_vertex_code.empty()) {
            WHALE_LOG_ERROR("app", "failed to read paged shadow depth shaders");
            return 1;
        }
        renderer::ShadowPipelineDesc umbra_pipeline_desc = shadow_pipeline_desc;
        umbra_pipeline_desc.vertex_spirv = umbra_vertex_code;
        umbra_pipeline_desc.skinned_vertex_spirv = umbra_skinned_vertex_code;
        umbra_pipeline_desc.skin_cache_vertex_spirv = umbra_shadow_skin_cache_vertex_code;
        umbra_pipeline_desc.per_page_matrix = true;
        if (!umbra_shadow_pipelines.create(device, umbra_pipeline_desc)) {
            WHALE_LOG_ERROR("app", "failed to create the paged shadow pipeline cache");
            return 1;
        }
    }

 // Architecture step 3a: the renderer's declared input is a snapshot, not the sample's draw vector. The
 // sample still drives its own loops (step 3b moves the opaque pass, then shadows, then lighting), so
 // today this is a shadow snapshot: filling it now is what lets the passes migrate one at a time with the
 // frame byte-identical, and the gates on `SceneData` are already in place.
    renderer::SceneData scene_snapshot;
 // The content side of the frame (tables, storage, policy, streaming, inspector) lives in its own file:
 // `main.cpp` keeps the draw list and the frame, this keeps what the renderer is looking at.
    pbr_assets::AssetPipeline assets;
    scene::SystemCollection frame_systems;

    renderer::RenderPhasePlan render_phase_plan;
    usize declared_group_count = 0;
    {
        (void)scene_snapshot.begin_frame(1u);
        for (usize index = 0; index < draw_items.size(); ++index) {
            const DrawItem& item = draw_items[index];
            renderer::ScenePrimitive primitive;
 // Handles are the sample's own table indices; the uploader resolves them, the snapshot never
 // touches an object.
            primitive.mesh = static_cast<u32>(index);
            primitive.material = static_cast<u32>(index);
            primitive.submesh = item.submesh;
            primitive.transform = item.model;
            primitive.bounds = item.bounds;
            primitive.id = static_cast<u32>(index);
 // Content identity: derived from the item's index so it is stable across frames and across a
 // reload, which is exactly what `AssetTable`'s revision is keyed on. A cooked scene would use the
 // id from the package; a procedural one derives it, and nothing in the renderer cares which.
            primitive.mesh_asset = {0x0001ull, static_cast<u64>(index) + 1ull};
            primitive.material_asset = {0x0002ull, static_cast<u64>(index) + 1ull};
            if (item.cast_shadow) {
                primitive.flags |= renderer::kScenePrimitiveCastsShadow;
            }
            if (item.double_sided) {
                primitive.flags |= renderer::kScenePrimitiveDoubleSided;
            }
            if (item.skinned) {
                primitive.flags |= renderer::kScenePrimitiveSkinned;
            }
            if (item.alpha_mask) {
                primitive.flags |= renderer::kScenePrimitiveAlphaMask;
            }
            (void)scene_snapshot.add_primitive(primitive);
        }
 // The tables, their storage, the upload policy and the streaming driver all live in `AssetPipeline`.
        assets.describe(draw_items, scene_snapshot);
        assets.register_systems(frame_systems, scene_snapshot);
        WHALE_LOG_INFO("scene", "asset chain: {} mesh(es), {} material(s)", assets.meshes().size(),
                       assets.materials().size());

        WHALE_LOG_INFO("scene", "snapshot: {} primitive(s), {} casting, {} double sided, {} skinned",
                       scene_snapshot.primitive_count(),
                       scene_snapshot.count_primitive_flag(renderer::kScenePrimitiveCastsShadow),
                       scene_snapshot.count_primitive_flag(renderer::kScenePrimitiveDoubleSided),
                       scene_snapshot.count_primitive_flag(renderer::kScenePrimitiveSkinned));
    }

 // The GPU-driven path (arena batch + one culler per batch and cascade) lives in `PbrCullSetup.cpp`;
 // it degrades to per-item draws on its own and says why in the log.
    pbr_cull::CullSetup cull;
    cull.build(device, paths.shaders, options.scene_cull, scene_cull_material_layout.get(),
               scene_builder.arena_sources(), draw_items);
 // Flat alias: the frame's lambdas capture it by reference, and a member path cannot appear in a capture
 // list.
    pbr_sample::SceneCullSetup& scene_cull = cull.scene_cull;
    std::vector<std::unique_ptr<renderer::cull::SceneCuller>>& shadow_cullers = cull.shadow_cullers;
    bool& shadow_batch_ready = cull.shadow_batch_ready;

 // R10 sky: transmittance LUT (one-shot bake), per-frame sky-view LUT, and the visible sky.
 // Moved to PbrAtmosphere.cpp; the frame loop and the shadow-debug pipeline keep the flat
 // names below.
    AtmosphereSetup atmosphere;
    if (!setup_atmosphere(device, paths.shaders, *camera_layout, options, atmosphere)) {
        return 1;
    }
    const std::vector<u8>& sky_vertex_code = atmosphere.sky_vertex_code;
    renderer::SkyAtmospherePass& sky = atmosphere.sky;
    renderer::VolumetricFogPass& fog_pass = atmosphere.fog_pass;
    renderer::FroxelGrid& fog_grid = atmosphere.fog_grid;

 // Local fog volumes (opt-in `--local-fog`): the authored demo set is packed into a per-view
 // record/tile set once per frame and handed to the fog pass, which injects it into the froxel
 // march. The state stays in scope as long as the pass does; the volumes are immutable.
    const std::span<const renderer::local_fog::Volume> local_fog_volumes =
        options.local_fog ? local_fog_demo_volumes() : std::span<const renderer::local_fog::Volume>();
    renderer::local_fog::View local_fog_view;
    f32 local_fog_gain = 1.0f;
    bool local_fog_calibration_done = false;
 // Set when the splat pass is added to this frame's graph; suppresses the
 // froxel injection so the two local-fog paths never double-count.
    bool lfv_splat_active = false;
    if (options.local_fog) {
        WHALE_LOG_INFO("app", "Local fog volumes: {} volume(s), global start {} m", local_fog_volumes.size(),
                       static_cast<double>(renderer::local_fog::global_start_distance(10.0f)));
    }

 // The visible sky pass always owns a white/zeroed SkyAO fallback; bind the filtered map now
 // that the sky resources exist. bind_cloud_sky_ao(nullptr-state) is a no-op when disabled.
    bind_cloud_sky_ao(sky, cloud_sky_ao);

 // Atmosphere multiple-scattering follows the SkyAO gate: the bake pass writes the transfer
 // LUT and the sky-view march samples it per atmosphere sample.
    MultiScatterSetup multiscatter;
    if (!setup_multi_scatter(device, paths.shaders, options, sky, multiscatter)) {
        return 1;
    }

 // R12 volumetric clouds: opt-in. setup_clouds logs and degrades to the no-cloud path when
 // the device cannot run the trace, so the sample never fails because of this lane.
    CloudSetup clouds;
    (void)setup_clouds(device, paths.shaders, options, cloud_noise, options.width, options.height, clouds);
    renderer::VolumetricCloudPass& cloud_pass = clouds.pass;

 // CLOUD_PER_SAMPLE_ATMOSPHERE_TRANSMITTANCE samples the sky bake's transmittance LUT inside
 // the cloud trace (VolumetricCloud.usf:869-873). The pass keeps a white fallback until this
 // bind, so the disabled permutation never reads an unbound descriptor.
    if (sky.valid() && cloud_pass.valid()) {
        cloud_pass.set_transmittance_lut(device, *sky.transmittance());
    }

 // --- GPU particles (compute simulation + indirect renderers) ----------------
 // Off by default. The demo spawns 100k sparks, 20k ribbon trails, soft smoke
 // and a small light field when --ember is present. Moved to PbrEmber.cpp;
 // the declarations stay here because the pass owns GPU state for the whole
 // run and the CPU fallback keeps the SDF pointer alive.
    renderer::EmberPass ember_pass;
 // Lifetime: the CPU fallback keeps this pointer for the whole run.
    ember::MeshSdfVolume ember_sdf_demo;
    bool ember_sdf_ready = false;
    (void)setup_ember_particles(device, paths.shaders, options, ember_pass, ember_sdf_demo, ember_sdf_ready);

 // --- R1 GBuffer + deferred lighting -----------------------------------------
 // Forward remains the default path. The deferred branch draws opaque PBR materials into a
 // four-target GBuffer and lights it with one fullscreen compute pass; every permutation
 // lives in PbrGBuffer so the pass ownership is one object.
    pbr_sample::GBufferPipelines deferred;
    {
        const pbr_sample::GBufferCreateInputs gbuffer_inputs{
            device,
            paths,
            options,
            layouts,
            &bindless_textures.layout(),
            layouts.bindless_empty_layout.get(),
            scene_cull_material_layout.get(),
            character.gpu_skin_active ? &character.skin_cache.descriptor_layout() : nullptr,
            strata_geometry_layout.get(),
            std::span<const rhi::VertexAttribute>(attributes),
            std::span<const rhi::VertexAttribute>(static_attributes),
            std::span<const rhi::VertexAttribute>(instance_attributes),
            deferred_enabled,
            bindless_active,
            umbra_active,
            character.gpu_skin_active,
            strata_page_shaders_ready,
            strata_page_skinned_shaders_ready,
            strata_page_prev_palette_ready};
        if (!deferred.create(gbuffer_inputs)) {
            return 1;
        }
    }

 // --- Lux many-light lane ---------------------------------------------
 // Off by default. The lane owns the per-slot cluster cullers, the deferred extension pass,
 // the light-function atlas and the instanced demo orbs; `lux_enabled` stays here because
 // several later passes branch on it.
    pbr_sample::LuxLane lux(device, paths);
    if (lux_enabled) {
        std::array<const rhi::Buffer*, kMaxFramesInFlight> lux_camera_buffers{};
        for (u32 slot = 0; slot < device.frames_in_flight(); ++slot) {
            lux_camera_buffers[slot] = frames[slot].camera.get();
        }
        const pbr_sample::LuxCreateInputs lux_inputs{options, lux_camera_buffers, sizeof(CameraUniforms)};
        const pbr_sample::LuxCreateResult lux_result = lux.create(lux_inputs);
        if (lux_result == pbr_sample::LuxCreateResult::Failed) {
            return 1;
        }
        lux_enabled = lux_result == pbr_sample::LuxCreateResult::Ok;
    }

 // --- R12 Glint probe GI and L2 surface cache ---------------------------------
 // Optional and off by default. The volume is a uniform DDGI grid over the courtyard; probe
 // rays are traced against per-draw AABBs plus a ground slab. `--gi-probes` shows the probe
 // irradiance; `--glint` alone replaces the deferred diffuse IBL ambient with the probe field
 // (blended back to IBL per pixel by the coverage term; the two terms are never added).
    pbr_sample::GlintScene glint;
    {
        const pbr_sample::GlintSceneInputs glint_inputs{device, paths, options, draw_items, sun};
        if (!pbr_sample::setup_glint(glint_inputs, glint, glint_enabled)) {
            return 1;
        }
    }

 // --- R4 decal atlas and pass -------------------------------------------------
 // The demo ships a procedural 2x2 atlas (splat, rings, warning stripes, crack) plus a normal
 // atlas derived from the same coverage so the normal blend is visible. The packer itself is
 // the tested renderer::DecalAtlasLayout/pack_decal_atlas code. Moved to PbrDecalAtlas.cpp.
    DecalAtlasAssets decal_atlas = build_decal_atlas_assets(device);
 // --- R4 decal atlas aliases (the pass moved to PbrDecals.cpp) ---
    std::unique_ptr<rhi::Texture>& decal_albedo_texture = decal_atlas.albedo_texture;
    std::unique_ptr<rhi::Texture>& decal_normal_texture = decal_atlas.normal_texture;

    std::vector<renderer::DecalDesc> decal_descs;
    renderer::DecalFrameState decal_state;
    std::array<const rhi::DescriptorSet*, kMaxFramesInFlight> decal_frame_sets{};
    renderer::DecalPass decal_pass;
 // --- R4 decal pass (moved to PbrDecals.cpp; the early returns are unchanged) ---
    if (!setup_sample_decals(device, paths.shaders, camera_layout.get(), decal_atlas.layout,
                             decal_atlas.albedo_image, decal_atlas.albedo_texture.get(),
                             decal_atlas.normal_texture.get(), decals_enabled, decal_descs, decal_pass)) {
        return 1;
    }
    renderer::TonemapPass tonemap;
    if (!tonemap.create(device, paths.shaders / "fullscreen.vert.spv", paths.shaders / "tonemap.frag.spv")) {
        WHALE_LOG_ERROR("app", "failed to create the tonemap pass");
        return 1;
    }

 // v2 local-fog splat pass. The shader is built beside the engine shaders; a
 // missing module simply disables the additive local-fog contribution.
    renderer::LocalFogSplatPass lfv_splat;
    const std::vector<u8> lfv_splat_code = pbr_sample::read_binary_file(paths.shaders / "lfv_splat.comp.spv");
    if (!lfv_splat_code.empty()) {
        (void)lfv_splat.create(device, lfv_splat_code);
    }

    renderer::BloomPass bloom;
    if (!bloom.create(device, paths.shaders / "fullscreen.vert.spv", paths.shaders / "bloom_setup.frag.spv",
                      paths.shaders / "bloom_down.frag.spv", paths.shaders / "bloom_up.frag.spv")) {
        WHALE_LOG_ERROR("app", "failed to create the bloom pass");
        return 1;
    }

    renderer::TaaPass taa;
    if (!taa.create(device, paths.shaders / "fullscreen.vert.spv", paths.shaders / "taa_resolve.frag.spv")) {
        WHALE_LOG_ERROR("app", "failed to create the TAA pass");
        return 1;
    }
    renderer::TaaSettings taa_settings;
    taa_settings.enabled = options.taa;
    taa_settings.sharpen = options.taa_sharpen;

 // T1 temporal super resolution. A creation failure falls back to TAA (or no temporal
 // resolve when TAA is off) instead of failing the sample.
    renderer::rivet::RivetPass rivet_pass;
    renderer::rivet::RivetSettings rivet_settings;
    const renderer::rivet::RivetQualityProfile rivet_profile =
        renderer::rivet::quality_profile(options.rivet_quality);
    bool rivet_enabled = options.rivet;
    if (rivet_enabled) {
        if (!rivet_pass.create(
                device, paths.shaders / "fullscreen.vert.spv", paths.shaders / "rivet_resolve.frag.spv",
                paths.shaders / "rivet_upscale.frag.spv", paths.shaders / "rivet_sharpen.frag.spv")) {
            WHALE_LOG_WARN("app", "Rivet is unavailable on this device; falling back to TAA");
            rivet_enabled = false;
            taa_settings.enabled = options.taa;
        }
 // The ladder profile supplies the quality point; explicit flags still win.
        rivet_settings = rivet_profile.settings;
        rivet_settings.enabled = rivet_enabled;
        rivet_settings.upscale = options.rivet_scale;
        if (options.rivet_sharpness_set) {
            rivet_settings.sharpness = options.rivet_sharpness;
        }
        rivet_settings.debug = options.rivet_debug;
        if (options.rivet_cop) {
            rivet_settings.cop = true;
            rivet_settings.cop_radius = options.rivet_cop_radius;
        }
    }
 // The scene renders at output / upscale while every presentation stage stays at output
 // resolution. A scale of 1.0 keeps the pre-lane extent exactly. Rivet owns the scale when it
 // is active; otherwise a quality preset or --render-scale selects it.
    const whale::f32 render_scale = rivet_enabled ? 1.0f / std::clamp(rivet_settings.upscale, 1.0f, 4.0f)
                                                  : std::clamp(options.render_scale, 0.25f, 1.0f);
    renderer::rivet::HistoryGuard rivet_history_guard;
    if (rivet_enabled) {
        rivet_pass.resize(device, rivet_settings.upscale);
        const whale::renderer::Extent2D internal = rivet_pass.internal_extent();
        const whale::renderer::Extent2D output = rivet_pass.output_extent();
        WHALE_LOG_INFO("rivet",
                       "Rivet active: {}x{} internal -> {}x{} output ({:.2f}x upscale), "
                       "mode {} (cost {:.2f}x), sharpness {:.2f}, clamp {} r{}, history filter {}, "
                       "reconstruction {}, COP {} (radius {})",
                       internal.width, internal.height, output.width, output.height, rivet_settings.upscale,
                       renderer::rivet::quality_name(rivet_profile.quality), rivet_profile.relative_cost,
                       rivet_settings.sharpness, rivet_settings.clamp_mode, rivet_settings.clamp_radius,
                       rivet_settings.history_filter, rivet_settings.reconstruction,
                       rivet_settings.cop ? "on" : "off", rivet_settings.cop_radius);
    }
    const whale::renderer::Extent2D scene_extent =
        renderer::render_extent(device.width(), device.height(), render_scale);

 // --- R3 screen-space effects --------------------------------------------------------------
 // Moved to PbrScreenSpace.cpp; the frame loop keeps the flat names below.
    ScreenSpaceSetup screen_space;
    setup_screen_space_effects(device, paths.shaders, options, screen_space);
    renderer::SsaoPass& ssao_pass = screen_space.ssao_pass;
    const renderer::SsrSettings& ssr_settings = screen_space.ssr_settings;
    renderer::SsrPass& ssr_pass = screen_space.ssr_pass;
    renderer::ScreenSpaceComposite& screen_space_composite = screen_space.screen_space_composite;

 // R9 post stack. A creation failure disables that one effect instead of failing the
 // sample: the stack must degrade gracefully on lavapipe and integrated GPUs.
 // Moved to PbrPost.cpp; the frame loop keeps the flat names below.
    PostStackState post_stack;
    setup_post_stack(device, paths.shaders, options, rivet_enabled, post_stack);
    renderer::MotionBlurPass& motion_blur_pass = post_stack.motion_blur_pass;
    renderer::DepthOfFieldPass& dof_pass = post_stack.dof_pass;
    renderer::ColorGradingPass& grading_pass = post_stack.grading_pass;
    renderer::MotionBlurSettings& motion_blur_settings = post_stack.motion_blur_settings;
    renderer::DepthOfFieldSettings& dof_settings = post_stack.dof_settings;
    bool& motion_blur_enabled = post_stack.motion_blur_enabled;
    bool& dof_enabled = post_stack.dof_enabled;
    bool& grading_enabled = post_stack.grading_enabled;

 // The shadow-map debug pipeline. Moved to PbrShadowDebug.cpp; the early
 // return stays here so the shutdown order is unchanged.
    std::unique_ptr<rhi::Pipeline> shadow_debug_pipeline;
    if (options.debug_shadow_map) {
        shadow_debug_pipeline =
            create_shadow_debug_pipeline(device, paths.shaders, *shadow_receiver_layout, sky_vertex_code);
        if (!shadow_debug_pipeline) {
            return 1;
        }
    }

 // The initial camera placement. Moved to PbrCamera.cpp; the per-frame loop
 // keeps using camera, camera_home*, scene_aspect and
 // previous_view_projection below.
    CameraPlacement camera_placement;
    camera_placement.strata_sw_ab = options.strata_sw_ab;
    camera_placement.strata_hzb_demo = options.strata_hzb_demo;
    camera_placement.color_chart_scene = color_chart_scene;
    camera_placement.courtyard_scene = courtyard_scene;
    camera_placement.lamina_enabled = lamina_enabled;
    camera_placement.neutral_scene = neutral_scene;
    renderer::Camera camera;
    Vec3 camera_home{};
    f32 camera_home_yaw = 0.0f;
    f32 camera_home_pitch = 0.0f;
    place_sample_camera(camera, camera_placement, options, kColorChartCameraZ, kNeutralCameraFar, camera_home,
                        camera_home_yaw, camera_home_pitch);
    const auto scene_aspect = [&scene_extent]() {
        return static_cast<f32>(scene_extent.width) / static_cast<f32>(std::max(1u, scene_extent.height));
    };
    Mat4 previous_view_projection = camera.view_projection(scene_aspect());
    u32 jitter_index = 0;

    pbr_sample::StrataSoftwareGeometry strata_sw_geometry;
    pbr_sample::StrataSoftwareResult strata_sw_state;
    if (options.strata_sw) {
        const pbr_sample::StrataSoftwareInputs strata_sw_inputs{
            options,      device,       paths,        strata_sw_pass,
            scene_extent.width, scene_extent.height, camera.view_projection(scene_aspect()),
            strata_sw_gbuffer_enabled, strata_sw_ab, strata_sw_ab_textures};
        strata_sw_state = pbr_sample::setup_strata_software(strata_sw_inputs, strata_sw_geometry);
        strata_sw_ready = strata_sw_state.ready;
        strata_sw_gbuffer_active = strata_sw_state.gbuffer_active;
    }

    ShadowSettings shadow_settings;
    shadow_settings.cascade_count = options.cascade_count;
    shadow_settings.resolution = options.shadow_resolution;
    shadow_settings.normal_bias = options.normal_bias;
    shadow_settings.constant_bias = options.constant_bias;
    shadow_settings.max_distance = 120.0f;
    shadow_settings.pcss = options.pcss;
    shadow_settings.pcss_light_size = options.shadow_softness;
    shadow_settings.pcss_blocker_samples = options.pcss_blocker_samples;
    shadow_settings.pcss_filter_samples = options.pcss_filter_samples;
    std::vector<ShadowCascade> shadow_cascades;
 // `--cache-cascades`: per-cascade re-render verdicts for the frame being recorded. Every entry is
 // true unless the cache is on, so the flag-off path is the old unconditional cascade redraw.
    std::vector<bool> cascade_rerender;
    renderer::cull::CascadeCache cascade_cache;
    {
        renderer::cull::CascadeCacheConfig cascade_cache_config;
        cascade_cache_config.enabled = options.cache_cascades;
        cascade_cache.set_config(cascade_cache_config);
    }
 // Version that the cache compares: bumped whenever the caster set changes (an item moved, or the
 // draw list itself changed). Snapshots the same way the paged shadow path tracks models.
    u64 shadow_caster_version = 0;
    std::vector<Mat4> shadow_caster_models;
    std::vector<u8> shadow_caster_valid;
    renderer::umbra::UmbraFramePlan umbra_plan;
    std::vector<Mat4> previous_draw_models(draw_items.size(), Mat4::identity());
    std::vector<bool> previous_draw_valid(draw_items.size(), false);
    Vec3 previous_light_direction{};
    bool previous_light_valid = false;
    u64 umbra_reported_frame = 0;

    Vec3 directional_direction = sun.direction;
 // The lighting UBO stores the surface-to-light direction; cascades need the travel direction.
    Vec3 light_travel_direction = -directional_direction;
    const f32 calibrated_ev100 = std::clamp(sun.suggested_ev100(), -4.0f, 1.0f);
    const f32 ev100 = options.ev100_set ? options.ev100 : calibrated_ev100;
    f32 exposure = renderer::pbr::exposure_from_ev100(ev100, 1.2f);
    WHALE_LOG_INFO("app", "exposure: sun-calibrated EV100 {:.3f}, using EV100 {:.3f}, manual exposure {:.4f}",
                   calibrated_ev100, ev100, exposure);

    renderer::AutoExposure auto_exposure;
    if (!auto_exposure.create(
            device, paths.shaders / "fullscreen.vert.spv", paths.shaders / "luminance_first.frag.spv",
            paths.shaders / "luminance_reduce.frag.spv", paths.shaders / "exposure_adapt.frag.spv", exposure,
            paths.shaders / "exposure_histogram.comp.spv", paths.shaders / "exposure_percentile.comp.spv")) {
        WHALE_LOG_ERROR("app", "failed to create automatic exposure");
        return 1;
    }
    auto_exposure.set_mode(options.auto_exposure);
    renderer::ExposureSettings exposure_settings;
    exposure_settings.key = options.exposure_key;
 // The courtyard is a hero scene: the sunlit stone should sit around mid-grey. The sky
 // dominates a plain mean meter, so the automatic path needs a fixed artistic lift. A caller
 // that passes --exposure-compensation keeps full control.
    const f32 courtyard_exposure_compensation =
        courtyard_look && !options.exposure_compensation_explicit ? 0.6f : 0.0f;
    exposure_settings.compensation = options.exposure_compensation + courtyard_exposure_compensation;
    if (courtyard_exposure_compensation > 0.0f) {
        WHALE_LOG_INFO("app", "courtyard exposure: auto compensation {:+.2f} EV",
                       static_cast<double>(courtyard_exposure_compensation));
    }
    exposure_settings.speed_up = options.exposure_speed_up;
    exposure_settings.speed_down = options.exposure_speed_down;
    exposure_settings.manual_ev100 = ev100;
    exposure_settings.manual_compensation = 1.2f;
    exposure_settings.percentile =
        options.auto_exposure_percentile_set ? options.auto_exposure_percentile : 0.0f;

    LightUniforms light_data{};
    light_data.direction = Vec4(directional_direction, 0.0f);
    light_data.color = Vec4(sun.color * sun.direct_intensity, 1.0f);
    light_data.ambient = Vec4(0.0f, 0.0f, 0.0f, 1.0f);
 // Lux takes over the local lights; the base deferred pass keeps the directional sun.
    light_data.counts = Vec4(lux_enabled ? 0.0f : 2.0f, 0.0f, 0.0f, 0.0f);
    if (courtyard_look) {
 // Hero-courtyard fill: a warm practical on the character's left, a cool sky-bounce fill
 // on the right, and a cool wall wash behind the character. Units are candela with a
 // metre range; the shader applies the range-windowed inverse-square falloff.
        light_data.counts = Vec4(lux_enabled ? 0.0f : 3.0f, 0.0f, 0.0f, 0.0f);
 // Warm key: a practical on the character's left, just inside the view.
        light_data.lights[0].position_range = Vec4(-2.2f, 2.6f, 7.8f, 10.0f);
        light_data.lights[0].color_intensity = Vec4(60.0f, 33.0f, 14.4f, 1.0f);
        light_data.lights[0].direction_type = Vec4(0.0f, -1.0f, 0.0f, 0.0f);
 // Cool sky-bounce fill from the right.
        light_data.lights[1].position_range = Vec4(2.0f, 2.3f, 8.2f, 9.0f);
        light_data.lights[1].color_intensity = Vec4(4.5f, 8.3f, 15.0f, 1.0f);
        light_data.lights[1].direction_type = Vec4(0.0f, -1.0f, 0.0f, 0.0f);
 // Cool wall wash: lifts the far brick wall without flattening the contact shadow.
        light_data.lights[2].position_range = Vec4(4.0f, 6.5f, -5.0f, 30.0f);
        light_data.lights[2].color_intensity = Vec4(80.0f, 112.0f, 176.0f, 1.0f);
        light_data.lights[2].direction_type = Vec4(0.0f, -1.0f, 0.0f, 0.0f);
        WHALE_LOG_INFO("app",
                       "courtyard look: 3 local lights (warm key 60 cd, cool fill 15 cd, cool wall "
                       "wash 176 cd), sun direct intensity {:.2f}",
                       static_cast<double>(sun.direct_intensity));
    } else {
        light_data.lights[0].position_range = Vec4(-4.2f, 2.6f, 2.4f, 11.0f);
        light_data.lights[0].color_intensity = Vec4(14.0f, 8.5f, 4.0f, 1.0f);
        light_data.lights[0].direction_type = Vec4(0.0f, -1.0f, 0.0f, 0.0f);
        light_data.lights[1].position_range = Vec4(4.4f, 2.2f, -2.2f, 11.0f);
        light_data.lights[1].color_intensity = Vec4(3.0f, 6.0f, 14.0f, 1.0f);
        light_data.lights[1].direction_type = Vec4(0.0f, -1.0f, 0.0f, 0.0f);
    }
    if (color_chart_scene) {
 // Pure emission: no direct, point or ambient light may perturb a patch measurement.
        light_data.color = Vec4(0.0f, 0.0f, 0.0f, 1.0f);
        light_data.counts = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    }

 // --- Lux demo light field --------------------------------------------
 // Deterministic seeds: 1,024 animated point/spot lights around the courtyard plus the two
 // static lights above. The orbs are drawn by one instanced call from the same data. The field
 // itself is pure data and lives in PbrLux; the per-slot frame buffers and the shadow atlas stay
 // here because they are per-frame state.
    pbr_sample::LuxLightField light_field;
 // World-space lights for the Glint surface cache (GIP-5), rebuilt with the Lux list.
    std::vector<renderer::GlintWorldLight> glint_world_lights;
    bool glint_local_lights_reported = false;
    if (lux_enabled) {
        light_field.seed(options, lux_budget.lights_per_pixel, static_cast<u32>(draw_items.size()));
    }

    const auto update_lux_lights = [&](f32 time) {
        if (!lux_enabled) {
            return;
        }
        light_field.update(time);
    };

 // Fills the GPU light list for one slot and uploads the light-function records.
    const auto rebuild_lux_view_lights = [&](const std::vector<u32>& shadow_handles, usize slot) {
        rhi::Buffer* light_function_records =
            slot < frames.size() ? frames[slot].lux_light_function_records.get() : nullptr;
        light_field.rebuild_view_lights(camera.view(), shadow_handles, light_function_records,
                                        static_cast<u32>(slot), draw_items, scene_builder.emissive(),
                                        camera.position());

 // Glint local lights (GIP-5). The radiosity solve used to know only the sun, so a lamp lit
 // the wall it faced and nothing bounced, and an emissive panel contributed no indirect light.
 // The same Lux lights and the same emissive proxies therefore also go into the surface
 // cache, ranked and truncated to its packed capacity. With no Lux lights and no emitters the
 // packed count is 0 and every Glint shader behaves exactly as before.
        if (glint.surfaces_enabled && options.glint_local_lights) {
            light_field.pack_glint_lights(true, glint_world_lights);
            renderer::GlintLocalLightsGpu packed_lights;
 // The block carries a rotating window over the ranked lights, so a scene with more
 // emitters than the block can hold still bounces all of them over a few frames. The
 // atlas history averages the rotations; the compensation factor keeps the energy.
            renderer::GlintLocalShadowConfig shadow_config;
            shadow_config.enabled = options.glint_local_shadows;
            shadow_config.max_traced = options.glint_local_shadow_max_rays == 0u
                                           ? renderer::kGlintLocalShadowMaxTraced
                                           : options.glint_local_shadow_max_rays;
            const u32 packed_count = renderer::glint_pack_local_lights(glint_world_lights, packed_lights,
                                                                       device.frame_index(), shadow_config);
            if (!glint.surface_pass.write_local_lights(packed_lights)) {
                WHALE_LOG_WARN("app", "Glint local-light upload failed; radiosity keeps the sun only");
            }
            if (!glint_local_lights_reported && packed_count > 0u) {
                WHALE_LOG_INFO("app", "Glint: {} local light(s) feed the surface cache", packed_count);
                glint_local_lights_reported = true;
            }
        }
    };
 // The scheduler owns the slot buffers, so this only picks the set and uploads it.
    const auto update_lux_shadows = [&](usize slot, u64 frame_index) {
        lux_shadows.update(light_field.lights, camera.position(), lux_shadows_active,
                           options.lux_shadow_debug, static_cast<u32>(slot), frame_index);
        rebuild_lux_view_lights(lux_shadows.shadow_handles, slot);
    };

 // Creates/recreates the per-slot cluster cullers when the viewport or camera planes change.
 // Each slot owns its staging buffers; the R2 culler is not designed for two frames in flight.
    const auto ensure_lux_runtime = [&]() -> bool {
        if (!lux_enabled) {
            return true;
        }
        const f32 aspect =
            static_cast<f32>(device.width()) / std::max(static_cast<f32>(device.height()), 1.0f);
 // The demo light field is capped at 4,096 by --lux-count; leave room for the two key
 // lights so the stress capture does not silently fall back to the plain deferred path.
        const u32 max_lights = std::max(2048u, options.lux_count + 2u) + light_field.emissive_proxy_budget;
        return lux.ensure_runtime(device.width(), device.height(), camera.near_plane(), camera.far_plane(),
                                  camera.projection(aspect), max_lights);
    };

 // The per-frame runtime state and tonemap decode. Moved to
 // PbrRuntimeState.cpp; the frame loop keeps the flat names below (the
 // key-edge latches are written there).
    RuntimeState runtime_state;
    decode_runtime_state(umbra_active, color_chart_scene, options, runtime_state);
    u32& debug_view = runtime_state.debug_view;
    bool& ibl_enabled = runtime_state.ibl_enabled;
    bool& ibl_key_previous = runtime_state.ibl_key_previous;
    bool& shadows_enabled = runtime_state.shadows_enabled;
    bool& shadow_key_previous = runtime_state.shadow_key_previous;
    bool& auto_exposure_key_previous = runtime_state.auto_exposure_key_previous;
    bool& outline_enabled = runtime_state.outline_enabled;
    bool& outline_key_previous = runtime_state.outline_key_previous;
    bool& toon_ramp_enabled = runtime_state.toon_ramp_enabled;
    bool& toon_ramp_key_previous = runtime_state.toon_ramp_key_previous;
    bool& time_minus_previous = runtime_state.time_minus_previous;
    bool& time_plus_previous = runtime_state.time_plus_previous;
    renderer::TonemapParams& tonemap_params = runtime_state.tonemap_params;
    const renderer::color::TonemapOperator& tonemap_operator = runtime_state.tonemap_operator;

    const u32 tonemap_srgb_flag = renderer::tonemap_needs_shader_encode(device.swapchain_format())
                                      ? renderer::TonemapFlagEncodeSrgb
                                      : 0u;
    const auto refresh_tonemap_post = [&]() {
        u32 flags = tonemap_srgb_flag;
        if (options.post.enabled(renderer::PostStackEffect::Vignette)) {
            flags |= renderer::TonemapFlagVignette;
        }
        if (options.post.enabled(renderer::PostStackEffect::FilmGrain)) {
            flags |= renderer::TonemapFlagFilmGrain;
        }
        if (options.post.enabled(renderer::PostStackEffect::Sharpen)) {
            flags |= renderer::TonemapFlagSharpen;
        }
        if (options.rivet_hud) {
            flags |= renderer::TonemapFlagHudChecker;
        }
        if (options.tonemap_dither) {
            flags |= renderer::TonemapFlagDither;
        }
        tonemap_params.flags = flags;
        const f32 aspect = device.height() == 0
                               ? 16.0f / 9.0f
                               : static_cast<f32>(device.width()) / static_cast<f32>(device.height());
        tonemap_params.vignette =
            Vec4(options.post.vignette_intensity, options.post.vignette_softness, aspect, 0.0f);
        tonemap_params.vignette_color = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
        tonemap_params.sharpen_grain = Vec4(options.post.sharpen, options.post.grain_shadows,
                                            options.post.grain_midtones, options.post.grain_highlights);
        tonemap_params.grain_range = Vec4(options.post.grain_shadows_max, options.post.grain_highlights_min,
                                          options.post.grain_highlights_max, 0.0f);
    };
    refresh_tonemap_post();

 // Architecture step 3c: the frame graph's lifetime belongs to `SceneRenderer`, not to the sample.
    renderer::SceneRenderer scene_renderer(device);
    renderer::FrameGraph* graph = nullptr;
 // Handles for `--ssr-readback`. They are refreshed whenever build_graph() runs; the final
 // frame's textures are still owned by the cached graph when the dump runs after end_frame().
    renderer::TextureHandle ssr_readback_depth = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle ssr_readback_normals = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle ssr_readback_material = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle ssr_readback_velocity = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle ssr_readback_scene = renderer::FrameGraph::kInvalid;
    renderer::TextureHandle ssr_readback_reflection = renderer::FrameGraph::kInvalid;
 // The exact HZB layout bound to SsrPass this graph. Kept for the readback dump so the test can
 // index the raw pyramid with the same (mip0, levels, half flag) the shader used.
    renderer::SsrHzbLayout ssr_readback_hzb_layout;
    renderer::ScreenSpaceView ssr_readback_view;
 // Capture order for --ssr-readback-frames > 1. Each subdirectory is written immediately after
 // its frame retires; the index is rewritten after every capture so the final file is complete.
    std::vector<SsrReadbackFrameEntry> ssr_readback_entries;
    bool graph_dirty = true;
 // Written by the graph's HZB build callback and read by the repair callback. It must outlive
 // build_graph(): the callbacks are stored in the graph and executed after the builder returns.
    bool strata_repair_ready = false;
 // Written by the same build callback and read by ssr.trace. A false value forces the linear
 // march for that frame; it is reset at build entry so a failed build never traces stale
 // pyramid data.
    bool ssr_hzb_frame_ready = false;
 // DoF is skipped above 0.5 m/frame; a change rebuilds the graph so the pass disappears
 // instead of paying for a no-op composite.
    bool dof_skip_active = false;
    Vec3 previous_camera_position{};
    bool have_previous_camera_position = false;
 // GPU-skin measurement, declared before build_graph so the skin.cache
 // callback can time the CPU fallback. The palette path uploads one 8 KiB
 // palette per character material every frame; the cache path uploads one
 // 16 KiB palette into the current slot. The fallback evaluates the cache on
 // the CPU and is reported separately.
    f64 skin_legacy_upload_ms = 0.0;
    f64 skin_cache_upload_ms = 0.0;
    f64 skin_cpu_fallback_ms = 0.0;
    u32 skin_upload_frames = 0;

    const auto build_graph = [&]() {
 // Stage map. build_graph() is one function because the frame graph is one object, but the
 // passes it registers fall into the stages below, in this order. Each stage starts with a
 // `// =====` banner so the ordering can be grepped instead of scrolled:
 //
 // preamble retire the previous graph, resize the offscreen target
 // targets graph start, cloud / cloud-shadow / sky-AO external targets, HZB ring,
 // visibility buffers, scene colour + depth + velocity
 // shadows CSM cascade layers, or the paged dynamic shadow pass
 // culling Strata item cull (indirect args for every geometry path)
 // hzb pyramid build + repair cull against this frame's depth
 // uploads GPU skin cache dispatch for this slot
 // geometry sky view LUT, opaque GBuffer or forward draws, transparent draws
 // lighting Lux cluster cull, decals, Glint probes and surface cache, deferred
 // lighting, Lux shading
 // effects Glint reflections, Ember particles, outlines, shadow-map debug
 // screen space SSAO, SSR, screen-space composite
 // composites volumetric fog, volumetric clouds
 // temporal Rivet upscale or TAA
 // post motion blur, depth of field, exposure, bloom, grading
 // output tonemap into the swapchain image or the headless target
 // edges keep every producer alive and order the final pass
 //
 // Nothing here may reorder within a stage without changing the image: the deferred
 // lighting pass reads the GBuffer, and every ambient term is added after it.
 // ===== preamble ====================================================
 // TAA history changes size here; retire the previous graph before replacing it.
        if (graph) {
            device.wait_idle();
        }
 // Headless capture writes into a persistent offscreen target, so it follows the device
 // extent on a resize just like the swapchain does. The wait above makes the old target
 // safe to destroy.
        if (options.headless && offscreen_target != nullptr &&
            (offscreen_target->width() != device.width() || offscreen_target->height() != device.height())) {
            rhi::TextureDesc offscreen_desc;
            offscreen_desc.width = device.width();
            offscreen_desc.height = device.height();
            offscreen_desc.format = device.swapchain_format();
            offscreen_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc;
            offscreen_desc.name = "headless_output";
            offscreen_target = device.create_texture(offscreen_desc);
            if (!offscreen_target) {
                WHALE_LOG_ERROR("app", "failed to recreate the headless output texture");
            } else {
                WHALE_LOG_INFO("app", "headless output resized to {}x{}", device.width(), device.height());
            }
        }
        taa.resize(device);
        if (rivet_enabled) {
 // Recreates the internal-resolution history; the first three frames write current
 // colour instead of sampling stale history.
            rivet_pass.resize(device, rivet_settings.upscale);
        }
        if (lux_enabled && !ensure_lux_runtime()) {
            WHALE_LOG_WARN("app", "Lux runtime creation failed; using the plain deferred path");
            lux_enabled = false;
            light_data.counts = Vec4(2.0f, 0.0f, 0.0f, 0.0f);
        }

 // ===== targets =====================================================
 // Rebuilt with the graph: the plan describes this frame's pass list, not the previous one's.
        render_phase_plan.clear();
        renderer::FrameGraph* next = &scene_renderer.begin_frame(render_scale);
        const renderer::TextureHandle backbuffer = next->import_backbuffer();
        const u32 scene_width = next->scene_width();
        const u32 scene_height = next->scene_height();

 // Cloud trace/composite targets are half the scene extent and must follow resize or
 // render-scale changes before the graph imports them. build_graph() retired the previous
 // graph above, so the old targets are safe to release.
        if (cloud_pass.valid()) {
            std::string cloud_error;
            if (!cloud_pass.resize(device, scene_width, scene_height, &cloud_error)) {
                WHALE_LOG_ERROR("app", "cloud target resize {}x{} failed: {}", scene_width, scene_height,
                                cloud_error);
            }
        }

 // Volumetric cloud shadows follow the cloud gate. The map is an external storage image
 // written by its own compute pass; the receiver samples it through set 3 rather than a
 // graph texture. Importing it lets the graph order the trace before every shading pass
 // that samples it. Resize also refreshes bindings 4/5 because the map may be recreated.
        renderer::TextureHandle cloud_shadow_handle = renderer::FrameGraph::kInvalid;
        if (cloud_shadows.active) {
            if (!resize_cloud_shadows(device, options, cloud_shadows)) {
                WHALE_LOG_ERROR("app", "cloud shadow map resize could not be applied");
            }
            for (u32 slot = 0; slot < device.frames_in_flight(); ++slot) {
                write_cloud_shadow_bindings(*frames[slot].shadow_set, cloud_shadows, slot);
                if (frames[slot].umbra.set) {
                    write_cloud_shadow_bindings(*frames[slot].umbra.set, cloud_shadows, slot);
                }
            }
            cloud_shadow_handle = next->import_texture(*cloud_shadows.pass.shadow_map());
            const renderer::TextureHandle shadow_writes[] = {cloud_shadow_handle};
            next->add_compute_pass("clouds.shadow", {}, shadow_writes,
                                   [&device, &cloud_shadows](rhi::CommandList& commands) {
                                       const u32 shadow_frame =
                                           static_cast<u32>(device.frame_index() % device.frames_in_flight());
                                       cloud_shadows.pass.record(commands, shadow_frame);
                                   });
            if (cloud_shadows.filter_ready) {
 // the reference's chain is "trace, then temporal reproject, then spatial gathers". The
 // filter writes pass-owned textures, so the receiver's imported handle is the
 // final output and the filter pass records right after the trace.
                const renderer::TextureHandle filter_writes[] = {
                    next->import_texture(*cloud_shadows.filter.output())};
                const renderer::TextureHandle filter_reads[] = {cloud_shadow_handle};
                next->add_compute_pass("clouds.shadow_filter", filter_reads, filter_writes,
                                       [&device, &cloud_shadows](rhi::CommandList& commands) {
                                           const u32 shadow_frame = static_cast<u32>(
                                               device.frame_index() % device.frames_in_flight());
                                           cloud_shadows.filter.record(commands, shadow_frame);
                                       });
                next->add_pass_dependency("clouds.shadow_filter", "clouds.shadow");
                cloud_shadow_handle = filter_writes[0];
            }
        }

 // Cloud SkyAO: the opt-in ground-level companion. Unlike the sun shadow map, the trace
 // is anchored under the camera and marches radially toward the ground
 // (VolumetricCloudRendering.cpp:1805-1854); the filter is the reference's 64-sample
 // PERMUTATION_SKYAO hemisphere integration, not a 2x2 gather. The visible sky pass
 // samples the result through set 1 bindings 2/3. The imported handles only order the
 // compute work before pbr.sky, which is the only consumer.
        renderer::TextureHandle cloud_sky_ao_handle = renderer::FrameGraph::kInvalid;
        if (cloud_sky_ao.active && !deferred_enabled) {
            if (!resize_cloud_sky_ao(device, options, cloud_sky_ao)) {
                WHALE_LOG_ERROR("app", "cloud SkyAO resize could not be applied");
            }
 // The filter output may have been reallocated by the resize above; refresh both the
 // sky descriptor's map and the filter's source binding.
            bind_cloud_sky_ao(sky, cloud_sky_ao);
            cloud_sky_ao_handle = next->import_texture(*cloud_sky_ao.trace.shadow_map());
            const renderer::TextureHandle trace_writes[] = {cloud_sky_ao_handle};
            next->add_compute_pass("clouds.sky_ao", {}, trace_writes,
                                   [&device, &cloud_sky_ao](rhi::CommandList& commands) {
                                       const u32 sky_ao_frame =
                                           static_cast<u32>(device.frame_index() % device.frames_in_flight());
                                       cloud_sky_ao.trace.record(commands, sky_ao_frame);
                                   });
            if (cloud_sky_ao.filter_ready) {
                const renderer::TextureHandle filter_writes[] = {
                    next->import_texture(*cloud_sky_ao.filter.output())};
                const renderer::TextureHandle filter_reads[] = {cloud_sky_ao_handle};
                next->add_compute_pass(
                    "clouds.sky_ao_filter", filter_reads, filter_writes,
                    [&cloud_sky_ao](rhi::CommandList& commands) { cloud_sky_ao.filter.record(commands); });
                next->add_pass_dependency("clouds.sky_ao_filter", "clouds.sky_ao");
                cloud_sky_ao_handle = filter_writes[0];
            }
        }

 // ===== targets (2/2) ================================================
 // The HZB ring is sized for the scene extent. A window resize (or a render-scale change)
 // changes that extent, so reallocate the ring and rebind every culler before any pass
 // records this frame. build_graph() already waited for the previous graph before it
 // replaces it, and the pass itself retires the old generation without a queue stall.
        if (strata_hzb_enabled &&
            (strata_hzb_pass.max_width() != scene_width || strata_hzb_pass.max_height() != scene_height)) {
            const u32 previous_width = strata_hzb_pass.max_width();
            const u32 previous_height = strata_hzb_pass.max_height();
            if (strata_hzb_pass.resize(scene_width, scene_height)) {
                std::array<const rhi::Buffer*, renderer::strata::kStrataHzbMaxFrameSlots> hzb_buffers{};
                for (u32 slot = 0; slot < strata_hzb_pass.slot_count(); ++slot) {
                    hzb_buffers[slot] = strata_hzb_pass.buffer_for_slot(slot);
                }
                const std::span<const rhi::Buffer* const> hzb_span(hzb_buffers.data(),
                                                                   strata_hzb_pass.slot_count());
                bool rebound = true;
                for (const std::unique_ptr<renderer::strata::StrataCuller>& culler : strata_cullers) {
                    rebound = culler->set_hzb_buffers(hzb_span) && rebound;
                }
                WHALE_LOG_INFO("strata",
                               "HZB pyramid resized {}x{} -> {}x{} (mip 0 {}x{}, {} levels); "
                               "history reset, {} culler(s) rebound (generation {})",
                               previous_width, previous_height, scene_width, scene_height,
                               strata_hzb_pass.mip0_width(scene_width),
                               strata_hzb_pass.mip0_height(scene_height), strata_hzb_pass.level_count(),
                               strata_cullers.size(), strata_hzb_pass.generation());
                if (!rebound) {
                    WHALE_LOG_ERROR("strata", "failed to rebind a culler to the resized HZB");
                }
            } else {
                WHALE_LOG_ERROR("strata",
                                "HZB resize {}x{} -> {}x{} failed; occlusion stays off until it succeeds",
                                previous_width, previous_height, scene_width, scene_height);
            }
        }

 // The visibility buffers were allocated at the startup scene extent. Only the GBuffer
 // path follows the scene extent; the standalone preview keeps its requested
 // `--strata-sw-res`. build_graph() already waited for the previous graph, so the pass can
 // destroy its old slot resources safely.
        if (strata_sw_ready && strata_sw_gbuffer_active &&
            (strata_sw_pass.width() != scene_width || strata_sw_pass.height() != scene_height)) {
            const u32 previous_width = strata_sw_pass.width();
            const u32 previous_height = strata_sw_pass.height();
            if (strata_sw_pass.resize(scene_width, scene_height)) {
                WHALE_LOG_INFO("strata", "visibility buffers resized {}x{} -> {}x{} ({} slot(s))",
                               previous_width, previous_height, scene_width, scene_height,
                               strata_sw_pass.slot_count());
 // The triangle records bake the view-projection. Rebuild them for the new
 // aspect; otherwise the A/B fixture stays stretched at the startup projection.
                const f32 aspect =
                    static_cast<f32>(scene_width) / static_cast<f32>(std::max(1u, scene_height));
                if (!strata_sw_pass.set_triangles(strata_sw_geometry.triangles,
                                                  camera.view_projection(aspect))) {
                    WHALE_LOG_ERROR("strata", "visibility triangle re-upload after resize failed; "
                                              "falling back to the mesh GBuffer");
                    strata_sw_ready = false;
                    strata_sw_gbuffer_active = false;
                }
            } else {
                WHALE_LOG_ERROR("strata",
                                "visibility resize {}x{} -> {}x{} failed; falling back to the mesh GBuffer",
                                previous_width, previous_height, scene_width, scene_height);
                strata_sw_ready = false;
                strata_sw_gbuffer_active = false;
            }
        }

 // Scene targets. Deferred consumes the GBuffer depth/velocity directly; forward keeps its
 // own HDR/depth/velocity trio.
        renderer::TextureHandle hdr = renderer::FrameGraph::kInvalid;
        renderer::TextureHandle depth = renderer::FrameGraph::kInvalid;
        renderer::TextureHandle velocity = renderer::FrameGraph::kInvalid;
        renderer::GBufferTargets gbuffer;

        if (deferred_enabled) {
            gbuffer = renderer::add_gbuffer_targets(*next, scene_width, scene_height);
            if (!gbuffer.valid()) {
                WHALE_LOG_ERROR("app", "failed to create the GBuffer targets");
            }
            depth = gbuffer.depth;
            velocity = gbuffer.velocity;
            vtex.depth_handle = depth;
        } else {
            rhi::TextureDesc hdr_desc;
            hdr_desc.width = scene_width;
            hdr_desc.height = scene_height;
            hdr_desc.format = rhi::TextureFormat::Rgba16Float;
            hdr_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                             rhi::TextureUsage::TransferSrc;
            hdr_desc.name = "scene_color_hdr";
            hdr = next->create_texture(hdr_desc);

            rhi::TextureDesc depth_desc;
            depth_desc.width = scene_width;
            depth_desc.height = scene_height;
            depth_desc.format = rhi::TextureFormat::Depth32Float;
            depth_desc.usage = rhi::TextureUsage::DepthAttachment | rhi::TextureUsage::Sampled;
            depth_desc.name = "scene_depth";
            depth = next->create_texture(depth_desc);
            vtex.depth_handle = depth;

            rhi::TextureDesc velocity_desc;
            velocity_desc.width = scene_width;
            velocity_desc.height = scene_height;
            velocity_desc.format = rhi::TextureFormat::Rg16Float;
            velocity_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
            velocity_desc.name = "scene_velocity";
            velocity = next->create_texture(velocity_desc);
        }

        const renderer::TextureHandle sky_transmittance =
            sky.valid() ? next->import_texture(*sky.transmittance()) : renderer::FrameGraph::kInvalid;
        const renderer::TextureHandle sky_view =
            sky.valid() ? next->import_texture(*sky.skyview()) : renderer::FrameGraph::kInvalid;

 // ===== shadows =====================================================
 // Shadow casters. CSM records one pass per cascade layer; the paged path records one
 // dynamic pass whose callback walks the per-frame dirty-page list.
        const renderer::TextureHandle shadow = next->import_texture(*shadow_texture);
        const renderer::TextureHandle umbra_atlas_handle =
            (umbra_active || lux_shadows_active) && umbra_atlas != nullptr
                ? next->import_texture(*umbra_atlas)
                : renderer::FrameGraph::kInvalid;
        if (shadows_enabled && umbra_active) {
            next->add_depth_array_pass(
                "umbra.render", umbra_atlas_handle,
                [&device, &frames, &draw_items, &umbra_shadow_pipelines, &umbra_plan,
                 page_size = umbra_config.page_size, atlas = umbra_atlas.get(),
                 &scene_snapshot](rhi::CommandList& commands) {
                    const usize frame = static_cast<usize>(device.frame_index() % device.frames_in_flight());
                    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(page_size),
                                          static_cast<f32>(page_size));
                    commands.set_scissor(0, 0, page_size, page_size);
                    for (const renderer::umbra::UmbraPageDraw& page : umbra_plan.pages) {
                        commands.begin_depth_rendering(*atlas, page.slot, false, 1.0f);
                        for (u32 pass = 0; pass < 2; ++pass) {
                            const bool masked = pass == 1;
                            for (const renderer::ScenePrimitive& primitive : scene_snapshot.primitives()) {
                                if ((primitive.flags & renderer::kScenePrimitiveCastsShadow) == 0u ||
                                    primitive.id >= draw_items.size()) {
                                    continue;
                                }
                                const DrawItem& item = draw_items[primitive.id];
                                if (item.alpha_mask != masked || item.mesh == nullptr ||
                                    !page.cull.intersects(item.bounds)) {
                                    continue;
                                }
                                rhi::Pipeline* pipeline =
                                    umbra_shadow_pipelines.get(item.alpha_mask, item.double_sided,
                                                               item.skinned, item.skin_cache != nullptr);
                                if (pipeline == nullptr) {
                                    continue;
                                }
                                commands.bind_pipeline(*pipeline);
 // The page matrix is a push constant, so it must be recorded
 // after the pipeline that declares the range is bound.
                                commands.push_constants(&page.view_proj, sizeof(Mat4));
                                commands.bind_descriptor_set(0, *frames[frame].cascade_set[0]);
                                commands.bind_descriptor_set(1, item.material->descriptor_set());
                                if (item.skin_cache != nullptr) {
                                    commands.bind_descriptor_set(
                                        2, item.skin_cache->descriptor_set(static_cast<u32>(frame)));
                                }
                                item.mesh->bind(commands);
                                item.mesh->draw(commands, item.submesh);
                            }
                        }
                        commands.end_rendering();
                    }
                });
        }
        if (shadows_enabled && lux_shadows_active) {
            next->add_depth_array_pass(
                "lux.shadow_render", umbra_atlas_handle,
                [&device, &frames, &draw_items, &umbra_shadow_pipelines, &lux_shadows,
                 page_size = local_shadow_config.page_size, atlas = umbra_atlas.get(),
                 &scene_snapshot](rhi::CommandList& commands) {
                    if (lux_shadows.plan.draws.empty()) {
                        return;
                    }
                    const usize frame = static_cast<usize>(device.frame_index() % device.frames_in_flight());
                    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(page_size),
                                          static_cast<f32>(page_size));
                    commands.set_scissor(0, 0, page_size, page_size);
                    for (const renderer::lux::LocalShadowDraw& draw : lux_shadows.plan.draws) {
                        commands.begin_depth_rendering(*atlas, draw.layer, false, 1.0f);
                        for (u32 pass = 0; pass < 2; ++pass) {
                            const bool masked = pass == 1;
                            for (const renderer::ScenePrimitive& primitive : scene_snapshot.primitives()) {
                                if ((primitive.flags & renderer::kScenePrimitiveCastsShadow) == 0u ||
                                    primitive.id >= draw_items.size()) {
                                    continue;
                                }
                                const DrawItem& item = draw_items[primitive.id];
                                if (item.alpha_mask != masked || item.mesh == nullptr ||
                                    !draw.accepts(item.bounds)) {
                                    continue;
                                }
                                rhi::Pipeline* pipeline =
                                    umbra_shadow_pipelines.get(item.alpha_mask, item.double_sided,
                                                               item.skinned, item.skin_cache != nullptr);
                                if (pipeline == nullptr) {
                                    continue;
                                }
                                commands.bind_pipeline(*pipeline);
                                commands.push_constants(&draw.view_proj, sizeof(Mat4));
                                commands.bind_descriptor_set(0, *frames[frame].cascade_set[0]);
                                commands.bind_descriptor_set(1, item.material->descriptor_set());
                                if (item.skin_cache != nullptr) {
                                    commands.bind_descriptor_set(
                                        2, item.skin_cache->descriptor_set(static_cast<u32>(frame)));
                                }
                                item.mesh->bind(commands);
                                item.mesh->draw(commands, item.submesh);
                            }
                        }
                        commands.end_rendering();
                    }
                });
        }
        if (shadows_enabled && !umbra_active) {
            const f32 shadow_resolution = static_cast<f32>(options.shadow_resolution);
 // ONE pass for the whole cascade chain, and the callback owns the per-layer begin/end.
 // A pass that is not recorded keeps its layer, but a recorded depth pass also clears it,
 // and clearing is exactly what a cached cascade must not do. Owning begin_depth_rendering()
 // lets a cascade be reused (no clear, no draws) or fully re-rendered per frame without
 // rebuilding the graph. The paged shadow atlas uses the same shape for its layers.
            next->add_depth_array_pass(
                "shadow.cascades", shadow,
                [&device, &frames, &draw_items, &shadow_pipelines, &shadow_cascades, &cascade_rerender,
                 cascade_count = options.cascade_count, shadow_resolution, target = shadow_texture.get(),
                 &scene_cull, &shadow_cullers, shadow_batch_ready,
                 &scene_snapshot](rhi::CommandList& commands) {
 // Cull first, outside every rendering scope: the cut is a compute dispatch, and a
 // depth pass that opens its layer before the dispatch would be a validation error.
 // One dispatch per (batch, cascade) for the cascades this frame actually draws.
                    if (shadow_batch_ready) {
                        const usize frame =
                            static_cast<usize>(device.frame_index() % device.frames_in_flight());
                        for (u32 cascade_index = 0; cascade_index < cascade_count; ++cascade_index) {
                            if (cascade_index >= shadow_cascades.size() ||
                                (cascade_index < cascade_rerender.size() &&
                                 !cascade_rerender[cascade_index])) {
                                continue;
                            }
                            for (usize group = 0; group < scene_cull.groups().size(); ++group) {
                                renderer::cull::SceneCuller* culler =
                                    shadow_cullers[group * kMaxShadowCascades + cascade_index].get();
                                if (culler == nullptr) {
                                    continue;
                                }
                                (void)culler->record(commands, static_cast<u32>(frame),
                                                     shadow_cascades[cascade_index].view_proj, {},
                                                     shadow_resolution, shadow_resolution, 0u, nullptr);
                            }
                        }
                    }
                    for (u32 cascade_index = 0; cascade_index < cascade_count; ++cascade_index) {
                        if (cascade_index >= shadow_cascades.size()) {
                            continue;
                        }
 // Reused cascade: leave the layer alone. The depth-array pass only transitions
 // the array, so nothing is written until begin_depth_rendering() here.
                        if (cascade_index < cascade_rerender.size() && !cascade_rerender[cascade_index]) {
                            continue;
                        }
 // Cascade 0 clears and later cascades load, exactly as the per-cascade passes
 // did; with the cache off every verdict is "render", so the frame is identical.
                        commands.begin_depth_rendering(*target, cascade_index, cascade_index != 0, 1.0f);
                        const usize frame =
                            static_cast<usize>(device.frame_index() % device.frames_in_flight());
                        const f32 resolution = shadow_resolution;
                        commands.set_viewport(0.0f, 0.0f, resolution, resolution);
                        commands.set_scissor(0, 0, static_cast<u32>(resolution),
                                             static_cast<u32>(resolution));
                        const ShadowCascade& cascade = shadow_cascades[cascade_index];

 // Opaque casters first so the masked pipeline can bind its textures last.
                        for (u32 pass = 0; pass < 2; ++pass) {
                            const bool masked = pass == 1;
 // Snapshot-driven, like the opaque and paged-shadow passes: the cascade keeps
 // its own frustum test but no longer decides what exists.
                            for (const renderer::ScenePrimitive& primitive : scene_snapshot.primitives()) {
                                if ((primitive.flags & renderer::kScenePrimitiveCastsShadow) == 0u ||
                                    primitive.id >= draw_items.size()) {
                                    continue;
                                }
                                const DrawItem& item = draw_items[primitive.id];
                                if (item.alpha_mask != masked || item.mesh == nullptr ||
                                    !cascade.cull_frustum.intersects(primitive.bounds)) {
                                    continue;
                                }
 // Opaque batched casters are drawn by the indirect block below. Masked
 // items stay here: their cutout needs the per-material descriptor set.
                                if (masked == false && shadow_batch_ready &&
                                    scene_cull.is_batched(static_cast<u32>(&item - draw_items.data()))) {
                                    continue;
                                }
                                rhi::Pipeline* pipeline =
                                    shadow_pipelines.get(item.alpha_mask, item.double_sided, item.skinned,
                                                         item.skin_cache != nullptr);
                                if (pipeline == nullptr) {
                                    continue;
                                }
                                commands.bind_pipeline(*pipeline);
                                commands.bind_descriptor_set(0, *frames[frame].cascade_set[cascade_index]);
                                commands.bind_descriptor_set(1, item.material->descriptor_set());
                                if (item.skin_cache != nullptr) {
                                    commands.bind_descriptor_set(
                                        2, item.skin_cache->descriptor_set(static_cast<u32>(frame)));
                                }
                                item.mesh->bind(commands);
                                item.mesh->draw(commands, item.submesh);
                            }
                        }
 // `--scene-cull`: cull the batch against this cascade and draw it with one
 // indirect call. The cull runs inside the layer's rendering scope only because
 // the dispatch has nothing to transition; it reads this cascade's frustum.
                        if (shadow_batch_ready) {
                            commands.bind_vertex_buffer(scene_cull.vertex_arena(), 0u);
                            commands.bind_index_buffer(scene_cull.index_arena());
                            for (usize group = 0; group < scene_cull.groups().size(); ++group) {
                                const pbr_sample::SceneCullGroup& batch = scene_cull.groups()[group];
                                renderer::cull::SceneCuller* culler =
                                    shadow_cullers[group * kMaxShadowCascades + cascade_index].get();
                                if (batch.culler == nullptr || culler == nullptr) {
                                    continue;
                                }
                                rhi::Pipeline* pipeline = shadow_pipelines.get(
                                    false, batch.double_sided, false, false, /*instanced=*/true);
                                if (pipeline == nullptr) {
                                    continue;
                                }
                                commands.bind_pipeline(*pipeline);
                                commands.bind_descriptor_set(0, *frames[frame].cascade_set[cascade_index]);
                                commands.bind_descriptor_set(1, batch.material->descriptor_set());
                                commands.bind_vertex_buffer(batch.culler->models_buffer(), 1u);
                                commands.draw_indexed_indirect_count(culler->args_buffer(), 0,
                                                                     culler->count_buffer(), 0,
                                                                     culler->item_capacity());
                            }
                        }
                        commands.end_rendering();
                    }
                });
        }

 // ===== culling =====================================================
 // Strata culling runs outside a render pass and feeds both opaque geometry paths. One
 // dispatch per draw item fills that item's indirect args/count; the raster pass that
 // consumes them is ordered after this pass by add_pass_dependency() below.
        const bool any_strata = std::any_of(draw_items.begin(), draw_items.end(),
                                            [](const DrawItem& item) { return item.strata != nullptr; });
        if (any_strata) {
            next->add_compute_pass(
                "strata.cull", {}, {},
                [&draw_items, &camera, &options, &device, &strata_hzb_pass, strata_hzb_occlusion, scene_width,
                 scene_height](rhi::CommandList& commands) {
                    asset::StrataView strata_view;
 // Cut against the scene extent, not the output extent: Rivet renders the scene
 // at a reduced resolution and the projected error must use that viewport.
                    const f32 aspect = static_cast<f32>(scene_width) / static_cast<f32>(scene_height);
                    strata_view.view_projection = camera.view_projection(aspect);
                    strata_view.eye = camera.position();
                    strata_view.forward = camera.forward();
                    strata_view.viewport_height = static_cast<f32>(scene_height);
                    strata_view.tan_half_fov_y = std::tan(radians(camera.field_of_view_y_degrees()) * 0.5f);
                    strata_view.near_plane = camera.near_plane();
                    strata_view.error_px = options.strata_error_px;

 // Temporal HZB: frame N tests against the pyramid frame N-1 built. A first
 // frame, resize, FOV/near change or camera cut keeps the unfiltered cut.
                    bool use_hzb = false;
                    if (strata_hzb_occlusion) {
                        renderer::strata::StrataHzbViewStamp stamp;
                        stamp.view_projection = strata_view.view_projection;
                        stamp.eye = strata_view.eye;
                        stamp.forward = strata_view.forward;
                        stamp.near_plane = strata_view.near_plane;
                        stamp.tan_half_fov_y = strata_view.tan_half_fov_y;
                        stamp.width = scene_width;
                        stamp.height = scene_height;
                        use_hzb = strata_hzb_pass.ready_for_cull(device.frame_index(), scene_width,
                                                                 scene_height, stamp);
                    }
                    const u32 hzb_levels = renderer::strata::strata_hzb_level_count(
                        renderer::strata::strata_hzb_mip0_extent(scene_width, options.strata_hzb_half),
                        renderer::strata::strata_hzb_mip0_extent(scene_height, options.strata_hzb_half));
                    const u32 hzb_mip0_width =
                        renderer::strata::strata_hzb_mip0_extent(scene_width, options.strata_hzb_half);
                    const u32 hzb_mip0_height =
                        renderer::strata::strata_hzb_mip0_extent(scene_height, options.strata_hzb_half);
 // Log on first activation and again when a resize changes the extent, so an
 // occlusion stall is visible in the log instead of silently persisting.
                    static u32 hzb_logged_width = 0;
                    static u32 hzb_logged_height = 0;
                    if (use_hzb && (hzb_logged_width != scene_width || hzb_logged_height != scene_height)) {
                        WHALE_LOG_INFO("strata",
                                       "HZB occlusion active: {} levels over {}x{}, mip 0 {}x{} ({})",
                                       hzb_levels, scene_width, scene_height, hzb_mip0_width, hzb_mip0_height,
                                       options.strata_hzb_half ? "half-res mip 0" : "full-res mip 0");
                        hzb_logged_width = scene_width;
                        hzb_logged_height = scene_height;
                    }
                    for (const DrawItem& item : draw_items) {
                        if (item.strata == nullptr || item.mesh == nullptr) {
                            continue;
                        }
                        const u32 material_index = item.mesh->submesh(item.submesh).material_index;
                        item.strata->set_hzb(use_hzb, hzb_levels, hzb_mip0_width, hzb_mip0_height,
                                             options.strata_hzb_half, scene_width, scene_height);
 // A skinned item is culled against bind-pose bounds, so a pose that swings a
 // limb out subtends more than the rest pose. 1.35 gives the cut enough slack
 // to keep such a cluster on screen without holding geometry that is truly
 // gone; a static item keeps 1.0 and an unchanged cut.
                        item.strata->set_bounds_expand(item.skinned ? 1.35f : 1.0f);
                        (void)item.strata->record(commands, strata_view, material_index, item.model);
                    }
                });
        }

 // `--scene-cull`: one dispatch per pipeline batch fills that batch's indirect arguments and
 // count. Like strata.cull it writes no texture, so the geometry pass that reads the arguments
 // declares the dependency below.
        if (scene_cull.active()) {
            next->add_compute_pass(
                "scene.cull", {}, {},
                [&scene_cull, &strata_hzb_pass, &camera, &device, &draw_items, scene_width, scene_height,
                 strata_hzb_enabled](rhi::CommandList& commands) {
                    const f32 aspect = static_cast<f32>(scene_width) / static_cast<f32>(scene_height);
                    const Mat4 view_projection = camera.view_projection(aspect);
 // The per-item materials were refreshed for this frame before the graph was
 // recorded, so the table rows are current. Upload before the dispatch: both are
 // host-side writes into buffers the dispatch and the draw read.
                    (void)scene_cull.upload_material_table(device, draw_items,
                                                           static_cast<u32>(device.frame_index()));
 // HIERARCHICAL-Z: test against the pyramid the previous frame built, exactly as the
 // Strata cut does. Frame N writes its own slot, so the read and the later build in
 // this frame touch different buffers. Without a usable pyramid (first frame,
 // resize, camera cut) the culler stays frustum-only rather than testing against
 // stale depth.
                    bool use_hzb = false;
                    std::vector<renderer::cull::SceneCullMip> mips;
                    if (strata_hzb_enabled && strata_hzb_pass.valid()) {
                        renderer::strata::StrataHzbViewStamp stamp;
                        stamp.view_projection = view_projection;
                        stamp.eye = camera.position();
                        stamp.forward = camera.forward();
                        stamp.near_plane = camera.near_plane();
                        stamp.tan_half_fov_y = std::tan(radians(camera.field_of_view_y_degrees()) * 0.5f);
                        stamp.width = scene_width;
                        stamp.height = scene_height;
                        use_hzb = strata_hzb_pass.ready_for_cull(device.frame_index(), scene_width,
                                                                 scene_height, stamp);
                        mips = renderer::cull::scene_cull_mip_views(scene_width, scene_height,
                                                                    strata_hzb_pass.half_mip0());
                    }
                    (void)scene_cull.record(commands, view_projection, device.frame_index(),
                                            use_hzb ? mips : std::span<const renderer::cull::SceneCullMip>{},
                                            scene_width, scene_height, 1u,
                                            use_hzb ? strata_hzb_pass.buffer_for_cull(device.frame_index())
                                                    : nullptr);
                });
        }

 // ===== hzb =========================================================
 // HZB build + current-frame repair cull. The build reads this frame's depth after the
 // opaque/GBuffer pass and writes the slot the *next* frame will cull against. The repair
 // cull re-tests only the groups the main pass rejected against that just-built pyramid.
 // Both are registered by the branch that owns the depth write so the graph orders them
 // after it; the repair draw pass follows immediately in the same branch.
        const auto add_strata_hzb_build = [&]() {
 // The build callback resets these again at entry; resetting here covers the no-build
 // registration path so a cached graph cannot keep last frame's success.
            strata_repair_ready = false;
            ssr_hzb_frame_ready = false;
            if (!strata_hzb_enabled || depth == renderer::FrameGraph::kInvalid) {
                return;
            }
            renderer::FrameGraph* graph = next;
            const renderer::TextureHandle hzb_depth = depth;
            next->add_compute_pass(
                "strata.hzb.build", std::span<const renderer::TextureHandle>(&hzb_depth, 1u), {},
                [&strata_hzb_pass, &camera, &device, &draw_items, &options, graph, hzb_depth, scene_width,
                 scene_height, &strata_repair_ready, &ssr_hzb_frame_ready,
                 strata_repair_enabled](rhi::CommandList& commands) {
                    strata_repair_ready = false;
                    ssr_hzb_frame_ready = false;
                    rhi::Texture* depth_texture = graph->texture(hzb_depth);
                    if (depth_texture == nullptr) {
                        return;
                    }
                    const f32 aspect = static_cast<f32>(scene_width) / static_cast<f32>(scene_height);
                    renderer::strata::StrataHzbViewStamp stamp;
                    stamp.view_projection = camera.view_projection(aspect);
                    stamp.eye = camera.position();
                    stamp.forward = camera.forward();
                    stamp.near_plane = camera.near_plane();
                    stamp.tan_half_fov_y = std::tan(radians(camera.field_of_view_y_degrees()) * 0.5f);
                    stamp.width = scene_width;
                    stamp.height = scene_height;
 // Lane C.5a: stamp the tiles under animated items as non-occluding before the
 // build reads them. Without this the pyramid keeps last frame's depth for a moving
 // occluder and the cut rejects clusters behind wherever it used to be.
                    if (options.strata_hzb_dynamic) {
                        std::vector<whale::AABB> dynamic_bounds;
                        dynamic_bounds.reserve(draw_items.size());
                        for (const DrawItem& item : draw_items) {
                            if (item.skinned && item.mesh != nullptr) {
                                dynamic_bounds.push_back(item.bounds);
                            }
                        }
                        std::vector<renderer::strata::StrataDynamicRect> dynamic_rects;
                        const u32 dynamic_count = renderer::strata::strata_dynamic_rects(
                            dynamic_bounds, stamp.view_projection, strata_hzb_pass.mip0_width(scene_width),
                            strata_hzb_pass.mip0_height(scene_height), dynamic_rects);
 // The empty list is written too: the mask buffers rotate with the frame slots, so
 // skipping the update would leave a previous frame's rects in this slot.
                        (void)dynamic_count;
                        strata_hzb_pass.set_dynamic_rects(device.frame_index(), dynamic_rects);
                    }
                    const bool recorded = strata_hzb_pass.record(commands, *depth_texture, scene_width,
                                                                 scene_height, device.frame_index(), stamp);
                    strata_repair_ready = recorded && strata_repair_enabled;
                    ssr_hzb_frame_ready = recorded;
                    static bool hzb_logged_build = false;
                    if (recorded && !hzb_logged_build) {
                        WHALE_LOG_INFO("strata", "HZB build pass recorded ({})",
                                       strata_hzb_pass.half_mip0() ? "half-res mip 0" : "full-res mip 0");
                        hzb_logged_build = true;
                    }
                    if (!recorded) {
                        static bool hzb_logged_failure = false;
                        if (!hzb_logged_failure) {
                            WHALE_LOG_WARN("strata", "HZB build pass failed; occlusion stays off");
                            hzb_logged_failure = true;
                        }
                    }
                });
            if (!strata_repair_enabled || !any_strata) {
                return;
            }
            next->add_compute_pass("strata.repair.cull", {}, {},
                                   [&draw_items, &device, &strata_repair_ready](rhi::CommandList& commands) {
                                       if (!strata_repair_ready) {
                                           return;
                                       }
                                       u32 recorded = 0;
                                       for (const DrawItem& item : draw_items) {
                                           if (item.strata != nullptr &&
                                               item.strata->record_repair(commands, device.frame_index())) {
                                               ++recorded;
                                           }
                                       }
                                       static bool repair_logged = false;
                                       if (!repair_logged) {
                                           WHALE_LOG_INFO("strata", "repair cull recorded {} culler(s)",
                                                          recorded);
                                           repair_logged = true;
                                       }
                                   });
            next->add_pass_dependency("strata.repair.cull", "strata.hzb.build");
            next->add_pass_dependency("strata.repair.cull", "strata.cull");
        };

 // ===== uploads =====================================================
 // GPU skin cache: one dispatch per frame writes the animated attributes
 // into the slot this frame's draws read. record() uploads the palette
 // barrier and leaves compute->graphics behind; the explicit dependencies
 // below order it before every shadow cascade and the opaque GBuffer /
 // forward pass so both passes see the same pose.
        if (character.gpu_skin_active) {
            next->add_compute_pass("skin.cache", {}, {},
                                   [&device, &character, &skin_cpu_fallback_ms](rhi::CommandList& commands) {
                                       const u32 slot =
                                           static_cast<u32>(device.frame_index() % device.frames_in_flight());
                                       if (!character.skin_cache.uses_cpu_fallback()) {
                                           (void)character.skin_cache.record(commands, slot);
                                           return;
                                       }
 // CPU fallback: this is real CPU skinning time, not a command
 // recording cost, so keep it separate from the upload timing.
                                       const auto fallback_start = std::chrono::steady_clock::now();
                                       (void)character.skin_cache.record(commands, slot);
                                       skin_cpu_fallback_ms +=
                                           std::chrono::duration<f64, std::milli>(
                                               std::chrono::steady_clock::now() - fallback_start)
                                               .count();
                                   });
        }

 // ===== geometry ====================================================
        if (!deferred_enabled) {
 // Sky-view LUT: baked per frame (192x104) from the transmittance LUT and the current sun.
 // It depends on camera height and sun direction only, not on camera orientation.
            if (sky.valid()) {
                renderer::FrameGraph::RasterTargets lut_targets;
                lut_targets.color = sky_view;
                lut_targets.load_color = false;
                next->add_raster_pass(
                    "sky.view_lut", lut_targets, [&device, &sky, &frames](rhi::CommandList& commands) {
                        const usize frame =
                            static_cast<usize>(device.frame_index() % device.frames_in_flight());
                        commands.set_viewport(0.0f, 0.0f, static_cast<f32>(sky.skyview_width()),
                                              static_cast<f32>(sky.skyview_height()));
                        commands.set_scissor(0, 0, sky.skyview_width(), sky.skyview_height());
                        sky.record_skyview(commands, *frames[frame].set, static_cast<u32>(frame));
                    });
                next->add_read("sky.view_lut", sky_transmittance);
                if (cloud_sky_ao_handle != renderer::FrameGraph::kInvalid) {
 // The SkyAO consumer now lives inside this bake (the reference applies it per atmosphere
 // sample), so the graph must transition the trace map to ShaderRead here too,
 // not only at pbr.sky.
                    next->add_read("sky.view_lut", cloud_sky_ao_handle);
                }
            }

 // Sky pass: writes HDR + clears depth.
            renderer::FrameGraph::RasterTargets sky_targets;
            sky_targets.color = hdr;
            sky_targets.color1 = velocity;
            sky_targets.depth = depth;
            sky_targets.load_color = false;
            sky_targets.load_depth = false;
            sky_targets.clear = {0.0f, 0.0f, 0.0f, 1.0f};
            next->add_raster_pass(
                "pbr.sky", sky_targets,
                [&device, &sky, &frames, scene_width, scene_height](rhi::CommandList& commands) {
                    const usize frame = static_cast<usize>(device.frame_index() % device.frames_in_flight());
 // The engine's scene targets are Y-up; the fullscreen triangle must use the
 // same negative-height viewport as the geometry passes so the reconstructed
 // view ray is not flipped into the ground hemisphere.
                    commands.set_viewport(0.0f, static_cast<f32>(scene_height), static_cast<f32>(scene_width),
                                          -static_cast<f32>(scene_height));
                    commands.set_scissor(0, 0, scene_width, scene_height);
                    sky.record_sky(commands, *frames[frame].set, static_cast<u32>(frame));
                });
            if (sky.valid()) {
                next->add_read("pbr.sky", sky_transmittance);
                next->add_read("pbr.sky", sky_view);
            }
            if (cloud_sky_ao_handle != renderer::FrameGraph::kInvalid) {
                next->add_read("pbr.sky", cloud_sky_ao_handle);
            }

 // Opaque pass: loads HDR, depth-tests and writes depth.
            renderer::FrameGraph::RasterTargets opaque_targets;
            opaque_targets.color = hdr;
            opaque_targets.color1 = velocity;
            opaque_targets.depth = depth;
            opaque_targets.load_color = true;
            opaque_targets.load_depth = true;
            opaque_targets.clear_depth = 1.0f;
            next->add_raster_pass(
                "pbr.opaque", opaque_targets,
                [&device, &shaders, &umbra_shaders, &vtex_shaders, &vtex_umbra_shaders, &skin_shaders,
                 &skin_umbra_shaders, &bindless_shaders, &bindless_umbra_shaders, &bindless_vtex_shaders,
                 &bindless_vtex_umbra_shaders, &bindless_textures, &strata_page_shaders,
                 &strata_page_skinned_shaders, &strata_page_vtex_shaders, &strata_page_skinned_vtex_shaders,
                 strata_page_shaders_ready, strata_page_skinned_shaders_ready, strata_page_vtex_ready,
                 strata_page_skinned_vtex_ready, &draw_items, &frames, &ibl_set, &ambient_volume_field,
                 umbra_active, bindless_active, scene_width, scene_height, &scene_cull, &scene_cull_shaders,
                 &scene_snapshot, &options, &camera, transparent_page_ready,
                 &transparent_page_pipeline](rhi::CommandList& commands) {
                    const usize frame = static_cast<usize>(device.frame_index() % device.frames_in_flight());
                    renderer::ShaderLibrary& raster_shaders =
                        bindless_active ? (umbra_active ? bindless_umbra_shaders : bindless_shaders)
                                        : (umbra_active ? umbra_shaders : shaders);
                    commands.set_viewport(0.0f, static_cast<f32>(scene_height), static_cast<f32>(scene_width),
                                          -static_cast<f32>(scene_height));
                    commands.set_scissor(0, 0, scene_width, scene_height);

                    bool bindless_bound = false;
 // The chosen split is logged once per forward graph so a capture can show
 // which items took the page path (and how many of them were skinned, VTEX
 // or cutout items).
                    u32 forward_page_items = 0;
                    u32 forward_skinned_page_items = 0;
                    u32 forward_vtex_page_items = 0;
                    u32 forward_alpha_page_items = 0;
                    u32 forward_transparent_page_items = 0;
                    u32 forward_flat_items = 0;
                    u32 forward_batched_items = 0;
 // Driven by the snapshot, not by the sample's vector: `id` is the draw-item index, so
 // this loop is exactly the old one until a pass stops needing the sample's item at all.
 // Transparent items draw after opaque ones, far-to-near, so alpha
 // blending composes in a defined order. The default path keeps the
 // snapshot order exactly.
                    std::vector<const renderer::ScenePrimitive*> forward_order;
                    forward_order.reserve(scene_snapshot.primitives().size());
                    for (const renderer::ScenePrimitive& candidate : scene_snapshot.primitives()) {
                        forward_order.push_back(&candidate);
                    }
                    if (options.strata_transparent_page) {
                        const Vec3 eye = camera.position();
                        std::stable_sort(
                            forward_order.begin(), forward_order.end(),
                            [&](const renderer::ScenePrimitive* lhs, const renderer::ScenePrimitive* rhs) {
                                const DrawItem& a = draw_items[lhs->id];
                                const DrawItem& b = draw_items[rhs->id];
                                if (a.transparent != b.transparent) {
                                    return !a.transparent;
                                }
                                if (!a.transparent) {
                                    return false;
                                }
                                const Vec3 ac{a.model.m[12], a.model.m[13], a.model.m[14]};
                                const Vec3 bc{b.model.m[12], b.model.m[13], b.model.m[14]};
                                return length_squared(ac - eye) > length_squared(bc - eye);
                            });
                    }
                    for (const renderer::ScenePrimitive* ordered : forward_order) {
                        const renderer::ScenePrimitive& primitive = *ordered;
                        if (primitive.id >= draw_items.size()) {
                            continue;
                        }
                        const DrawItem& item = draw_items[primitive.id];
                        if (item.scene_batched) {
 // Drawn by the indirect batch below; its arguments came from scene.cull.
                            ++forward_batched_items;
                            continue;
                        }
                        const bool use_skin_cache = item.skin_cache != nullptr;
                        u32 permutation = item.material->permutation();
                        if (item.skinned && !use_skin_cache) {
                            permutation |= renderer::ShaderPermutationSkinned;
                        }
                        const bool use_vtex = item.vtex != nullptr;
 // Transparent page pipelines are built per sidedness: 0 = one-sided (cull
 // back faces), 1 = two-sided (no cull, matching CM_None for two-sided).
                        const u32 transparent_page_side = item.double_sided ? 1u : 0u;
                        const auto page_decision = renderer::strata::select_strata_page_draw(
                            {.product_has_geometry_pages =
                                 item.strata != nullptr && item.strata->geometry_pages_enabled(),
                             .culler_pool_valid = item.strata != nullptr && item.strata->valid() &&
                                                  item.strata->pages_enabled(),
                             .page_pipeline_ready = strata_page_shaders_ready,
                             .opaque = !item.alpha_mask,
                             .alpha_mask = item.alpha_mask,
                             .transparent = item.transparent,
                             .transparent_page_pipeline_ready =
                                  transparent_page_ready[transparent_page_side],
 // The forward page library loads pbr.<permutation>.frag.spv,
 // so the cutout permutation is the flat ALPHA_MASK module with
 // the page vertex stage. The skinned class uses the SKINNING
 // page vertex module with the same fragment module.
                             .alpha_page_pipeline_ready =
                                 item.alpha_mask && !item.skinned && strata_page_shaders_ready,
                             .alpha_skinned_page_pipeline_ready =
                                 item.alpha_mask && item.skinned && strata_page_skinned_shaders_ready,
                             .alpha_material_representable =
                                 !item.alpha_mask ||
                                 renderer::strata::strata_page_alpha_material_representable(permutation),
                             .skinned = item.skinned,
                             .skin_cache = use_skin_cache,
                             .product_has_skin_stream =
                                 item.strata != nullptr && item.strata->geometry_skin_enabled(),
                             .skinned_page_pipeline_ready = strata_page_skinned_shaders_ready,
                             .palette_bound = item.material != nullptr,
                             .virtual_textured = use_vtex,
 // The page VTEX library is compiled against the per-material
 // shadow receiver at set 3, so the UMBRA permutation keeps the
 // flat VTEX draw until a page VTEX+UMBRA family exists.
                             .page_vtex_pipeline_ready =
                                 use_vtex && !umbra_active &&
                                 (item.skinned ? strata_page_skinned_vtex_ready : strata_page_vtex_ready),
                             .vtex_descriptor_valid =
                                 item.vtex != nullptr && item.vtex->descriptor_set() != nullptr,
                             .bindless =
                                 bindless_active || (item.material != nullptr && item.material->bindless()),
                             .material_representable = true});
                        const bool use_page_geometry =
                            page_decision.path == renderer::strata::StrataPageDrawPath::PageGeometry;
                        if (use_page_geometry) {
                            ++forward_page_items;
                            forward_skinned_page_items += item.skinned ? 1u : 0u;
                            forward_vtex_page_items += use_vtex ? 1u : 0u;
                            forward_alpha_page_items += item.alpha_mask ? 1u : 0u;
                            forward_transparent_page_items += item.transparent ? 1u : 0u;
                        } else {
                            ++forward_flat_items;
                        }
                        renderer::ShaderLibrary& library =
                            use_page_geometry
                                ? (use_vtex
                                       ? (item.skinned ? strata_page_skinned_vtex_shaders
                                                       : strata_page_vtex_shaders)
                                       : (item.skinned ? strata_page_skinned_shaders : strata_page_shaders))
                            : use_skin_cache ? (umbra_active ? skin_umbra_shaders : skin_shaders)
                            : use_vtex
                                ? (bindless_active
                                       ? (umbra_active ? bindless_vtex_umbra_shaders : bindless_vtex_shaders)
                                       : (umbra_active ? vtex_umbra_shaders : vtex_shaders))
                                : raster_shaders;
                        const u32 pipeline_permutation =
                            use_page_geometry ? (permutation & ~renderer::ShaderPermutationSkinned)
                                              : permutation;
                        rhi::Pipeline* pipeline =
                            (use_page_geometry && item.transparent &&
                             transparent_page_ready[transparent_page_side])
                                ? transparent_page_pipeline[transparent_page_side].get()
                                : library.get(pipeline_permutation, false, rhi::TextureFormat::Rgba16Float,
                                              true, true, true, !item.double_sided, true, true);
                        if (pipeline == nullptr || item.mesh == nullptr) {
                            continue;
                        }
 // Bind the pipeline before its descriptor sets: sets must be compatible
 // with the currently bound pipeline layout.
                        commands.bind_pipeline(*pipeline);
                        if (bindless_active && !bindless_bound) {
 // One shared texture array for the whole pass. Every bindless forward
 // pipeline uses the same set-5 layout, so the bind survives pipeline
 // changes within this pass.
                            commands.bind_descriptor_set(5, bindless_textures.descriptor_set());
                            bindless_bound = true;
                        }
                        commands.bind_descriptor_set(0, *frames[frame].set);
                        commands.bind_descriptor_set(2, *ibl_set);
                        commands.bind_descriptor_set(
                            6, *ambient_volume_field.descriptor_set(static_cast<u32>(frame)));
                        commands.bind_descriptor_set(1, item.material->descriptor_set());
 // Every UMBRA-capable family (per-material, VTEX, bindless and the
 // combined permutations) receives the paged receiver at set 3.
                        commands.bind_descriptor_set(
                            3, *(umbra_active ? frames[frame].umbra.set : frames[frame].shadow_set));
                        if (use_vtex) {
                            commands.bind_descriptor_set(4, *item.vtex->descriptor_set());
                        }
                        if (use_skin_cache) {
                            commands.bind_descriptor_set(
                                4, item.skin_cache->descriptor_set(static_cast<u32>(frame)));
                        }
                        item.mesh->bind(commands);
                        if (use_page_geometry) {
                            const std::array<u32, 4> page_push = {
                                item.strata->geometry_stride() / 4u,
                                whale::asset::kStrataMaxClusterTriangles * 3u,
                                item.strata->instance_count() > 0u ? 1u : 0u, 0u};
                            commands.bind_descriptor_set(
                                7, item.strata->geometry_descriptor_set(device.frame_index()));
                            commands.push_constants(page_push.data(), static_cast<u32>(sizeof(page_push)));
                            commands.draw_indirect(item.strata->geometry_args_buffer(), 0, 1);
                            continue;
                        }
                        if (item.strata != nullptr) {
                            commands.draw_indexed_indirect_count(item.strata->args_buffer(), 0,
                                                                 item.strata->count_buffer(), 0,
                                                                 item.strata->pair_capacity());
                            continue;
                        }
                        item.mesh->draw(commands, item.submesh);
                    }
 // `--scene-cull`: one draw per pipeline batch. The arena is bound once for every
 // batch because the culler's arguments already carry each item's slice of it, and
 // the model table is bound at vertex buffer binding 1 so the vertex stage can fetch
 // `models[gl_InstanceIndex]`.
                    if (scene_cull.active()) {
                        commands.bind_vertex_buffer(scene_cull.vertex_arena(), 0u);
                        commands.bind_index_buffer(scene_cull.index_arena());
                        for (const pbr_sample::SceneCullGroup& group : scene_cull.groups()) {
                            if (group.culler == nullptr || !group.culler->valid() ||
                                group.material == nullptr) {
                                continue;
                            }
 // The batch family has its own vertex module and fragment modules: the
 // vertex stage forwards gl_InstanceIndex and the fragment stage reads
 // `rows[]` from set 8, so a pipeline per permutation is all a batch needs.
                            rhi::Pipeline* batch_pipeline = scene_cull_shaders.get(
                                group.shader_key, false, rhi::TextureFormat::Rgba16Float, true, true, true,
                                !group.double_sided, true, true, /*instanced=*/true);
                            if (batch_pipeline == nullptr) {
                                continue;
                            }
                            commands.bind_pipeline(*batch_pipeline);
                            if (bindless_active) {
                                commands.bind_descriptor_set(5, bindless_textures.descriptor_set());
                            }
                            commands.bind_descriptor_set(
                                8, scene_cull.material_table_set(static_cast<u32>(frame)));
                            commands.bind_descriptor_set(0, *frames[frame].set);
                            commands.bind_descriptor_set(2, *ibl_set);
                            commands.bind_descriptor_set(
                                6, *ambient_volume_field.descriptor_set(static_cast<u32>(frame)));
                            commands.bind_descriptor_set(1, group.material->descriptor_set());
                            commands.bind_descriptor_set(
                                3, *(umbra_active ? frames[frame].umbra.set : frames[frame].shadow_set));
                            commands.bind_vertex_buffer(group.culler->models_buffer(), 1u);
                            commands.draw_indexed_indirect_count(group.culler->args_buffer(), 0,
                                                                 group.culler->count_buffer(), 0,
                                                                 group.culler->item_capacity());
                        }
                    }
                    static bool scene_cull_logged = false;
                    if (scene_cull.active() && !scene_cull_logged) {
                        WHALE_LOG_INFO("scene-cull",
                                       "forward indirect path: {} item(s) in {} batch(es), {} per-item",
                                       forward_batched_items, scene_cull.group_count(), forward_flat_items);
                        scene_cull_logged = true;
                    }
                    if (strata_page_shaders_ready) {
                        WHALE_LOG_INFO("strata",
                                       "forward page path: page geometry {} item(s) "
                                       "({} skinned, {} VTEX, {} alpha, {} transparent), flat {} item(s)",
                                       forward_page_items, forward_skinned_page_items,
                                       forward_vtex_page_items, forward_alpha_page_items,
                                       forward_transparent_page_items, forward_flat_items);
                    }
                });

 // Current-frame HZB + repair. Registered after the opaque pass so the build reads
 // the depth it just wrote; the repair draw follows in a load-only pass.
            add_strata_hzb_build();
            if (strata_repair_enabled && any_strata) {
                renderer::FrameGraph::RasterTargets repair_targets = opaque_targets;
                repair_targets.load_color = true;
                repair_targets.load_depth = true;
                next->add_indirect_pass(
                    "pbr.opaque.repair", repair_targets,
                    [&device, &shaders, &umbra_shaders, &vtex_shaders, &skin_shaders, &skin_umbra_shaders,
                     &bindless_shaders, &bindless_textures, &draw_items, &frames, &ibl_set,
                     &ambient_volume_field, umbra_active, bindless_active, scene_width,
                     scene_height](rhi::CommandList& commands) {
                        const usize frame =
                            static_cast<usize>(device.frame_index() % device.frames_in_flight());
                        renderer::ShaderLibrary& raster_shaders =
                            bindless_active ? bindless_shaders : (umbra_active ? umbra_shaders : shaders);
                        commands.set_viewport(0.0f, static_cast<f32>(scene_height),
                                              static_cast<f32>(scene_width), -static_cast<f32>(scene_height));
                        commands.set_scissor(0, 0, scene_width, scene_height);
                        bool bindless_bound = false;
                        for (const DrawItem& item : draw_items) {
                            if (item.strata == nullptr || item.mesh == nullptr) {
                                continue;
                            }
                            const bool use_skin_cache = item.skin_cache != nullptr;
                            u32 permutation = item.material->permutation();
                            if (item.skinned && !use_skin_cache) {
                                permutation |= renderer::ShaderPermutationSkinned;
                            }
                            const bool use_vtex = item.vtex != nullptr;
                            renderer::ShaderLibrary& library =
                                use_skin_cache ? (umbra_active ? skin_umbra_shaders : skin_shaders)
                                : use_vtex     ? vtex_shaders
                                               : raster_shaders;
                            rhi::Pipeline* pipeline =
                                library.get(permutation, false, rhi::TextureFormat::Rgba16Float, true, true,
                                            true, !item.double_sided, true, true);
                            if (pipeline == nullptr) {
                                continue;
                            }
                            commands.bind_pipeline(*pipeline);
                            if (bindless_active && !bindless_bound) {
                                commands.bind_descriptor_set(5, bindless_textures.descriptor_set());
                                bindless_bound = true;
                            }
                            commands.bind_descriptor_set(0, *frames[frame].set);
                            commands.bind_descriptor_set(2, *ibl_set);
                            commands.bind_descriptor_set(
                                6, *ambient_volume_field.descriptor_set(static_cast<u32>(frame)));
                            commands.bind_descriptor_set(1, item.material->descriptor_set());
                            commands.bind_descriptor_set(3, *((umbra_active && !use_vtex)
                                                                  ? frames[frame].umbra.set
                                                                  : frames[frame].shadow_set));
                            if (use_vtex) {
                                commands.bind_descriptor_set(4, *item.vtex->descriptor_set());
                            }
                            if (use_skin_cache) {
                                commands.bind_descriptor_set(
                                    4, item.skin_cache->descriptor_set(static_cast<u32>(frame)));
                            }
                            item.mesh->bind(commands);
                            commands.draw_indexed_indirect_count(item.strata->repair_args_buffer(), 0,
                                                                 item.strata->repair_count_buffer(), 0,
                                                                 item.strata->pair_capacity());
                        }
                    });
                next->add_pass_dependency("pbr.opaque.repair", "strata.repair.cull");
            }

 // Feedback reprojects the opaque depth over each virtual-textured
 // surface. The graph orders it after the depth producer; the copy is
 // read two frames later by begin_frame().
            for (auto& surface : vtex.surfaces) {
                if (!surface->runtime.add_feedback_pass(*next, depth, surface->plane, device.width(),
                                                        device.height())) {
                    WHALE_LOG_WARN("app", "virtual texture feedback pass could not be built");
                }
            }
        } else {
 // GBuffer pass: four color targets and depth, all cleared because this is the first
 // geometry pass. Alpha-masked draws are excluded and shaded by the forward overlay.
            renderer::FrameGraph::RasterTargets gbuffer_targets;
            gbuffer_targets.color = gbuffer.albedo;
            gbuffer_targets.color1 = gbuffer.normal;
            gbuffer_targets.color2 = gbuffer.material;
            gbuffer_targets.color3 = gbuffer.velocity;
            gbuffer_targets.depth = gbuffer.depth;
            gbuffer_targets.load_color = false;
            gbuffer_targets.load_depth = false;
            gbuffer_targets.clear = {0.0f, 0.0f, 0.0f, 0.0f};
            gbuffer_targets.clear_depth = 1.0f;
            const bool strata_sw_ab_only =
                options.strata_sw_ab && strata_sw_ab_item != std::numeric_limits<usize>::max();
            const usize strata_sw_ab_only_item = strata_sw_ab_item;
            next->add_raster_pass(
                "gbuffer", gbuffer_targets,
                [&device, &draw_items, &frames, &deferred, &bindless_textures, &strata_sw_pass, &scene_cull,
                 &scene_snapshot, strata_page_skinned_shaders_ready, bindless_active, scene_width,
                 scene_height, strata_sw_gbuffer_active, strata_sw_ab_only,
                 strata_sw_ab_only_item](rhi::CommandList& commands) {
                    if (strata_sw_gbuffer_active) {
 // Same four targets and depth as the mesh path; the visibility resolve
 // writes gl_FragDepth and discards empty pixels, leaving the pass clear.
                        strata_sw_pass.record_gbuffer(commands, scene_width, scene_height,
                                                      device.frame_index());
                        return;
                    }
                    const usize frame = static_cast<usize>(device.frame_index() % device.frames_in_flight());
                    commands.set_viewport(0.0f, static_cast<f32>(scene_height), static_cast<f32>(scene_width),
                                          -static_cast<f32>(scene_height));
                    commands.set_scissor(0, 0, scene_width, scene_height);

                    rhi::Pipeline* bound = nullptr;
                    bool bindless_bound = false;
                    u32 page_items = 0;
                    u32 skinned_page_items = 0;
                    u32 vtex_page_items = 0;
                    u32 alpha_page_items = 0;
                    u32 prev_palette_items = 0;
                    u32 bindless_page_items = 0;
                    u32 flat_items = 0;
 // Also snapshot-driven: same indices, so the deferred path stops reading the sample's
 // vector as its source of truth before the builder itself moves.
                    for (const renderer::ScenePrimitive& primitive : scene_snapshot.primitives()) {
                        if (primitive.id >= draw_items.size()) {
                            continue;
                        }
                        const DrawItem& item = draw_items[primitive.id];
                        if (strata_sw_ab_only &&
                            static_cast<usize>(&item - draw_items.data()) != strata_sw_ab_only_item) {
                            continue;
                        }
                        if ((item.alpha_mask && !item.alpha_mask_deferred) || item.mesh == nullptr) {
                            continue;
                        }
 // Batched items are drawn by the indirect block below, which reads its
 // transform and material row out of the culler's tables instead of the
 // material UBO. Only skipped once the batch pipelines exist, so a failed
 // pipeline creation falls back to per-item draws instead of losing geometry.
                        if (deferred.batch_ready &&
                            scene_cull.is_batched(static_cast<u32>(&item - draw_items.data()))) {
                            continue;
                        }
                        const bool use_skin_cache = item.skin_cache != nullptr;
                        const bool alpha_cutout = item.alpha_mask || item.alpha_mask_deferred;
                        const u32 pipeline_key =
                            (item.skinned && !use_skin_cache ? 2u : 0u) + (item.double_sided ? 1u : 0u);
 // Per-item capability check. The page vertex stage only carries the
 // static per-material stream, so every unsupported item keeps the flat
 // indexed GBuffer draw.
                        const auto page_decision = renderer::strata::select_strata_deferred_page_draw(
                            {.product_has_geometry_pages =
                                 item.strata != nullptr && item.strata->geometry_pages_enabled(),
                             .culler_pool_valid = item.strata != nullptr && item.strata->valid() &&
                                                  item.strata->pages_enabled(),
                             .page_pipeline_ready = deferred.page_ready,
                             .opaque = !alpha_cutout,
                             .alpha_mask = alpha_cutout,
 // The static cutout uses the page vertex module with the
 // cutout fragment module; the skinned cutout uses the SKINNING
 // page vertex module with the same fragment module.
                             .alpha_page_pipeline_ready =
                                 alpha_cutout && !item.skinned && deferred.page_alpha_ready,
                             .alpha_skinned_page_pipeline_ready =
                                 alpha_cutout && item.skinned && deferred.page_skinned_alpha_ready,
                             .alpha_material_representable =
                                 alpha_cutout && item.material != nullptr &&
                                 renderer::strata::strata_page_alpha_material_representable(
                                     item.material->permutation()),
                             .skinned = item.skinned,
                             .skin_cache = use_skin_cache,
                             .product_has_skin_stream =
                                 item.strata != nullptr && item.strata->geometry_skin_enabled(),
 // The skinned page gate covers the vertex module for a cutout
 // item and the opaque skinned pipeline otherwise; the cutout
 // permutation has its own alpha gate above.
                             .skinned_page_pipeline_ready =
                                 item.skinned && (alpha_cutout ? strata_page_skinned_shaders_ready
                                                               : deferred.page_skinned_ready),
                             .palette_bound = item.material != nullptr,
                             .virtual_textured = item.vtex != nullptr,
                             .page_vtex_pipeline_ready =
                                 item.vtex != nullptr &&
                                 (item.skinned ? deferred.page_skinned_vtex_ready : deferred.page_vtex_ready),
                             .vtex_descriptor_valid =
                                 item.vtex != nullptr && item.vtex->descriptor_set() != nullptr,
                             .bindless =
                                 bindless_active || (item.material != nullptr && item.material->bindless()),
                             .bindless_page_pipeline_ready =
                                 deferred.page_bindless_ready &&
                                 (bindless_active || (item.material != nullptr && item.material->bindless())),
                             .material_representable = item.material != nullptr &&
                                                       renderer::strata::strata_page_material_representable(
                                                           item.material->permutation()),
                             .frame_graph_deferred = true});
                        const bool use_page_geometry =
                            page_decision.path == renderer::strata::StrataDeferredPageDrawPath::PageGeometry;
                        const bool use_bindless_page =
                            use_page_geometry && deferred.page_bindless_ready && item.vtex == nullptr &&
                            !alpha_cutout &&
                            (bindless_active || (item.material != nullptr && item.material->bindless()));
                        rhi::Pipeline* pipeline =
                            use_page_geometry
                                ? (item.vtex != nullptr
                                       ? (item.skinned
                                              ? deferred.page_skinned_vtex[item.double_sided ? 1u : 0u].get()
                                              : deferred.page_vtex[item.double_sided ? 1u : 0u].get())
                                   : alpha_cutout
                                       ? (item.skinned
                                              ? deferred.page_skinned_alpha[item.double_sided ? 1u : 0u].get()
                                              : deferred.page_alpha[item.double_sided ? 1u : 0u].get())
                                   : use_bindless_page
                                       ? deferred.page_bindless[item.double_sided ? 1u : 0u].get()
                                       : (item.skinned
                                              ? (deferred.page_prev_palette_ready
                                                     ? deferred.page_prev_palette[item.double_sided ? 1u : 0u]
                                                           .get()
                                                     : deferred.page_skinned[item.double_sided ? 1u : 0u]
                                                           .get())
                                              : deferred.page[item.double_sided ? 1u : 0u].get()))
                            : item.alpha_mask_deferred
                                ? (item.skinned ? deferred.alpha_skinned[item.double_sided ? 1u : 0u].get()
                                                : deferred.alpha[item.double_sided ? 1u : 0u].get())
                            : bindless_active
                                ? (item.vtex != nullptr ? deferred.bindless_vtex[pipeline_key].get()
                                                        : deferred.bindless[pipeline_key].get())
                            : use_skin_cache       ? deferred.skin_cache[item.double_sided ? 1u : 0u].get()
                            : item.vtex != nullptr ? deferred.vtex[pipeline_key].get()
                                                   : deferred.opaque[pipeline_key].get();
                        if (pipeline == nullptr) {
                            continue;
                        }
                        if (pipeline != bound) {
                            commands.bind_pipeline(*pipeline);
                            bound = pipeline;
                        }
                        if (bindless_active && !bindless_bound) {
                            commands.bind_descriptor_set(3, bindless_textures.descriptor_set());
                            bindless_bound = true;
                        }
                        commands.bind_descriptor_set(0, *frames[frame].set);
                        commands.bind_descriptor_set(1, item.material->descriptor_set());
                        if (use_page_geometry) {
                            ++page_items;
                            if (use_bindless_page) {
                                ++bindless_page_items;
                            }
                            if (item.skinned) {
                                ++skinned_page_items;
                                if (deferred.page_prev_palette_ready && !use_bindless_page &&
                                    item.vtex == nullptr && !alpha_cutout) {
                                    ++prev_palette_items;
                                }
                            }
                            if (alpha_cutout) {
                                ++alpha_page_items;
                            }
                            if (item.vtex != nullptr) {
                                ++vtex_page_items;
 // gbuffer_vtex.frag reads the runtime page table and atlas at
 // set 2, the same descriptor set the flat VTEX draw binds.
                                commands.bind_descriptor_set(2, *item.vtex->descriptor_set());
                            }
                            const std::array<u32, 4> page_push = {
                                item.strata->geometry_stride() / 4u,
                                whale::asset::kStrataMaxClusterTriangles * 3u,
                                item.strata->instance_count() > 0u ? 1u : 0u, 0u};
                            commands.bind_descriptor_set(
                                7, item.strata->geometry_descriptor_set(device.frame_index()));
                            commands.push_constants(page_push.data(), static_cast<u32>(sizeof(page_push)));
                            commands.draw_indirect(item.strata->geometry_args_buffer(), 0, 1);
                            continue;
                        }
                        ++flat_items;
                        if (item.vtex != nullptr) {
 // Same page table, atlas and feedback state as the
 // forward path; there is no deferred copy.
                            commands.bind_descriptor_set(2, *item.vtex->descriptor_set());
                        }
                        if (use_skin_cache) {
                            commands.bind_descriptor_set(
                                2, item.skin_cache->descriptor_set(static_cast<u32>(frame)));
                        }
                        item.mesh->bind(commands);
 // Strata uses the same vertex/fragment modules and material block as a
 // mesh draw; only the draw command differs. Model placement stays in the
 // material UBO, so the indirect path never applies it twice.
                        if (item.strata != nullptr) {
                            commands.draw_indexed_indirect_count(item.strata->args_buffer(), 0,
                                                                 item.strata->count_buffer(), 0,
                                                                 item.strata->pair_capacity());
                            continue;
                        }
                        item.mesh->draw(commands, item.submesh);
                    }
 // `--scene-cull` deferred batch: the same arena/model-table/row-table contract as
 // the forward path. Only set 3 (the bindless array) and the pipeline differ,
 // because gbuffer.frag keeps the texture array at set 3.
                    if (deferred.batch_ready && scene_cull.active()) {
                        commands.bind_vertex_buffer(scene_cull.vertex_arena(), 0u);
                        commands.bind_index_buffer(scene_cull.index_arena());
                        for (const pbr_sample::SceneCullGroup& group : scene_cull.groups()) {
                            if (group.culler == nullptr || !group.culler->valid() ||
                                group.material == nullptr) {
                                continue;
                            }
                            rhi::Pipeline* batch_pipeline =
                                deferred.batch[group.double_sided ? 1u : 0u].get();
                            if (batch_pipeline == nullptr) {
                                continue;
                            }
                            commands.bind_pipeline(*batch_pipeline);
                            commands.bind_descriptor_set(0, *frames[frame].set);
                            commands.bind_descriptor_set(1, group.material->descriptor_set());
                            commands.bind_descriptor_set(3, bindless_textures.descriptor_set());
                            commands.bind_descriptor_set(
                                8, scene_cull.material_table_set(static_cast<u32>(frame)));
                            commands.bind_vertex_buffer(group.culler->models_buffer(), 1u);
                            commands.draw_indexed_indirect_count(group.culler->args_buffer(), 0,
                                                                 group.culler->count_buffer(), 0,
                                                                 group.culler->item_capacity());
                        }
                        static bool deferred_batch_logged = false;
                        if (!deferred_batch_logged) {
                            WHALE_LOG_INFO("scene-cull",
                                           "deferred indirect path: {} item(s) in {} batch(es), {} "
                                           "per-item",
                                           static_cast<u32>(scene_cull.batched_items().size()),
                                           scene_cull.group_count(), flat_items);
                            deferred_batch_logged = true;
                        }
                    }
                    if (deferred.page_ready) {
                        WHALE_LOG_INFO(
                            "strata",
                            "deferred GBuffer path: page geometry {} item(s) "
                            "({} skinned, {} prev-palette, {} VTEX, {} alpha, {} bindless), flat {} item(s)",
                            page_items, skinned_page_items, prev_palette_items, vtex_page_items,
                            alpha_page_items, bindless_page_items, flat_items);
                    }
                });
            if (strata_sw_gbuffer_active) {
 // The visibility buffers are external storage buffers, so the graph needs an
 // explicit ordering edge from the compute raster to the fragment resolve.
                next->add_pass_dependency("gbuffer", "strata.sw.raster");
            }

 // Deferred feedback uses the GBuffer depth. Both the GBuffer and
 // the forward opaque pass feed the same residency state; only the
 // pass that produced depth differs.
            for (auto& surface : vtex.surfaces) {
                if (!surface->runtime.add_feedback_pass(*next, gbuffer.depth, surface->plane, device.width(),
                                                        device.height())) {
                    WHALE_LOG_WARN("app", "virtual texture feedback pass could not be built");
                }
            }

 // Current-frame HZB + repair, after the GBuffer and before lighting consumes it.
            add_strata_hzb_build();
            if (strata_repair_enabled && any_strata) {
                renderer::FrameGraph::RasterTargets repair_targets = gbuffer_targets;
                repair_targets.load_color = true;
                repair_targets.load_depth = true;
                next->add_indirect_pass(
                    "gbuffer.repair", repair_targets,
                    [&device, &draw_items, &frames, &deferred, &bindless_textures, bindless_active,
                     scene_width, scene_height](rhi::CommandList& commands) {
                        const usize frame =
                            static_cast<usize>(device.frame_index() % device.frames_in_flight());
                        commands.set_viewport(0.0f, static_cast<f32>(scene_height),
                                              static_cast<f32>(scene_width), -static_cast<f32>(scene_height));
                        commands.set_scissor(0, 0, scene_width, scene_height);
                        rhi::Pipeline* bound = nullptr;
                        bool bindless_bound = false;
                        for (const DrawItem& item : draw_items) {
                            if (item.strata == nullptr || item.mesh == nullptr || item.alpha_mask) {
                                continue;
                            }
                            const bool use_skin_cache = item.skin_cache != nullptr;
                            const bool use_page = item.strata->geometry_pages_enabled();
                            const u32 side = item.double_sided ? 1u : 0u;
                            const u32 pipeline_key = (item.skinned && !use_skin_cache ? 2u : 0u) + side;
                            rhi::Pipeline* pipeline =
                                use_page               ? (deferred.page_bindless_ready && bindless_active
                                                              ? deferred.page_bindless[side].get()
                                                          : item.skinned ? deferred.page_skinned[side].get()
                                                                         : deferred.page[side].get())
                                : bindless_active      ? deferred.bindless[pipeline_key].get()
                                : use_skin_cache       ? deferred.skin_cache[side].get()
                                : item.vtex != nullptr ? deferred.vtex[pipeline_key].get()
                                                       : deferred.opaque[pipeline_key].get();
                            if (pipeline == nullptr) {
                                continue;
                            }
                            if (pipeline != bound) {
                                commands.bind_pipeline(*pipeline);
                                bound = pipeline;
                            }
                            if (bindless_active && !bindless_bound) {
                                commands.bind_descriptor_set(3, bindless_textures.descriptor_set());
                                bindless_bound = true;
                            }
                            commands.bind_descriptor_set(0, *frames[frame].set);
                            commands.bind_descriptor_set(1, item.material->descriptor_set());
                            if (item.vtex != nullptr) {
                                commands.bind_descriptor_set(2, *item.vtex->descriptor_set());
                            }
                            if (use_skin_cache) {
                                commands.bind_descriptor_set(
                                    2, item.skin_cache->descriptor_set(static_cast<u32>(frame)));
                            }
                            if (use_page) {
                                const std::array<u32, 4> page_push = {
                                    item.strata->geometry_stride() / 4u,
                                    whale::asset::kStrataMaxClusterTriangles * 3u,
                                    item.strata->instance_count() > 0u ? 1u : 0u, 0u};
                                commands.bind_descriptor_set(
                                    7, item.strata->geometry_descriptor_set(device.frame_index()));
                                commands.push_constants(page_push.data(),
                                                        static_cast<u32>(sizeof(page_push)));
                                commands.draw_indirect(item.strata->repair_args_buffer(), 0, 1);
                            } else {
                                item.mesh->bind(commands);
                                commands.draw_indexed_indirect_count(item.strata->repair_args_buffer(), 0,
                                                                     item.strata->repair_count_buffer(), 0,
                                                                     item.strata->pair_capacity());
                            }
                        }
                    });
                next->add_pass_dependency("gbuffer.repair", "strata.repair.cull");
            }

 // ===== lighting ====================================================
 // Lux cluster cull runs before any lighting pass. It fills the R2 range/index
 // buffers from the animated demo light list; the lighting pass only reads them.
            if (lux_enabled && lux.ready) {
                next->add_compute_pass(
                    "cluster.cull", {}, {}, [&device, &lux, &light_field](rhi::CommandList& commands) {
                        const usize slot =
                            static_cast<usize>(device.frame_index() % device.frames_in_flight());
                        if (lux.cullers[slot]) {
                            (void)lux.cullers[slot]->record(commands, light_field.view_lights, lux.aabbs);
                        }
                    });
            }

 // R4 deferred decals: project into the DBuffer after the GBuffer depth exists and
 // before lighting consumes it.
            renderer::DecalTargets decal_targets;
            if (decals_enabled) {
                for (u32 slot = 0; slot < device.frames_in_flight(); ++slot) {
                    decal_frame_sets[slot] = frames[slot].set.get();
                }
                decal_targets = renderer::add_decal_targets(*next, gbuffer.width, gbuffer.height);
                decal_pass.add_to_graph(
 *next, decal_targets, gbuffer.depth, decal_descs,
                    std::span<const rhi::DescriptorSet*>(decal_frame_sets.data(), device.frames_in_flight()),
                    &decal_state);
            }

 // Deferred lighting: reconstruct world position from depth, evaluate the sun, the two
 // point lights and IBL, and write the HDR target (sky included for background pixels).
            std::array<const rhi::Buffer*, kMaxFramesInFlight> camera_buffers{};
            std::array<const rhi::Buffer*, kMaxFramesInFlight> light_buffers{};
            std::array<const rhi::Buffer*, kMaxFramesInFlight> view_buffers{};
            std::array<const rhi::Buffer*, kMaxFramesInFlight> shadow_buffers{};
            std::array<const rhi::Buffer*, kMaxFramesInFlight> umbra_param_buffers{};
            std::array<const rhi::Buffer*, kMaxFramesInFlight> umbra_table_buffers{};
            for (u32 slot = 0; slot < device.frames_in_flight(); ++slot) {
                camera_buffers[slot] = frames[slot].camera.get();
                light_buffers[slot] = frames[slot].lights.get();
                view_buffers[slot] = frames[slot].view.get();
                shadow_buffers[slot] = frames[slot].shadow.get();
                umbra_param_buffers[slot] = frames[slot].umbra.params.get();
                umbra_table_buffers[slot] = frames[slot].umbra.page_table.get();
            }
 // Glint probes update before lighting. add_to_graph imports the persistent atlases and
 // adds glint.probe_trace/update/border; lighting declares the ShaderRead edges.
            renderer::TextureHandle glint_irradiance = renderer::FrameGraph::kInvalid;
            renderer::TextureHandle glint_depth = renderer::FrameGraph::kInvalid;
            std::array<const rhi::Buffer*, kMaxFramesInFlight> glint_volumes{};
            const bool glint_async = async_compute_enabled && glint_enabled;
            if (glint_enabled && glint.pass.valid() && glint.pass.enabled()) {
                if (glint_async) {
 // The probe passes run on the async queue (recorded in the frame loop). The graph
 // only needs the imported atlases so deferred lighting declares the ShaderRead
 // edge; the ownership acquire/release is recorded around the graph below.
 // add_to_graph() normally writes the IBL cube into the trace slot, so do it
 // here as well.
                    glint.pass.set_ibl_texture(*ibl.irradiance);
                    glint_irradiance = next->import_texture(*glint.pass.irradiance_atlas());
                    glint_depth = next->import_texture(*glint.pass.depth_atlas());
                } else {
                    const renderer::TextureHandle glint_ibl = next->import_texture(*ibl.irradiance);
                    if (!glint.pass.add_to_graph(*next, glint_ibl, glint_irradiance, glint_depth)) {
                        WHALE_LOG_WARN("app", "failed to add the Glint probe passes to the graph");
                        glint_irradiance = renderer::FrameGraph::kInvalid;
                        glint_depth = renderer::FrameGraph::kInvalid;
                    }
                }
            }
            for (u32 slot = 0; slot < device.frames_in_flight(); ++slot) {
                glint_volumes[slot] = glint.pass.volume_buffer_for(slot);
            }

 // Glint L2 cache build (capture -> light -> parent mip -> radiosity -> integrate).
 // It runs after probe_border so the L1 atlases are valid and in ShaderRead layout;
 // the graph declares both atlases as reads.
            if (glint.surfaces_enabled) {
                if (glint_irradiance == renderer::FrameGraph::kInvalid ||
                    glint_depth == renderer::FrameGraph::kInvalid ||
                    !glint.surface_pass.add_to_graph(*next, glint_irradiance, glint_depth)) {
                    WHALE_LOG_WARN("app", "failed to add the Glint surface-cache passes to the graph");
                }
            }

            const auto frame_span = [&](const auto& array) {
                return std::span<const rhi::Buffer* const>(array.data(), device.frames_in_flight());
            };
            renderer::DeferredLightingResources lighting_resources;
            lighting_resources.camera = frame_span(camera_buffers);
            lighting_resources.lights = frame_span(light_buffers);
            lighting_resources.view = frame_span(view_buffers);
            lighting_resources.shadow = frame_span(shadow_buffers);
            lighting_resources.irradiance = ibl.irradiance.get();
            lighting_resources.prefiltered = ibl.prefiltered.get();
            lighting_resources.brdf_lut = ibl.brdf_lut.get();
            lighting_resources.shadow_map = umbra_active ? umbra_atlas.get() : shadow_texture.get();
            std::array<const rhi::Buffer*, kMaxFramesInFlight> cloud_shadow_buffers{};
            for (u32 slot = 0; slot < device.frames_in_flight(); ++slot) {
                cloud_shadow_buffers[slot] = cloud_shadows.active ? cloud_shadows.pass.uniform_buffer(slot)
                                                                  : cloud_shadows.fallback.uniforms();
            }
            lighting_resources.cloud_shadow = frame_span(cloud_shadow_buffers);
            lighting_resources.cloud_shadow_map =
                cloud_shadows.active ? cloud_shadows.pass.shadow_map() : cloud_shadows.fallback.map();
            if (umbra_active) {
                lighting_resources.umbra_params = frame_span(umbra_param_buffers);
                lighting_resources.umbra_page_tables = frame_span(umbra_table_buffers);
                lighting_resources.umbra_atlas = umbra_atlas.get();
            }
            lighting_resources.probe_irradiance = glint.pass.irradiance_atlas();
            lighting_resources.probe_depth = glint.pass.depth_atlas();
            lighting_resources.probe_state = glint.pass.probe_state_buffer();
            lighting_resources.probe_volumes = frame_span(glint_volumes);
            lighting_resources.probe_irradiance_handle = glint_irradiance;
            lighting_resources.probe_depth_handle = glint_depth;
            lighting_resources.glint_diffuse = glint.surfaces_enabled && glint.surface_config.diffuse;
            lighting_resources.glint_diffuse_weight = glint.surface_config.diffuse_weight;
            lighting_resources.glint_surface_denoise = glint.surface_config.denoise;
            lighting_resources.glint_surface_card_count = static_cast<u32>(glint.surface_pass.cards().size());
            lighting_resources.glint_surface_cards = glint.surface_pass.cards_buffer();
            lighting_resources.glint_surface_pages = glint.surface_pass.pages_buffer();
            lighting_resources.glint_surface_texels = glint.surface_pass.surface_buffer();
            lighting_resources.glint_surface_indirect = glint.surface_pass.indirect_buffer();
 // The second generation reaches the shaded frame here and nowhere else: the diffuse
 // injection is the only path that samples the surface-cache radiosity. Null buffer or a
 // zero gain keeps the injection on the first generation.
            lighting_resources.glint_surface_bounce2 = glint.surface_pass.bounce2_buffer();

            lighting_resources.glint_bounce2_gain =
                glint.surface_config.bounce2 ? glint.surface_config.bounce2_gain : 0.0f;
            lighting_resources.layered_materials = layered_material_buffer.get();
            const u32 ambient_slot = static_cast<u32>(device.frame_index() % device.frames_in_flight());
            lighting_resources.ambient_volume_params = ambient_volume_field.params_buffer(ambient_slot);
            lighting_resources.ambient_volume_grid = ambient_volume_field.grid_buffer(ambient_slot);
            hdr =
                deferred.lighting.add_to_graph(*next, gbuffer, umbra_active ? umbra_atlas_handle : shadow,
                                               lighting_resources, decals_enabled ? &decal_targets : nullptr);
            if (hdr == renderer::FrameGraph::kInvalid) {
                WHALE_LOG_ERROR("app", "failed to add the deferred lighting pass to the graph");
            } else if (cloud_shadow_handle != renderer::FrameGraph::kInvalid) {
 // RAW edge: the shadow trace writes the map the deferred receiver samples.
                next->add_read("deferred.lighting", cloud_shadow_handle);
            }

 // Lux: stochastic local lights from the cluster grid, temporal/spatial resolve,
 // and the instanced demo orbs. The base deferred image is the additive composite
 // target, so the feature-off pixel path is untouched.
            if (lux_enabled && lux.ready && hdr != renderer::FrameGraph::kInvalid) {
                std::array<const rhi::Buffer*, kMaxFramesInFlight> lux_uniforms{};
                std::array<const rhi::Buffer*, kMaxFramesInFlight> lux_lights_buffer{};
                std::array<const rhi::Buffer*, kMaxFramesInFlight> lux_ranges{};
                std::array<const rhi::Buffer*, kMaxFramesInFlight> lux_indices{};
                std::array<const rhi::Buffer*, kMaxFramesInFlight> lux_shadow_uniforms{};
                std::array<const rhi::Buffer*, kMaxFramesInFlight> lux_shadow_pages{};
                std::array<const rhi::Buffer*, kMaxFramesInFlight> lux_shadow_lights{};
                std::array<const rhi::Buffer*, kMaxFramesInFlight> lux_light_function_records{};
                for (u32 slot = 0; slot < device.frames_in_flight(); ++slot) {
                    if (!lux.cullers[slot]) {
                        continue;
                    }
                    lux_uniforms[slot] = &lux.cullers[slot]->uniform_buffer();
                    lux_lights_buffer[slot] = &lux.cullers[slot]->light_buffer();
                    lux_ranges[slot] = &lux.cullers[slot]->range_buffer();
                    lux_indices[slot] = &lux.cullers[slot]->index_buffer();
                    lux_light_function_records[slot] = frames[slot].lux_light_function_records.get();
                    if (lux_shadows_active) {
                        const pbr_sample::LuxShadowFrameBuffers slot_buffers = lux_shadows.buffers(slot);
                        lux_shadow_uniforms[slot] = slot_buffers.uniforms;
                        lux_shadow_pages[slot] = slot_buffers.pages;
                        lux_shadow_lights[slot] = slot_buffers.lights;
                    }
                }
                renderer::lux::LuxResources lux_resources;
                lux_resources.cluster_uniforms = frame_span(lux_uniforms);
                lux_resources.cluster_lights = frame_span(lux_lights_buffer);
                lux_resources.cluster_ranges = frame_span(lux_ranges);
                lux_resources.cluster_indices = frame_span(lux_indices);
                lux_resources.shadows.local_shadows = lux_shadows_active;
                lux_resources.shadows.uniforms = frame_span(lux_shadow_uniforms);
                lux_resources.shadows.pages = frame_span(lux_shadow_pages);
                lux_resources.shadows.lights = frame_span(lux_shadow_lights);
                lux_resources.shadows.atlas = umbra_atlas.get();
                lux_resources.shadows.atlas_handle = umbra_atlas_handle;
                lux_resources.light_function_records = frame_span(lux_light_function_records);
                lux_resources.light_function_atlas = lux.light_function_atlas_texture.get();
                const renderer::TextureHandle lux_lit =
                    lux.pass.add_to_graph(*next, gbuffer, hdr, lux_resources);
                if (lux_lit == renderer::FrameGraph::kInvalid) {
                    WHALE_LOG_WARN("app", "failed to add the Lux passes to the graph");
                } else {
                    hdr = lux_lit;
                }

                if (lux.orb_pipeline && sphere_mesh != nullptr && !light_field.orbs.empty()) {
 // The staging copy must run outside a render pass, so it gets its own compute
 // pass. The raster pass declares the dependency below to keep it live.
                    next->add_compute_pass(
                        "lux.orb_upload", {}, {}, [&device, &lux, &light_field](rhi::CommandList& commands) {
                            if (light_field.orbs.empty()) {
                                return;
                            }
                            const usize slot =
                                static_cast<usize>(device.frame_index() % device.frames_in_flight());
                            const u64 bytes = static_cast<u64>(light_field.orbs.size()) * sizeof(OrbInstance);
                            if (!lux.orb_staging[slot] ||
                                !lux.orb_staging[slot]->write(light_field.orbs.data(), bytes)) {
                                return;
                            }
                            commands.buffer_barrier(*lux.orb_staging[slot], rhi::BufferAccess::HostWrite,
                                                    rhi::BufferAccess::TransferRead);
                            commands.buffer_barrier(*lux.orb_buffers[slot], rhi::BufferAccess::ShaderRead,
                                                    rhi::BufferAccess::TransferWrite);
                            commands.copy_buffer(*lux.orb_staging[slot], *lux.orb_buffers[slot], bytes);
                            commands.buffer_barrier(*lux.orb_buffers[slot], rhi::BufferAccess::TransferWrite,
                                                    rhi::BufferAccess::ShaderRead);
                            commands.compute_to_graphics_barrier();
                        });

                    renderer::FrameGraph::RasterTargets orb_targets;
                    orb_targets.color = hdr;
                    orb_targets.depth = gbuffer.depth;
                    orb_targets.load_color = true;
                    orb_targets.load_depth = true;
                    next->add_raster_pass(
                        "lux.orbs", orb_targets,
                        [&device, &lux, &light_field, &sphere_mesh](rhi::CommandList& commands) {
                            if (light_field.orbs.empty()) {
                                return;
                            }
                            const usize slot =
                                static_cast<usize>(device.frame_index() % device.frames_in_flight());
                            commands.set_viewport(0.0f, static_cast<f32>(device.height()),
                                                  static_cast<f32>(device.width()),
                                                  -static_cast<f32>(device.height()));
                            commands.set_scissor(0, 0, device.width(), device.height());
                            commands.bind_pipeline(*lux.orb_pipeline);
                            commands.bind_descriptor_set(0, *lux.orb_sets[slot]);
                            sphere_mesh->bind(commands);
                            const renderer::Submesh& range = sphere_mesh->submesh(0);
                            commands.draw_indexed(range.index_count,
                                                  static_cast<u32>(light_field.orbs.size()),
                                                  range.first_index, 0, 0);
                        });
                    next->add_pass_dependency("lux.orbs", "lux.orb_upload");
                }
            }

 // Alpha-masked materials stay forward: they load the lit HDR + depth and are shaded
 // by the existing uber-shader (including IBL and shadows). Items that opted into the
 // deferred alpha-test permutation are already in the GBuffer.
            const bool has_alpha_mask =
                std::any_of(draw_items.begin(), draw_items.end(), [](const DrawItem& item) {
                    return item.alpha_mask && !item.alpha_mask_deferred;
                });
            if (has_alpha_mask) {
                renderer::FrameGraph::RasterTargets overlay_targets;
                overlay_targets.color = hdr;
                overlay_targets.color1 = velocity;
                overlay_targets.depth = depth;
                overlay_targets.load_color = true;
                overlay_targets.load_depth = true;
                next->add_raster_pass(
                    "pbr.forward_overlay", overlay_targets,
                    [&device, &shaders, &umbra_shaders, &bindless_shaders, &bindless_umbra_shaders,
                     &bindless_vtex_shaders, &bindless_vtex_umbra_shaders, &vtex_shaders, &vtex_umbra_shaders,
                     &bindless_textures, &draw_items, &frames, &ibl_set, &ambient_volume_field, umbra_active,
                     bindless_active, scene_width, scene_height](rhi::CommandList& commands) {
                        const usize frame =
                            static_cast<usize>(device.frame_index() % device.frames_in_flight());
                        renderer::ShaderLibrary& raster_shaders =
                            bindless_active ? (umbra_active ? bindless_umbra_shaders : bindless_shaders)
                                            : (umbra_active ? umbra_shaders : shaders);
                        commands.set_viewport(0.0f, static_cast<f32>(scene_height),
                                              static_cast<f32>(scene_width), -static_cast<f32>(scene_height));
                        commands.set_scissor(0, 0, scene_width, scene_height);
                        bool bindless_bound = false;
                        for (const DrawItem& item : draw_items) {
                            if (!item.alpha_mask || item.alpha_mask_deferred || item.mesh == nullptr) {
                                continue;
                            }
                            u32 permutation = item.material->permutation();
                            if (item.skinned) {
                                permutation |= renderer::ShaderPermutationSkinned;
                            }
                            const bool use_vtex = item.vtex != nullptr;
                            renderer::ShaderLibrary& library =
                                use_vtex
                                    ? (bindless_active ? (umbra_active ? bindless_vtex_umbra_shaders
                                                                       : bindless_vtex_shaders)
                                                       : (umbra_active ? vtex_umbra_shaders : vtex_shaders))
                                    : raster_shaders;
                            rhi::Pipeline* pipeline =
                                library.get(permutation, false, rhi::TextureFormat::Rgba16Float, true, true,
                                            true, !item.double_sided, true, true);
                            if (pipeline == nullptr) {
                                continue;
                            }
                            commands.bind_pipeline(*pipeline);
                            if (bindless_active && !bindless_bound) {
                                commands.bind_descriptor_set(5, bindless_textures.descriptor_set());
                                bindless_bound = true;
                            }
                            commands.bind_descriptor_set(0, *frames[frame].set);
                            commands.bind_descriptor_set(2, *ibl_set);
                            commands.bind_descriptor_set(
                                6, *ambient_volume_field.descriptor_set(static_cast<u32>(frame)));
                            commands.bind_descriptor_set(1, item.material->descriptor_set());
                            commands.bind_descriptor_set(
                                3, *(umbra_active ? frames[frame].umbra.set : frames[frame].shadow_set));
                            if (use_vtex) {
                                commands.bind_descriptor_set(4, *item.vtex->descriptor_set());
                            }
                            item.mesh->bind(commands);
 // Alpha-masked Strata items still use the forward overlay pipeline;
 // the cluster cut and indirect arguments are the same ones the cull
 // pass filled for this draw item.
                            if (item.strata != nullptr) {
                                commands.draw_indexed_indirect_count(item.strata->args_buffer(), 0,
                                                                     item.strata->count_buffer(), 0,
                                                                     item.strata->pair_capacity());
                                continue;
                            }
                            item.mesh->draw(commands, item.submesh);
                        }
                    });
                next->add_read("pbr.forward_overlay", umbra_active ? umbra_atlas_handle : shadow);
                if (cloud_shadow_handle != renderer::FrameGraph::kInvalid) {
                    next->add_read("pbr.forward_overlay", cloud_shadow_handle);
                }
                if (strata_repair_enabled && any_strata) {
                    next->add_indirect_pass(
                        "pbr.forward_overlay.repair", overlay_targets,
                        [&device, &shaders, &umbra_shaders, &draw_items, &frames, &ibl_set,
                         &ambient_volume_field, umbra_active, scene_width,
                         scene_height](rhi::CommandList& commands) {
                            const usize frame =
                                static_cast<usize>(device.frame_index() % device.frames_in_flight());
                            renderer::ShaderLibrary& active_shaders = umbra_active ? umbra_shaders : shaders;
                            commands.set_viewport(0.0f, static_cast<f32>(scene_height),
                                                  static_cast<f32>(scene_width),
                                                  -static_cast<f32>(scene_height));
                            commands.set_scissor(0, 0, scene_width, scene_height);
                            for (const DrawItem& item : draw_items) {
 // An alpha-masked item whose material is representable in the GBuffer
 // already drew through the Strata GBuffer pass above (it is the
 // alpha_mask_deferred case), so drawing it again here would shade
 // the same clusters twice and darken the cutout. Only the items the
 // GBuffer could not take reach this overlay.
                                if (!item.alpha_mask || item.alpha_mask_deferred || item.strata == nullptr ||
                                    item.mesh == nullptr) {
                                    continue;
                                }
                                u32 permutation = item.material->permutation();
                                if (item.skinned) {
                                    permutation |= renderer::ShaderPermutationSkinned;
                                }
                                rhi::Pipeline* pipeline =
                                    active_shaders.get(permutation, false, rhi::TextureFormat::Rgba16Float,
                                                       true, true, true, !item.double_sided, true, true);
                                if (pipeline == nullptr) {
                                    continue;
                                }
                                commands.bind_pipeline(*pipeline);
                                commands.bind_descriptor_set(0, *frames[frame].set);
                                commands.bind_descriptor_set(2, *ibl_set);
                                commands.bind_descriptor_set(
                                    6, *ambient_volume_field.descriptor_set(static_cast<u32>(frame)));
                                commands.bind_descriptor_set(1, item.material->descriptor_set());
                                commands.bind_descriptor_set(
                                    3, *(umbra_active ? frames[frame].umbra.set : frames[frame].shadow_set));
                                item.mesh->bind(commands);
                                commands.draw_indexed_indirect_count(item.strata->repair_args_buffer(), 0,
                                                                     item.strata->repair_count_buffer(), 0,
                                                                     item.strata->pair_capacity());
                            }
                        });
                    next->add_pass_dependency("pbr.forward_overlay.repair", "strata.repair.cull");
                }
            }
        }

 // ===== effects =====================================================
 // Glint L2 reflections: trace half-res GGX from the deferred GBuffer, denoise, then add
 // the specular term to the lit image. Debug views replace the image with the selected
 // surface-cache visualisation. The pass is absent unless --glint-reflections or
 // --glint-surface-debug was requested. Exposure is added later in the post chain so the
 // Rivet-aware source selection still applies.
        if (glint.surfaces_enabled && glint.reflections_pass.valid() &&
            (glint.surface_config.reflections ||
             glint.surface_config.debug != renderer::GlintSurfaceDebugView::Off)) {
            renderer::GlintReflectionInputs reflection_inputs;
            reflection_inputs.lit = hdr;
            reflection_inputs.depth = depth;
            reflection_inputs.normals = gbuffer.normal;
            reflection_inputs.material = gbuffer.material;
            const usize reflection_slot =
                static_cast<usize>(device.frame_index() % device.frames_in_flight());
            const renderer::TextureHandle reflected = glint.reflections_pass.add_to_graph(
 *next, reflection_inputs, glint.surface_pass, glint.surface_config, device.width(),
                device.height(), camera.position(), camera.view(),
                camera.projection(static_cast<f32>(device.width()) /
                                  static_cast<f32>(device.height() > 0 ? device.height() : 1)),
                glint.pass.volume_buffer_for(reflection_slot));
            if (reflected != renderer::FrameGraph::kInvalid) {
                hdr = reflected;
            } else {
                WHALE_LOG_WARN("app", "failed to add the Glint reflection chain");
            }
        }

        if (options.ember && ember_pass.valid()) {
 // The deferred lighting target is a storage image, not a color attachment. Give the
 // transparent particle pass a real color target and seed it with the lit image.
            rhi::TextureDesc ember_desc;
            ember_desc.width = scene_width;
            ember_desc.height = scene_height;
            ember_desc.format = rhi::TextureFormat::Rgba16Float;
            ember_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                               rhi::TextureUsage::TransferSrc | rhi::TextureUsage::TransferDst;
            ember_desc.name = "ember_color";
            const renderer::TextureHandle ember_color = next->create_texture(ember_desc);
            next->add_copy_pass("ember.copy", hdr, ember_color);
            ember_pass.add_to_graph(*next, ember_color, depth);
            next->add_pass_dependency("particles.render", "ember.copy");
            hdr = ember_color;
        }
 // Per-object mask for the "stencil" outline mode. Toon materials write coverage into a
 // single-channel target with the opaque depth buffer rejecting hidden fragments; the
 // fullscreen outline then dilates it by the authored width. This is a software mask
 // rather than a hardware stencil attachment because the v1 RHI has no stencil state.
        renderer::TextureHandle outline_mask = renderer::FrameGraph::kInvalid;
        const bool wants_mask = active_outline_mode == renderer::OutlineMode::Stencil ||
                                active_outline_mode == renderer::OutlineMode::Both;
        if (options.toon && wants_mask && outline_mask_pass.valid()) {
            rhi::TextureDesc mask_desc;
            mask_desc.width = scene_width;
            mask_desc.height = scene_height;
            mask_desc.format = rhi::TextureFormat::Rgba8Unorm;
            mask_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
            mask_desc.name = "outline_object_mask";
            outline_mask = next->create_texture(mask_desc);
            if (outline_mask == renderer::FrameGraph::kInvalid) {
                WHALE_LOG_WARN("app", "failed to create the outline object mask");
            } else {
                renderer::FrameGraph::RasterTargets mask_targets;
                mask_targets.color = outline_mask;
                mask_targets.depth = depth;
                mask_targets.load_color = false;
                mask_targets.load_depth = true;
                mask_targets.clear = {0.0f, 0.0f, 0.0f, 0.0f};
                next->add_raster_pass(
                    "toon.outline.mask", mask_targets,
                    [&device, &draw_items, &frames, &outline_mask_pass, scene_width,
                     scene_height](rhi::CommandList& commands) {
                        const usize frame =
                            static_cast<usize>(device.frame_index() % device.frames_in_flight());
                        commands.set_viewport(0.0f, static_cast<f32>(scene_height),
                                              static_cast<f32>(scene_width), -static_cast<f32>(scene_height));
                        commands.set_scissor(0, 0, scene_width, scene_height);
                        for (const DrawItem& item : draw_items) {
                            if (item.mesh == nullptr || item.material == nullptr) {
                                continue;
                            }
                            if ((item.material->permutation() & renderer::ShaderPermutationToon) == 0u) {
                                continue;
                            }
                            const bool use_skin_cache = item.skin_cache != nullptr;
                            rhi::Pipeline* pipeline =
                                outline_mask_pass.pipeline(item.skinned && !use_skin_cache, use_skin_cache);
                            if (pipeline == nullptr) {
                                continue;
                            }
                            commands.bind_pipeline(*pipeline);
                            commands.bind_descriptor_set(0, *frames[frame].set);
                            commands.bind_descriptor_set(1, item.material->descriptor_set());
                            if (use_skin_cache) {
                                commands.bind_descriptor_set(
                                    2, item.skin_cache->descriptor_set(static_cast<u32>(frame)));
                            }
                            item.mesh->bind(commands);
 // Full-mesh draw: the depth test rejects clusters that are not the
 // visible surface, so mask coverage matches the forward image.
                            item.mesh->draw(commands, item.submesh);
                        }
                    });
            }
        }

 // Screen-space outline. It reads the opaque depth (ShaderRead edge) and the optional
 // object mask, then overwrites edge pixels in the HDR/velocity MRT; the runtime toggle
 // only skips the fullscreen draw, so toggling does not rebuild the graph.
        if (options.toon && outline_pass.valid() && active_outline_mode != renderer::OutlineMode::Off) {
            renderer::OutlineSettings outline_settings;
            outline_settings.mode = active_outline_mode;
            outline_settings.width = options.outline_width;
            outline_settings.threshold = options.outline_threshold;
            outline_settings.normal_threshold = options.outline_normal_threshold;
            outline_settings.color = options.outline_color;
            outline_settings.near_plane = camera.near_plane();
            outline_settings.far_plane = camera.far_plane();
            outline_settings.tan_half_fov_y = std::tan(radians(camera.field_of_view_y_degrees()) * 0.5f);
            outline_settings.aspect =
                scene_height > 0 ? static_cast<f32>(scene_width) / static_cast<f32>(scene_height) : 1.0f;
            outline_settings.enabled = true;
            outline_pass.add_to_graph(*next, hdr, velocity, depth, outline_mask, outline_settings,
                                      &outline_enabled, scene_width, scene_height);
        }

        if (!deferred_enabled && shadows_enabled && !umbra_active && options.debug_shadow_map &&
            shadow_debug_pipeline) {
            renderer::FrameGraph::RasterTargets debug_targets;
            debug_targets.color = hdr;
            debug_targets.load_color = true;
            next->add_raster_pass("debug.shadow_map", debug_targets,
                                  [&device, &frames, &shadow_debug_pipeline, scene_width,
                                   scene_height](rhi::CommandList& commands) {
                                      const usize frame = static_cast<usize>(device.frame_index() %
                                                                             device.frames_in_flight());
                                      commands.set_viewport(0.0f, 0.0f, static_cast<f32>(scene_width),
                                                            static_cast<f32>(scene_height));
                                      commands.set_scissor(0, 0, scene_width, scene_height);
                                      commands.bind_pipeline(*shadow_debug_pipeline);
                                      commands.bind_descriptor_set(0, *frames[frame].shadow_set);
                                      commands.draw(3);
                                  });
            next->add_read("debug.shadow_map", shadow);
        }

 // --- R3 screen-space effects ----------------------------------------------------------
 // ===== screen space ================================================
 // SSAO reads depth (and the GBuffer normal/material on the deferred path); SSR reads the
 // lit HDR color and writes a full-resolution reflection target. The forward composite
 // applies both to the lit image. On the deferred path the same AO target is the future
 // input for `deferred.lighting` (see docs/screen-space.md).
        renderer::ScreenSpaceView screen_view;
        screen_view.view = camera.view();
        screen_view.projection = camera.projection(static_cast<f32>(scene_width) /
                                                   static_cast<f32>(scene_height > 0 ? scene_height : 1));
        screen_view.near_plane = camera.near_plane();
        screen_view.far_plane = camera.far_plane();
        screen_view.width = scene_width;
        screen_view.height = scene_height;

 // The Hi-Z pyramid is a per-frame ring: resolve the slot at record time so the trace never
 // reads the previous frame's pyramid.
        renderer::SsrHzbInput ssr_hzb;
        if (strata_hzb_enabled && options.ssr_hiz) {
            ssr_hzb.buffer = strata_hzb_pass.buffer_for_frame(device.frame_index());
            ssr_hzb.frame_buffer = [&strata_hzb_pass](u64 frame) {
                return strata_hzb_pass.buffer_for_frame(frame);
            };
            ssr_hzb.frame_ready = [&ssr_hzb_frame_ready, &options](u64) {
 // The sample-only readback diagnostic reports a failed gate even though the build
 // succeeded, so the production data exercises the forced-linear branch.
                return !options.ssr_readback_force_linear && ssr_hzb_frame_ready;
            };
            ssr_hzb.layout.level_count = strata_hzb_pass.level_count();
            ssr_hzb.layout.mip0_width = strata_hzb_pass.mip0_width(scene_width);
            ssr_hzb.layout.mip0_height = strata_hzb_pass.mip0_height(scene_height);
            ssr_hzb.layout.half_mip0 = strata_hzb_pass.half_mip0();
        }

        const renderer::TextureHandle gbuffer_normals =
            deferred_enabled ? gbuffer.normal : renderer::FrameGraph::kInvalid;
        const renderer::TextureHandle gbuffer_material =
            deferred_enabled ? gbuffer.material : renderer::FrameGraph::kInvalid;
        const pbr_sample::ScreenSpaceFrameInputs screen_space_inputs{
 *next,
            options,
            screen_view,
            hdr,
            depth,
            velocity,
            gbuffer_normals,
            gbuffer_material,
            next->import_texture(*ibl.prefiltered),
            static_cast<f32>(ibl.prefilter_mips > 0 ? ibl.prefilter_mips - 1 : 0),
            ssr_hzb,
            glint.surface_config.reflections};
        const pbr_sample::ScreenSpaceFrameResult screen_space_frame =
            pbr_sample::record_screen_space(screen_space, screen_space_inputs);
        ssr_readback_depth = screen_space_frame.readback_depth;
        ssr_readback_normals = screen_space_frame.readback_normals;
        ssr_readback_material = screen_space_frame.readback_material;
        ssr_readback_velocity = screen_space_frame.readback_velocity;
        ssr_readback_scene = screen_space_frame.readback_scene;
        ssr_readback_reflection = screen_space_frame.reflection;
        if (ssr_hzb.layout.valid()) {
            ssr_readback_hzb_layout = screen_space_frame.readback_hzb_layout;
        }
        renderer::TextureHandle screen_space_source = screen_space_frame.source;

 // --- R10 height / volumetric fog, R12 volumetric clouds -----------------------------
 // ===== composites ==================================================
 // Both composites replace the lit HDR scene with a fullscreen pass, so they are registered
 // together in PbrSceneComposite; the fog runs first so it attenuates reflections and AO too.
        const pbr_sample::SceneCompositeInputs scene_composite_inputs{
 *next, device, fog_pass, cloud_pass, screen_space_source, depth, scene_width, scene_height};
        const pbr_sample::SceneCompositeResult scene_composite =
            pbr_sample::record_scene_composite(scene_composite_inputs);
        renderer::TextureHandle scene_source = scene_composite.scene_color;
 // Remembers the pre-cloud HDR scene for the composite's sampler bindings after the graph
 // compiles (scene_source is replaced by the cloud composite output).
        renderer::TextureHandle cloud_input_handle = scene_composite.cloud_input;

 // ===== temporal ====================================================
 // Rivet supersamples the scene at an internal resolution and upsamples it; without it TAA
 // resolves the jittered history directly at the scene extent.
        renderer::TextureHandle temporal_handle = renderer::FrameGraph::kInvalid;
        if (rivet_enabled) {
            temporal_handle = rivet_pass.add_to_graph(*next, scene_source, velocity, depth, gbuffer_normals,
                                                      rivet_settings);
            if (temporal_handle == renderer::FrameGraph::kInvalid) {
 // The scene targets are already at the reduced extent, so the tonemap would
 // upsample them; do not silently switch to TAA, which expects a full-res input.
                WHALE_LOG_ERROR("app",
                                "Rivet graph chain could not be built; tonemapping the internal image");
            }
        } else if (taa_settings.enabled) {
            temporal_handle = taa.add_to_graph(*next, scene_source, velocity, depth, taa_settings);
        }

        if (!vtex.surfaces.empty() && options.vtex_debug) {
            if (!vtex.surfaces.front()->runtime.add_debug_pass(*next, scene_source)) {
                WHALE_LOG_WARN("app", "virtual texture debug pass could not be built");
            }
        }
        renderer::TextureHandle post_source =
            temporal_handle != renderer::FrameGraph::kInvalid ? temporal_handle : scene_source;

 // v2: full-resolution analytic local-fog splat. Uses the view assembled for this frame
 // (built later in the frame body, so this is the previous frame's view on the first frame)
 // and feeds the additive source straight into post.tonemap.
        if (options.local_fog_calibrate && !local_fog_calibration_done && !local_fog_volumes.empty()) {
            renderer::local_fog::ViewCamera calibration_camera;
            calibration_camera.position = camera.position();
            calibration_camera.forward = camera.forward();
            calibration_camera.right = camera.right();
            calibration_camera.up = camera.up();
            calibration_camera.near_plane = camera.near_plane();
            renderer::LocalFogCalibration calibration;
            renderer::LocalFogCalibrationReport calibration_report;
            std::vector<renderer::local_fog::Volume> sources(local_fog_volumes.begin(),
                                                             local_fog_volumes.end());
            std::string calibration_error;
            if (renderer::calibrate_splat_to_froxel(sources, calibration_camera, fog_grid, 128u, 72u, 8u,
                                                    calibration, calibration_report, &calibration_error)) {
                local_fog_gain = calibration.scale_rgb;
                WHALE_LOG_INFO("app", "Local fog splat gain {:.3f} (MAE {:.5f} -> {:.5f})", local_fog_gain,
                               calibration_report.mean_abs_error_before,
                               calibration_report.mean_abs_error_after);
            } else {
                WHALE_LOG_WARN("app", "local fog calibration failed: {}", calibration_error);
            }
            local_fog_calibration_done = true; // fit once per run
        }

        renderer::TextureHandle lfv_splat_target = renderer::FrameGraph::kInvalid;
        if (options.local_fog && lfv_splat.valid() && !local_fog_view.empty()) {
            lfv_splat_target =
                lfv_splat.add_pass(*next, local_fog_view, camera.position(), camera.forward(),
                                   sun.sky_illuminance(), sun.direction, 0.25f, 200.0f,
                                   renderer::local_fog::global_start_distance(10.0f), local_fog_gain);
            if (lfv_splat_target != renderer::FrameGraph::kInvalid) {
                next->add_read("post.tonemap", lfv_splat_target);
                lfv_splat_active = true;
            }
        }

 // ===== post ========================================================
 // Exposure meters the full-resolution image. With Rivet the metered source is the upscaled
 // result; the default path keeps metering the raw HDR exactly as before.
        const renderer::TextureHandle exposure_source =
            rivet_enabled && temporal_handle != renderer::FrameGraph::kInvalid ? post_source : hdr;
        const renderer::TextureHandle exposure_handle =
            auto_exposure.add_to_graph(*next, exposure_source, exposure_settings);
        if (exposure_handle == renderer::FrameGraph::kInvalid) {
            WHALE_LOG_ERROR("app", "failed to add the exposure chain to the graph");
        }

 // R9 order: TAA -> motion blur -> DoF -> exposure/bloom -> grading -> tonemap. Motion blur
 // and DoF read velocity/depth; bloom thresholds the ungraded HDR and is added by the
 // tonemap, so it is declared before the grading LUT (docs/design/post-stack.md).
        if (motion_blur_enabled) {
            const renderer::TextureHandle blurred =
                motion_blur_pass.add_to_graph(*next, post_source, velocity, motion_blur_settings);
            if (blurred != renderer::FrameGraph::kInvalid) {
                post_source = blurred;
            }
        }
 // renderer2-spec section 3: skip DoF above 0.5 m/frame so the CoC cannot fight the
 // motion vectors. The skip removes the three DoF passes instead of running them with a
 // zero CoC; `graph_dirty` rebuilds the chain when the gate flips back.
        const bool dof_active = dof_enabled && !dof_skip_active;
        if (dof_enabled) {
            dof_settings.near_plane = camera.near_plane();
            dof_settings.far_plane = camera.far_plane();
            dof_settings.max_coc_pixels = options.post.dof_max_coc_pixels;
        }
        if (dof_active) {
            const u32 passes_before_dof = next->pass_count();
            const renderer::TextureHandle dof_out =
                dof_pass.add_to_graph(*next, post_source, depth, dof_settings);
 // A skipped DoF must leave the graph untouched; a live one registers exactly
 // dof.coc, dof.gather and dof.composite.
            WHALE_VERIFY(next->pass_count() == passes_before_dof + 3u);
            if (dof_out != renderer::FrameGraph::kInvalid) {
                post_source = dof_out;
            }
        }

        renderer::TextureHandle bloom_handle = renderer::FrameGraph::kInvalid;
        if (options.bloom) {
            renderer::BloomConfig bloom_config;
            bloom_config.threshold = options.bloom_threshold;
            bloom_config.knee = 0.5f;
            bloom_config.levels = 6;
            bloom_handle = bloom.add_to_graph(*next, post_source, exposure_handle, bloom_config);
            if (bloom_handle == renderer::FrameGraph::kInvalid) {
                WHALE_LOG_WARN("app", "bloom disabled: graph chain could not be built");
            }
        }
        if (grading_enabled) {
            const renderer::TextureHandle graded = grading_pass.add_to_graph(*next, post_source);
            if (graded != renderer::FrameGraph::kInvalid) {
                post_source = graded;
            }
        }

 // ===== output ======================================================
 // Headless mode tonemaps into a dedicated offscreen image; the hidden swapchain is
 // still acquired/presented by the RHI but is never read back.
        const renderer::TextureHandle color_output =
            offscreen_target ? next->import_texture(*offscreen_target) : backbuffer;
        renderer::FrameGraph::RasterTargets tonemap_targets;
        tonemap_targets.color = color_output;
 // With Rivet the scene depth is at the internal extent, which cannot be attached to the
 // output-resolution tonemap target; tonemap does not sample depth anyway.
        tonemap_targets.depth = (offscreen_target && !rivet_enabled) ? depth : renderer::FrameGraph::kInvalid;
 // The fullscreen tonemap covers every pixel; an offscreen target can clear instead of
 // loading undefined contents on the first frame. The diagnostic readback needs the
 // GBuffer depth the SSR trace consumed, so it loads instead of clearing that attachment;
 // tonemap neither samples nor depth-tests the scene depth, so the image is unchanged.
        tonemap_targets.load_color = !offscreen_target;
        tonemap_targets.load_depth = !options.ssr_readback_dir.empty();
        next->add_raster_pass("post.tonemap", tonemap_targets,
                              [&tonemap, &tonemap_params](rhi::CommandList& commands) {
                                  tonemap.record(commands, tonemap_params);
                              });
 // ===== strata preview ===============================================
 // Strata software raster preview. All preview slots are imported and declared so the graph
 // keeps the compute pass alive and transitions every slot; the callbacks use the slot for
 // the device's current frame, so frame N+1 never aliases the texture frame N samples.
        if (strata_sw_ready) {
            std::vector<renderer::TextureHandle> sw_preview_handles;
            sw_preview_handles.reserve(strata_sw_pass.slot_count());
            for (u32 slot = 0; slot < strata_sw_pass.slot_count(); ++slot) {
                if (rhi::Texture* preview = strata_sw_pass.preview_texture_for_slot(slot)) {
                    sw_preview_handles.push_back(next->import_texture(*preview));
                }
            }
            if (!sw_preview_handles.empty()) {
                next->add_compute_pass("strata.sw.raster", {}, sw_preview_handles,
                                       [&strata_sw_pass, &device](rhi::CommandList& commands) {
                                           (void)strata_sw_pass.record(commands, device.frame_index());
                                       });
                if (strata_sw_gbuffer_active) {
 // The preview is optional: the deferred resolve consumes the visibility
 // buffers through the GBuffer pass instead. Keep the compute pass alive and
 // its per-slot textures transitioned, but do not composite a debug image.
                    next->add_side_effect(sw_preview_handles.front());
                } else {
                    renderer::FrameGraph::RasterTargets sw_targets;
                    sw_targets.color = color_output;
                    sw_targets.load_color = true;
                    next->add_raster_pass("strata.sw.preview", sw_targets,
                                          [&strata_sw_pass, &device](rhi::CommandList& commands) {
                                              strata_sw_pass.record_preview(commands, device.width(),
                                                                            device.height());
                                          });
                    for (const renderer::TextureHandle handle : sw_preview_handles) {
                        next->add_read("strata.sw.preview", handle);
                    }
                    next->add_pass_dependency("strata.sw.preview", "post.tonemap");
                    if (offscreen_target) {
                        next->add_side_effect(color_output);
                    }
                }
            }
        }
 // ===== edges =======================================================
 // The HZB build has no in-frame texture consumer; make it a producer of the final pass
 // so the graph keeps it live and schedules it after the depth-writing opaque pass.
        if (strata_hzb_enabled) {
            next->add_pass_dependency("post.tonemap", "strata.hzb.build");
        }
        if (offscreen_target) {
 // import_texture() is not a final output by itself; keep the tonemap pass that
 // writes it alive even though nothing samples it.
            next->add_side_effect(color_output);
        }
 // The tonemap pass samples the post-TAA source, exposure and bloom; these edges keep the
 // producers alive and insert the attachment -> ShaderRead barriers.
        next->add_read("post.tonemap", post_source);
        next->add_read("post.tonemap", exposure_handle);
        if (bloom_handle != renderer::FrameGraph::kInvalid) {
            next->add_read("post.tonemap", bloom_handle);
        }
 // Sampling the shadow array in the opaque pass keeps the cascade passes alive and inserts
 // the DepthAttachment -> ShaderRead barrier. Deferred registers the same dependency in
 // DeferredLightingPass::add_to_graph().
        if (!deferred_enabled) {
            next->add_read("pbr.opaque", umbra_active ? umbra_atlas_handle : shadow);
            if (cloud_shadow_handle != renderer::FrameGraph::kInvalid) {
 // Same RAW edge as deferred: the forward uber-shader samples the cloud map.
                next->add_read("pbr.opaque", cloud_shadow_handle);
            }
 // A pass with no texture resources is not a graph root by itself; tie the compute cull
 // to the geometry pass that consumes its indirect arguments.
            if (any_strata) {
                next->add_pass_dependency("pbr.opaque", "strata.cull");
            }
            if (scene_cull.active()) {
                next->add_pass_dependency("pbr.opaque", "scene.cull");
            }
        } else {
            if (any_strata) {
                next->add_pass_dependency("gbuffer", "strata.cull");
            }
            if (scene_cull.active()) {
                next->add_pass_dependency("gbuffer", "scene.cull");
            }
        }

 // The skin cache pass writes no texture, so it needs an explicit edge to
 // the pass that consumes its buffers. The shadow passes run first in the
 // frame, so they must also wait for the dispatch (the cache is shared by
 // both passes, not re-evaluated per pass).
        if (character.gpu_skin_active) {
            next->add_pass_dependency(deferred_enabled ? "gbuffer" : "pbr.opaque", "skin.cache");
            if (shadows_enabled) {
                if (umbra_active) {
                    next->add_pass_dependency("umbra.render", "skin.cache");
                } else {
                    next->add_pass_dependency("shadow.cascades", "skin.cache");
                }
            }
        }

        next->compile();
        if (!options.graph_dot.empty()) {
            next->dump_dot(options.graph_dot);
        }
        next->set_profiler(profiler.enabled() ? &profiler : nullptr);
        if (fog_pass.valid()) {
            rhi::Texture* fog_depth_texture = next->texture(depth);
            rhi::Texture* fog_scene_texture = next->texture(screen_space_source);
            if (fog_depth_texture != nullptr && fog_scene_texture != nullptr) {
                fog_pass.set_targets(device, *fog_depth_texture, *fog_scene_texture);
            }
        }
 // The cloud trace samples scene depth; the composite samples the pre-cloud scene colour
 // and depth. Both must be bound after compile, while the device is idle.
        if (cloud_pass.valid() && cloud_input_handle != renderer::FrameGraph::kInvalid) {
            rhi::Texture* cloud_depth_texture = next->texture(depth);
            rhi::Texture* cloud_scene_texture = next->texture(cloud_input_handle);
            if (cloud_depth_texture != nullptr && cloud_scene_texture != nullptr) {
                cloud_pass.set_targets(device, *cloud_depth_texture, *cloud_scene_texture);
            }
        }
        WHALE_LOG_INFO("app", "frame graph: {} pass(es), {} live", next->pass_count(),
                       next->live_pass_count());

        if (rhi::Texture* hdr_texture = next->texture(hdr)) {
            rhi::Texture* bloom_texture = bloom_handle != renderer::FrameGraph::kInvalid
                                              ? next->texture(bloom_handle)
                                              : &bloom.black_texture();
            rhi::Texture* exposure_texture = next->texture(exposure_handle);
            rhi::Texture* source_texture = next->texture(post_source);
            if (bloom_texture == nullptr || exposure_texture == nullptr || source_texture == nullptr ||
                !tonemap.set_sources(device, *source_texture, *exposure_texture, *bloom_texture)) {
                WHALE_LOG_ERROR("app", "failed to bind the tonemap sources");
            } else if (lfv_splat_target != renderer::FrameGraph::kInvalid) {
                rhi::Texture* lfv_texture = next->texture(lfv_splat_target);
                if (lfv_texture != nullptr) {
                    (void)tonemap.set_local_fog_source(device, *lfv_texture);
                }
            }
            (void)hdr_texture;
        }

 // M1, completed: the plan is built from the passes the frame *actually declared*, so it cannot drift
 // from a hand-written list. `add()` refuses a group that goes backwards, so a frame whose real order
 // breaks the phases comes back short — that size difference is the report, and it names the first
 // offending pass.
        {
            const std::vector<std::string> declared = next->pass_names();
            render_phase_plan = renderer::render_phase_plan_for(declared);
            if (render_phase_plan.size() != declared.size()) {
 // The shortfall is not necessarily at the end: a pass can be refused in
 // the middle and later passes still accepted. Name the first declared
 // pass the plan did not accept instead of indexing by the shortfall.
                std::string_view offending;
                for (const std::string& name : declared) {
                    bool accepted = false;
                    for (const renderer::RenderPhaseGroup& group : render_phase_plan.groups()) {
                        if (group.name == name) {
                            accepted = true;
                            break;
                        }
                    }
                    if (!accepted) {
                        offending = name;
                        break;
                    }
                }
                std::string joined;
                for (const std::string& name : declared) {
                    joined += name;
                    joined += ' ';
                }
                WHALE_LOG_ERROR("render",
                                "pass plan broke phase order at '{}': {} of {} pass(es) accepted; the frame "
                                "would read an unwritten target. Declared order: {}",
                                offending, render_phase_plan.size(), declared.size(), joined);
            }
            if (render_phase_plan.size() != declared_group_count) {
                WHALE_LOG_INFO("render", "pass plan: {} pass(es) in phase order, {} group(s)",
                               render_phase_plan.size(),
                               render_phase_plan.count(renderer::RenderPhase::Geometry));
                declared_group_count = render_phase_plan.size();
            }
        }

 // Retires last frame's graph (waiting for the device, because its textures are still in flight) and
 // adopts this one. The wait used to live in the sample's frame loop.
        graph = scene_renderer.commit_frame();
    };

    const auto start = std::chrono::steady_clock::now();
    auto previous_time = start;
 // Deterministic and headless captures ignore input so window focus or synthetic events
 // cannot move the camera or toggle a temporal effect mid-capture.
    const bool interactive = !options.bench && !options.deterministic && !options.headless;
    u32 rendered_frames = 0;
    constexpr f32 fixed_animation_step = 1.0f / 60.0f;
    std::unique_ptr<rhi::Buffer> capture_buffer;
    bool capture_recorded = false;

    const u32 bench_measured = std::max(1u, options.bench_frames);
    const u32 bench_warmup = options.bench_warmup;
 // Two extra frames retire the last timestamp slots so every measured frame has GPU results.
    const u32 bench_total = bench_warmup + bench_measured + device.frames_in_flight();
    std::unordered_map<u64, f64> bench_gpu_by_frame;
    bool bench_first_frame_recorded = false;
    if (options.bench) {
        bench_gpu_by_frame.reserve(bench_total);
        WHALE_LOG_INFO("bench", "measuring frames [{}, {}) plus {} retire frames", bench_warmup,
                       bench_warmup + bench_measured, device.frames_in_flight());
    }

    while (!window.should_close()) {
        window.poll_events();
        if (window.should_close()) {
            break;
        }

        u32 width = 0;
        u32 height = 0;
        if (window.consume_resize(width, height)) {
            device.resize(width, height);
            auto_exposure.request_reset();
            graph_dirty = true;
        }

        if (window.minimized() && !options.headless) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }

        if (options.resize_stress && rendered_frames > 0 && rendered_frames % 30 == 0) {
            const bool large = ((rendered_frames / 30) % 2) == 0;
            WHALE_LOG_INFO("app", "resize stress at frame {}: {}x{}", rendered_frames, large ? 1600u : 960u,
                           large ? 900u : 540u);
 // Resize the SDL window (hidden in headless mode) so the surface's currentExtent
 // follows. The next loop's consume_resize() then calls Device::resize(); build_graph()
 // recreates the offscreen target and the Strata HZB ring at the new scene extent.
            window.set_size(large ? 1600u : 960u, large ? 900u : 540u);
        }

        const auto now = std::chrono::steady_clock::now();
 // Benchmarks and headless captures run on a fixed 60 Hz clock; benchmark frames must not
 // depend on render speed, and deterministic captures must not depend on machine speed.
        const f32 delta_time =
            (options.bench || options.headless)
                ? (1.0f / 60.0f)
                : std::min(static_cast<f32>(std::chrono::duration<f64>(now - previous_time).count()), 0.1f);
        previous_time = now;

        f32 mouse_x = 0.0f;
        f32 mouse_y = 0.0f;
        window.mouse_delta(mouse_x, mouse_y);
        if (interactive && window.mouse_captured()) {
            camera.look(mouse_x, mouse_y);
        }

        Vec3 movement{0.0f, 0.0f, 0.0f};
        if (window.key_down(platform::Key::A)) {
            movement.x -= 1.0f;
        }
        if (window.key_down(platform::Key::D)) {
            movement.x += 1.0f;
        }
        if (window.key_down(platform::Key::Q)) {
            movement.y -= 1.0f;
        }
        if (window.key_down(platform::Key::E)) {
            movement.y += 1.0f;
        }
        if (window.key_down(platform::Key::S)) {
            movement.z -= 1.0f;
        }
        if (window.key_down(platform::Key::W)) {
            movement.z += 1.0f;
        }
        if (interactive && length_squared(movement) > 0.0f) {
            const f32 speed = window.key_down(platform::Key::LeftShift) ? 6.0f : 2.5f;
            camera.move(normalize(movement), speed * delta_time);
        }

        const bool ibl_key = interactive && window.key_down(platform::Key::I);
        if (ibl_key && !ibl_key_previous) {
            ibl_enabled = !ibl_enabled;
            WHALE_LOG_INFO("app", "IBL {}", ibl_enabled ? "on" : "off");
        }
        ibl_key_previous = ibl_key;
        if (options.toon) {
            const bool outline_key = window.key_down(platform::Key::O);
            if (outline_key && !outline_key_previous) {
                outline_enabled = !outline_enabled;
                WHALE_LOG_INFO("app", "toon outline {}", outline_enabled ? "on" : "off");
            }
            outline_key_previous = outline_key;

            const bool ramp_key = window.key_down(platform::Key::L);
            if (ramp_key && !toon_ramp_key_previous) {
                toon_ramp_enabled = !toon_ramp_enabled;
                WHALE_LOG_INFO("app", "toon ramp {}", toon_ramp_enabled ? "on" : "off");
            }
            toon_ramp_key_previous = ramp_key;
        }
        if (interactive && window.key_down(platform::Key::Num0)) {
            debug_view = 0;
        }
        if (interactive && window.key_down(platform::Key::Num1)) {
            debug_view = 1;
        }
        if (interactive && window.key_down(platform::Key::Num2)) {
            debug_view = 2;
        }
        if (interactive && window.key_down(platform::Key::Num3)) {
            debug_view = 3;
        }
        if (interactive && window.key_down(platform::Key::Num4)) {
            debug_view = 4;
        }
        if (interactive && window.key_down(platform::Key::Num5)) {
            debug_view = 5;
        }
        if (interactive && window.key_down(platform::Key::Num6)) {
            debug_view = 6;
        }
        if (interactive && window.key_down(platform::Key::Num7)) {
            debug_view = 7;
        }
        if (interactive && window.key_down(platform::Key::Num8)) {
            debug_view = 8;
        }
        if (interactive && window.key_down(platform::Key::Num9)) {
            debug_view = 9;
        }
        const bool shadow_key = interactive && window.key_down(platform::Key::H);
        if (shadow_key && !shadow_key_previous) {
            shadows_enabled = !shadows_enabled;
            shadow_cascades.clear();
            graph_dirty = true;
            WHALE_LOG_INFO("app", "shadows {}", shadows_enabled ? "on" : "off");
        }
        shadow_key_previous = shadow_key;

        const bool auto_exposure_key = interactive && window.key_down(platform::Key::X);
        if (auto_exposure_key && !auto_exposure_key_previous) {
            auto_exposure.set_mode(!auto_exposure.automatic());
            auto_exposure.request_reset();
            auto_exposure.reset(device, exposure);
            graph_dirty = true;
            WHALE_LOG_INFO("app", "auto exposure {}", auto_exposure.automatic() ? "on" : "off");
        }
        auto_exposure_key_previous = auto_exposure_key;

 // R10 time-of-day scrub: [ and ] move the sun in 15 minute steps. The sky-view LUT is
 // rebuilt every frame, so only the uniform block changes; the IBL bake keeps its startup
 // sun (documented limitation in docs/sky-atmosphere.md).
        const bool time_minus_key = !options.bench && window.key_down(platform::Key::LeftBracket);
        const bool time_plus_key = !options.bench && window.key_down(platform::Key::RightBracket);
        if ((time_minus_key && !time_minus_previous) || (time_plus_key && !time_plus_previous)) {
            const f32 step = time_plus_key ? 0.25f : -0.25f;
            time_of_day.hours += step;
            if (time_of_day.hours < 0.0f) {
                time_of_day.hours += 24.0f;
            }
            if (time_of_day.hours >= 24.0f) {
                time_of_day.hours -= 24.0f;
            }
            sun = time_of_day.evaluate();
            directional_direction = sun.direction;
            light_travel_direction = -sun.direction;
            exposure =
                renderer::pbr::exposure_from_ev100(std::clamp(sun.suggested_ev100(), -4.0f, 1.0f), 1.2f);
            exposure_settings.manual_ev100 = std::clamp(sun.suggested_ev100(), -4.0f, 1.0f);
            auto_exposure.reset(device, exposure);
 // Runtime IBL rebake, matching the reference's state-versioned atmosphere LUT
 // re-evaluation (SkyAtmosphereRendering.cpp:1688-1701): the scrub
 // changes the atmosphere state, so the sky/irradiance/prefiltered
 // images are re-rendered in place (same textures, no graph rebuild)
 // and the stale-startup-sun limitation goes away.
            ibl_desc.sun_direction = sun.direction;
            ibl_desc.sun_color = sun.sky_illuminance();
            if (!renderer::bake_ibl(device, paths.shaders, ibl, ibl_desc, &ibl_error)) {
                WHALE_LOG_WARN("app", "IBL rebake failed: {}", ibl_error);
            }
            WHALE_LOG_INFO("app", "time of day {:.2f}h (sun elevation {:.1f} deg)", time_of_day.hours,
                           sun.elevation_degrees);
        }
        time_minus_previous = time_minus_key;
        time_plus_previous = time_plus_key;
        light_data.direction = Vec4(sun.direction, 0.0f);
        light_data.color =
            color_chart_scene ? Vec4(0.0f, 0.0f, 0.0f, 1.0f) : Vec4(sun.color * sun.direct_intensity, 1.0f);

        const auto sim_start = std::chrono::steady_clock::now();
        if (character.ready) {
 // Animation and pose demos moved to `PbrCharacterDemo.cpp`; the keys are sampled here so the
 // module stays free of the platform window.
            const pbr_sample::CharacterFrameInputs character_frame{
                options,
                interactive,
                interactive && window.key_down(platform::Key::M),
                interactive && window.key_down(platform::Key::P),
                interactive && window.key_down(platform::Key::LeftBracket),
                interactive && window.key_down(platform::Key::RightBracket),
                delta_time,
                fixed_animation_step};
            pbr_sample::CharacterFrameResult character_step;
            pbr_sample::update_character(character_frame, character, character_step);
            skin_legacy_upload_ms += character_step.palette_upload_ms;
            skin_upload_frames += character_step.upload_frames;

 // Both cloth paths share these inputs; only the async one also records compute.
            pbr_sample::ClothFrameInputs cloth_frame{options, character.palette, delta_time,
                                                     fixed_animation_step};
            cloth_frame.view_dir = camera.forward();
            cloth_frame.fallback_side = camera.right();
            if (cloth.ready && !cloth.async) {
                pbr_sample::step_cloth(cloth_frame, cloth);
            }
        }
        const auto sim_end = std::chrono::steady_clock::now();

 // Hot reload stalls the device and is not part of a benchmark; keep it out of measured
 // frames entirely.
        if (!options.bench && rendered_frames > 0 && rendered_frames % 30 == 0) {
            device.wait_idle();
            if (shaders.reload_if_changed()) {
                WHALE_LOG_INFO("app", "PBR shaders reloaded");
            }
            if (!vtex.surfaces.empty() && vtex_shaders.reload_if_changed()) {
                WHALE_LOG_INFO("app", "virtual-textured PBR shaders reloaded");
            }
            if (vtex_umbra_shaders.reload_if_changed()) {
                WHALE_LOG_INFO("app", "virtual-textured UMBRA PBR shaders reloaded");
            }
            if (bindless_active) {
                (void)bindless_shaders.reload_if_changed();
                (void)bindless_umbra_shaders.reload_if_changed();
                (void)bindless_vtex_shaders.reload_if_changed();
                (void)bindless_vtex_umbra_shaders.reload_if_changed();
            }
        }

        if (cooked_watch) {
            const std::vector<asset::AssetEvent> asset_events = cooked_content.poll();
            if (!asset_events.empty()) {
                cooked_dirty = true;
            }
        }
        if (cooked_dirty && !options.cooked.empty()) {
            cooked_dirty = false;
            WHALE_LOG_INFO("app", "cooked assets changed; rebuilding the cooked set");
 // Replace before the next frame is recorded. The uploader only frees
 // the previous generation after the frame boundary below.
            retire_cooked(device.frame_index() + device.frames_in_flight());
            if (!load_cooked()) {
                WHALE_LOG_WARN("app", "cooked reload failed; the cooked set is unavailable");
            }
        }

        if (options.bench && rendered_frames == bench_warmup) {
            const u64 first_measured = device.frame_index();
            profiler.set_collection_window(first_measured, first_measured + bench_measured - 1);
        }
        profiling::reset_frame_counters();
        const auto frame_start = std::chrono::steady_clock::now();
        if (device.begin_frame()) {
            if (cooked_uploader) {
                cooked_uploader->retire_for_frame(device.frame_index());
            }
 // Capture before end_frame(): the device increments its frame counter there, while
 // the profiler records the index passed to begin_frame().
            const u64 frame_number = device.frame_index();
            if (options.glint_world_motion != 0.0f) {
                const f32 distance = options.glint_world_motion * static_cast<f32>(frame_number);
                camera.set_position(camera_home + Vec3{distance, 0.0f, 0.0f});
 // Keep the authored focus point (the courtyard character) in frame while the
 // camera translates, so the motion capture shows the same subject and lighting.
                constexpr f32 kFocusZ = 8.5f;
                const f32 focus_depth = std::max(camera_home.z - kFocusZ, 0.5f);
                camera.set_orientation(camera_home_yaw - std::atan2(distance, focus_depth),
                                       camera_home_pitch);
            }
            if (options.camera_motion != 0.0f) {
 // Deterministic capture aid: the DoF speed gate compares this frame's eye
 // position with the previous one, so a +X pan flips it after the first frame.
                camera.set_position(camera.position() + Vec3{options.camera_motion, 0.0f, 0.0f});
            }
 // The cache rotates one palette/cache buffer set per frame slot. The
 // slot fence was just waited on, so this host write cannot race the
 // draw or dispatch that used the slot two frames ago.
            if (character.gpu_skin_active) {
                const u32 skin_slot = static_cast<u32>(frame_number % device.frames_in_flight());
                const auto skin_upload_start = std::chrono::steady_clock::now();
 // Upload only the rig's bones; the tail stays identity.
                const std::span<const Mat4> skin_palette(character.palette.data(),
                                                         character.model.skeleton.bone_count());
                if (!character.skin_cache.update_palette(skin_slot, skin_palette)) {
                    WHALE_LOG_ERROR("app", "gpu-skin: failed to upload the frame {} palette", frame_number);
                }
                skin_cache_upload_ms += std::chrono::duration<f64, std::milli>(
                                            std::chrono::steady_clock::now() - skin_upload_start)
                                            .count();
            }
            if (cloth.ready && cloth.async) {
 // The async path owns its own inputs: it runs outside the character block, after the
 // slot fence was waited on by begin_frame().
                pbr_sample::ClothFrameInputs cloth_frame{options, character.palette, delta_time,
                                                         fixed_animation_step};
                cloth_frame.commands = &device.command_list();
                cloth_frame.frame_number = frame_number;
                cloth_frame.view_dir = camera.forward();
                cloth_frame.fallback_side = camera.right();
                pbr_sample::record_cloth(cloth_frame, cloth);
            }
            if (dof_enabled) {
                const Vec3 position = camera.position();
                if (have_previous_camera_position) {
                    const f32 camera_speed = length(position - previous_camera_position);
                    const bool skip = renderer::dof_skipped_for_camera_speed(
                        camera_speed, options.post.dof_max_camera_speed_m_per_frame);
                    if (skip != dof_skip_active) {
                        dof_skip_active = skip;
                        graph_dirty = true;
                    }
                }
                previous_camera_position = position;
                have_previous_camera_position = true;
            }
 // The guard covers `--lava` without an active Glint path: the pool box only exists when
 // the probe scene was built, so the pulse has nothing to drive and nothing to index.
            if (options.lava && glint.lava_box_index < glint.boxes.size()) {
 // The pulse is frame-index-driven, so a deterministic run stays reproducible, and
 // both light paths (probe field and surface atlas) read the same value this frame.
                glint.boxes[glint.lava_box_index].emissive = pbr_sample::glint_lava_emissive(frame_number);
                if (glint.surfaces_enabled) {
                    if (!glint.surface_pass.update_boxes(glint.boxes)) {
                        WHALE_LOG_WARN("app", "glint surface cache rejected the lava box update");
                    }
                }
                if (glint_enabled) {
                    if (!glint.pass.update_boxes(glint.boxes)) {
                        WHALE_LOG_WARN("app", "glint probe pass rejected the lava box update");
                    }
                }
            }
            if (glint.surfaces_enabled) {
 // The pass reports the real frame size in the shared params block, mirroring
 // GlintReflections; the near-field gather itself works in card space.
                glint.surface_pass.set_viewport(device.width(), device.height());
                const f32 surface_aspect = static_cast<f32>(device.width()) /
                                           static_cast<f32>(device.height() > 0 ? device.height() : 1);
                const rhi::Buffer* volume_block =
                    glint.pass.volume_buffer_for(frame_number % device.frames_in_flight());
                glint.surface_pass.update_frame(glint.surface_config, camera.position(), camera.view(),
                                                camera.projection(surface_aspect), frame_number,
                                                volume_block);
            }
            if (graph_dirty) {
                build_graph();
                graph_dirty = false;
            }

 // Asset residency audit, once per frame and on the CPU only: the snapshot decides what is asked
 // for, the tables answer what exists, and the policy says what a real uploader would have to do.
 // Casters are pinned so a cascade that renders every other frame cannot evict its geometry
 // between frames. Nothing uploads yet, so `missing` stays at the full count - the value of the
 // cycle is that eviction, pinning and staleness are exercised by the real frame order instead of
 // a test harness. Logged when something would have happened, never once per frame.
            {
 // M2: the steps run through the collection, in phase order, and report by name.
                const scene::SystemRunReport frame_report = frame_systems.run_frame();
                const renderer::AssetStreamFrame& stream_stats = assets.streamer().frame_stats();
 // One line on the first frame and whenever something moved; a steady state is silent.
                if (stream_stats.uploaded != 0u || stream_stats.evicted != 0u ||
                    assets.audit_frames() == 0u) {
                    WHALE_LOG_INFO("scene",
                                   "asset stream frame {}: requested={} uploaded={} failed={} evicted={} "
                                   "retired={} resident_bytes={}",
                                   frame_number, stream_stats.requested, stream_stats.uploaded,
                                   stream_stats.failed, stream_stats.evicted, stream_stats.retired,
                                   assets.tracker().resident_bytes());
                }
                assets.note_frame();
 // The panel's own model, so the editor panel and this log cannot disagree: one line, built
 // from the same rows a docking panel would draw.
                if (!frame_report.ok()) {
                    for (const std::string& failed : frame_report.failures) {
                        WHALE_LOG_WARN("scene", "frame step '{}' reported failure", failed);
                    }
                }
                if (assets.should_log()) {
                    const editor::InspectorPanel panel = editor::build_inspector_panel(
                        assets.inspector(), &assets.tracker(), editor::InspectorPanelConfig{});
                    WHALE_LOG_INFO("scene", "{}: {}", panel.title, panel.subtitle);
                }
            }

            profiler.begin_frame(device, frame_number);
            if (options.bench) {
                const u64 resolved = profiler.last_resolved_frame();
                if (profiler.gpu_timing() && resolved != ~0ull) {
                    bench_gpu_by_frame[resolved] = profiler.last_graph_gpu_ms();
                }
            }

 // The projection matches the target the scene actually renders into. With Rivet that
 // is the reduced internal extent; the upscale maps it back to the output extent.
            const f32 aspect = static_cast<f32>(scene_extent.width) /
                               static_cast<f32>(scene_extent.height > 0 ? scene_extent.height : 1);
            const usize frame = static_cast<usize>(device.frame_index() % device.frames_in_flight());

            ShadowCameraView shadow_view;
            shadow_view.position = camera.position();
            shadow_view.forward = camera.forward();
            shadow_view.right = camera.right();
            shadow_view.up = camera.up();
            shadow_view.tan_half_fov_y = std::tan(radians(camera.field_of_view_y_degrees()) * 0.5f);
            shadow_view.aspect = aspect;
            shadow_view.near_plane = camera.near_plane();
            shadow_view.far_plane = camera.far_plane();

            if (shadows_enabled) {
                if (!options.freeze_cascades || shadow_cascades.empty()) {
                    shadow_cascades =
                        build_shadow_cascades(shadow_view, light_travel_direction, shadow_settings);
                }
 // Shadow-map cache (lane E3). A cascade is only redrawn when its contents changed: the
 // light direction moved more than a twentieth of a degree, the snapped centre moved at
 // least half a texel, or a caster moved. The builder snaps the centre to the texel grid,
 // which is what makes "the camera drifted a little" reuse the map instead of redrawing it.
                cascade_rerender.assign(shadow_cascades.size(), true);
                if (options.cache_cascades && !options.freeze_cascades) {
                    bool casters_changed = shadow_caster_models.size() != draw_items.size();
                    shadow_caster_models.resize(draw_items.size(), Mat4::identity());
                    shadow_caster_valid.resize(draw_items.size(), 0u);
                    for (usize index = 0; index < draw_items.size(); ++index) {
                        const DrawItem& item = draw_items[index];
                        bool moved = shadow_caster_valid[index] == 0u;
                        for (u32 element = 0; element < 16 && !moved; ++element) {
                            moved = std::fabs(item.model.m[element] -
                                              shadow_caster_models[index].m[element]) > 1.0e-6f;
                        }
 // A skinned caster deforms inside its palette, so its model matrix never moves
 // even though its shadow does. The character's animation is the caster change.
                        if (item.skinned && character.ready && character.moving) {
                            moved = true;
                        }
                        if (moved) {
                            casters_changed = true;
                            shadow_caster_models[index] = item.model;
                            shadow_caster_valid[index] = 1u;
                        }
                    }
                    if (casters_changed) {
                        ++shadow_caster_version;
                    }
                    cascade_cache.begin_frame();
                    for (u32 cascade_index = 0; cascade_index < shadow_cascades.size(); ++cascade_index) {
                        renderer::cull::CascadeCacheState state;
                        state.center = shadow_cascades[cascade_index].center;
                        state.light_direction = light_travel_direction;
                        state.texel_world_size = shadow_cascades[cascade_index].texel_world_size;
                        state.caster_version = shadow_caster_version;
                        state.resolution = options.shadow_resolution;
                        cascade_rerender[cascade_index] = cascade_cache.evaluate(cascade_index, state).render;
                    }
                    static u64 cache_logged_frame = ~0ull;
                    if (rendered_frames < 6u && cache_logged_frame != frame_number) {
                        cache_logged_frame = frame_number;
                        WHALE_LOG_INFO("shadows", "cascade cache: {} rendered, {} reused of {}",
                                       cascade_cache.rendered_last_frame(), cascade_cache.reused_last_frame(),
                                       static_cast<u32>(shadow_cascades.size()));
                    }
                }
                if (lux_shadows_active && !umbra_active) {
 // Local pages share the paged vertex shader: set 0 exists but its matrix is
 // ignored. Keep it initialized because the pipeline layout still binds it.
                    const Mat4 identity = Mat4::identity();
                    frames[frame].cascade[0]->write(&identity, sizeof(Mat4));
                }
                if (umbra_active) {
 // The page vertex shader takes its matrix as a push constant, but set 0 is
 // still part of the pipeline layout. Keep the bound buffer initialized.
                    const Mat4 identity = Mat4::identity();
                    frames[frame].cascade[0]->write(&identity, sizeof(Mat4));

 // Moving objects invalidate every page their bounds touch. The camera itself
 // is handled by page-key stability: sub-page motion reuses cached pages.
                    std::vector<AABB> moving_bounds;
                    moving_bounds.reserve(draw_items.size() / 8 + 1);
                    for (usize index = 0; index < draw_items.size(); ++index) {
                        const DrawItem& item = draw_items[index];
                        bool moved = !previous_draw_valid[index];
                        if (!moved) {
                            for (u32 element = 0; element < 16; ++element) {
                                if (std::fabs(item.model.m[element] -
                                              previous_draw_models[index].m[element]) > 1.0e-6f) {
                                    moved = true;
                                    break;
                                }
                            }
                        }
                        const bool animated = item.skinned && character.ready && character.moving;
                        if ((moved || animated) && item.bounds.is_valid()) {
                            moving_bounds.push_back(item.bounds);
                        }
                        previous_draw_models[index] = item.model;
                        previous_draw_valid[index] = true;
                    }
                    const Vec3 direction = normalize(light_travel_direction);
                    const bool light_changed =
                        previous_light_valid && dot(previous_light_direction, direction) < 0.99999f;
                    previous_light_direction = direction;
                    previous_light_valid = true;

                    renderer::umbra::UmbraFrameInput umbra_input;
                    umbra_input.camera = shadow_view;
                    umbra_input.light_travel_direction = direction;
                    umbra_input.frame_index = static_cast<u64>(rendered_frames);
                    umbra_input.moving_bounds = moving_bounds;
                    umbra_input.light_changed = light_changed;
                    umbra_plan = paged_shadow.build_frame(umbra_input);
                    frames[frame].umbra.params->write(&umbra_plan.gpu, sizeof(umbra_plan.gpu));
                    frames[frame].umbra.page_table->write(&umbra_plan.table, sizeof(umbra_plan.table));

                    const u64 report_interval = 120;
                    if (rendered_frames == 0 ||
                        static_cast<u64>(rendered_frames) - umbra_reported_frame >= report_interval) {
                        umbra_reported_frame = static_cast<u64>(rendered_frames);
                        f64 umbra_gpu_ms = -1.0;
                        for (const renderer::Profiler::PassSummary& pass : profiler.summaries()) {
                            if (pass.name == "umbra.render") {
                                umbra_gpu_ms = pass.gpu_p50;
                                break;
                            }
                        }
                        char gpu_text[48]{};
                        if (umbra_gpu_ms >= 0.0) {
                            std::snprintf(gpu_text, sizeof(gpu_text), "%.3f ms", umbra_gpu_ms);
                        } else {
                            std::snprintf(gpu_text, sizeof(gpu_text), "n/a (timestamps)");
                        }
                        WHALE_LOG_INFO("umbra",
                                       "pages resident {}/{} requested {} dirty {} hit {:.2f}% "
                                       "invalidations {} evictions {} freed {} memory {:.1f} MiB gpu {}",
                                       umbra_plan.stats.resident_pages, umbra_config.physical_pages,
                                       umbra_plan.stats.requested_pages, umbra_plan.stats.rendered,
                                       umbra_plan.stats.hit_rate * 100.0f, umbra_plan.stats.invalidations,
                                       umbra_plan.stats.evictions, umbra_plan.stats.freed,
                                       static_cast<double>(umbra_plan.stats.atlas_bytes) / (1024.0 * 1024.0),
                                       gpu_text);
                    }
                } else {
                    const renderer::ShadowUniforms shadow_data = renderer::build_shadow_uniforms(
                        shadow_cascades, shadow_settings, light_travel_direction);
                    frames[frame].shadow->write(&shadow_data, sizeof(shadow_data));
                    for (u32 cascade = 0; cascade < shadow_cascades.size(); ++cascade) {
                        frames[frame].cascade[cascade]->write(&shadow_cascades[cascade].view_proj,
                                                              sizeof(Mat4));
                    }
                    if (rendered_frames == 0) {
                        WHALE_LOG_INFO("app", "shadows: {} cascade(s) at {}^2", shadow_cascades.size(),
                                       shadow_settings.resolution);
                    }
                }
            } else {
                renderer::ShadowUniforms shadow_data{};
                shadow_data.params = {0.0f, shadow_settings.normal_bias, shadow_settings.constant_bias,
                                      static_cast<f32>(shadow_settings.resolution)};
                frames[frame].shadow->write(&shadow_data, sizeof(shadow_data));
            }

            CameraUniforms camera_data{};
            const Mat4 view = camera.view();
            const Mat4 projection_unjittered = camera.projection(aspect);
            Mat4 projection = projection_unjittered;
            if (rivet_enabled) {
 // Rivet uses a 16-frame Halton(2,3) sequence at the internal resolution. The
 // offsets are sub-pixel in the reduced image, which is what lets history
 // accumulate a super-resolved result at output resolution.
                const whale::Vec2 jitter = renderer::rivet::jitter_offset(jitter_index, 16u);
                ++jitter_index;
                projection.m[12] += 2.0f * jitter.x / static_cast<f32>(scene_extent.width);
                projection.m[13] += 2.0f * jitter.y / static_cast<f32>(scene_extent.height);
            } else if (taa_settings.enabled) {
 // Halton(2,3), 8 samples: rasterisation only. Reconstruction and velocity use
 // the unjittered matrix, so history never inherits the jitter.
                const f32 jx = halton((jitter_index % 8u) + 1u, 2u) - 0.5f;
                const f32 jy = halton((jitter_index % 8u) + 1u, 3u) - 0.5f;
                ++jitter_index;
                projection.m[12] += 2.0f * jx / static_cast<f32>(device.width());
                projection.m[13] += 2.0f * jy / static_cast<f32>(device.height());
            }
            camera_data.view = view;
            camera_data.projection = projection;
            camera_data.view_projection = projection * view;
            camera_data.prev_view_projection = previous_view_projection;
            camera_data.view_projection_unjittered = projection_unjittered * view;
            camera_data.position_exposure = Vec4(camera.position(), exposure);
            previous_view_projection = camera_data.view_projection_unjittered;

 // R4 CPU culling state for the decal pass; the graph callback reads this per frame.
            decal_state.camera_position = camera.position();
            decal_state.frustum = Frustum::from_view_projection(camera_data.view_projection_unjittered);

            ViewParams view_data{};
            view_data.inv_view_projection = camera_data.view_projection_unjittered.inverse();
            view_data.debug_flags = Vec4(static_cast<f32>(debug_view), ibl_enabled ? 1.0f : 0.0f, 1.0f,
                                         toon_ramp_enabled ? 1.0f : 0.0f);
            view_data.sky_params =
                Vec4(options.sky_intensity, sun.direction.x, sun.direction.y, sun.direction.z);
            view_data.sun_color = Vec4(sun.sky_illuminance(), 1.0f);

 // AmbientVolume preparation depends on the camera (distance sort + cull fade), so it
 // runs every frame before the recorded graph executes. With no volumes this clears
 // the frame and leaves the enabled=0 header already bound.
            renderer::AmbientVolumeFrame ambient_frame;
            renderer::prepare_ambient_volumes(ambient_volume_file.volumes, camera.position(),
                                              ambient_volume_field.grid_resolution(),
                                              ambient_volume_field.max_per_voxel(), ambient_frame);
            (void)ambient_volume_field.upload(static_cast<u32>(frame), ambient_frame);

            frames[frame].camera->write(&camera_data, sizeof(camera_data));
            frames[frame].lights->write(&light_data, sizeof(light_data));
            frames[frame].view->write(&view_data, sizeof(view_data));

            if (lux_enabled && lux.ready) {
 // Animation is frame-indexed so deterministic captures are reproducible.
                update_lux_lights(static_cast<f32>(rendered_frames) / 60.0f);
                update_lux_shadows(frame, static_cast<u64>(rendered_frames));
                renderer::lux::FrameParams lux_params{};
                lux_params.inv_view_projection = camera_data.view_projection_unjittered.inverse();
                lux_params.view = camera.view();
                lux_params.inv_view = camera.view().inverse();
                lux_params.camera_position =
                    Vec4(camera.position(), lux_shadows_active ? 2.0f : (shadows_enabled ? 1.0f : 0.0f));
                lux_params.grid =
                    Vec4(static_cast<f32>(lux.grid.tiles_x), static_cast<f32>(lux.grid.tiles_y),
                         static_cast<f32>(lux.grid.slices), static_cast<f32>(light_field.view_lights.size()));
                lux_params.viewport =
                    Vec4(static_cast<f32>(device.width()), static_cast<f32>(device.height()),
                         lux.mapping.scale, lux.mapping.bias);
                lux_params.sampling =
                    Vec4(static_cast<f32>(light_field.view_lights.size()),
                         static_cast<f32>(lux_budget.lights_per_pixel),
                         static_cast<f32>(renderer::lux::kDefaultSeed), static_cast<f32>(frame_number));
                lux_params.tuning =
                    Vec4(renderer::lux::kDefaultFireflyClamp, renderer::lux::kDefaultHistoryAlpha,
                         options.lux_debug ? 1.0f : 0.0f, lux.history_valid[frame] ? 1.0f : 0.0f);
                lux_params.resolution =
                    Vec4(static_cast<f32>(device.width()), static_cast<f32>(device.height()),
                         device.width() != 0 ? 1.0f / static_cast<f32>(device.width()) : 0.0f,
                         device.height() != 0 ? 1.0f / static_cast<f32>(device.height()) : 0.0f);
                if (!lux.pass.update_frame(static_cast<u32>(frame), lux_params)) {
                    WHALE_LOG_WARN("app", "Lux frame uniform upload failed");
                }
            }

            if (options.ember && ember_pass.valid()) {
 // The latched lighting sets are per frame slot, so the index comes from the device.
                const usize lighting_frame =
                    static_cast<usize>(device.frame_index() % device.frames_in_flight());
                const pbr_sample::EmberFrameInputs ember_inputs{
                    options,
                    delta_time,
                    sun.direction,
                    sun.direct_intensity,
                    exposure,
                    sun.color,
                    ibl_set.get(),
                    (umbra_active ? frames[lighting_frame].umbra.set : frames[lighting_frame].shadow_set).get(),
                    umbra_active,
                    shadows_enabled,
                    ibl_enabled};
                pbr_sample::update_ember_frame(device, camera, projection_unjittered, ember_inputs,
                                               ember_pass);
            }

            if (fog_pass.valid()) {
                renderer::FogFrameParams fog_frame;
                fog_frame.camera_position = camera.position();
                const f32 tan_half_fov = std::tan(radians(camera.field_of_view_y_degrees()) * 0.5f);
                fog_frame.camera_forward = camera.forward();
                fog_frame.camera_right = camera.right() * (tan_half_fov * aspect);
                fog_frame.camera_up = camera.up() * tan_half_fov;
                fog_frame.near_plane = camera.near_plane();
                fog_frame.far_plane = camera.far_plane();
                fog_frame.sun = sun;
                fog_frame.fog.density = options.fog_density;
                fog_frame.fog.height_m = options.fog_height;
                fog_frame.fog.max_distance_m = options.fog_distance;
                fog_frame.fog.anisotropy = options.fog_anisotropy;
                fog_frame.fog.start_m = std::max(0.1f, camera.near_plane());
                fog_frame.grid = fog_grid;
                fog_frame.volumetric = options.volumetric_fog;
                fog_frame.time = static_cast<f32>(rendered_frames) * delta_time;
                renderer::local_fog::ViewCamera local_fog_camera;
                renderer::local_fog::View* local_fog_target = nullptr;
                if (options.local_fog) {
                    local_fog_camera.position = camera.position();
                    local_fog_camera.forward = camera.forward();
                    local_fog_camera.right = fog_frame.camera_right;
                    local_fog_camera.up = fog_frame.camera_up;
                    local_fog_camera.near_plane = camera.near_plane();
                    const u32 local_fog_count = update_local_fog_view(
                        local_fog_volumes.data(), local_fog_volumes.size(), local_fog_camera, fog_grid.width,
                        fog_grid.height, local_fog_view);
                    if (lfv_splat_active) {
 // The full-resolution splat target already carries these volumes into
 // post.tonemap. Feeding the froxel injection too would double-count.
                        local_fog_target = nullptr;
                    } else if (local_fog_count != 0u) {
                        local_fog_target = &local_fog_view;
                    } else {
                        WHALE_LOG_WARN("app", "local fog volumes produced no records this frame");
                    }
                }
                fog_pass.update(device, static_cast<u32>(frame), fog_frame, local_fog_target);
            }

            if (cloud_pass.valid()) {
 // Same camera-basis and time contract as the fog frame; cloud options are read
 // live so quality changes do not require recreating the pass. The scene's point
 // lights feed CLOUD_SAMPLE_LOCAL_LIGHTS when --cloud-local-lights is on.
                const std::span<const GpuLight> scene_lights{light_data.lights, 8u};
                const renderer::CloudFrameParams cloud_frame =
                    make_cloud_frame(camera, sun, options, clouds,
                                     static_cast<f32>(rendered_frames) * delta_time, aspect, scene_lights);
                cloud_pass.update(device, static_cast<u32>(frame), cloud_frame);
            }

            if (cloud_shadows.active) {
 // Same layer/time contract as the view trace; the light-space frame is anchored
 // on the planet surface under the camera (VolumetricCloudRendering.cpp:1702-1778).
                const renderer::CloudShadowPassParams shadow_params = make_cloud_shadow_frame(
                    camera, sun, options, cloud_shadows, static_cast<f32>(rendered_frames) * delta_time);
                cloud_shadows.pass.update(device, static_cast<u32>(frame), shadow_params);
                if (cloud_shadows.filter_ready && shadow_params.frame.valid) {
 // The temporal stage reprojects the previous frame's map; the frame stored
 // here becomes the previous one on the next call.
                    const renderer::CloudShadowFilterParams filter_params =
                        make_cloud_shadow_filter_params(cloud_shadows, shadow_params.frame);
                    cloud_shadows.filter.update(static_cast<u32>(frame), filter_params);
                }
            }

            if (cloud_sky_ao.active) {
 // Same shell/time contract again, but anchored on the ground under the camera:
 // the trace direction points at the planet centre, not at the sun
 // (VolumetricCloudRendering.cpp:1805-1854). SkyAO runs even in deferred mode
 // when the feature is requested; only the *graph passes* are gated on the
 // forward sky being the visible consumer. The consumer block is always written
 // so the sky pass cannot read a stale frame after a toggle.
                const renderer::CloudShadowPassParams sky_ao_params = make_cloud_sky_ao_frame(
                    camera, options, cloud_sky_ao, static_cast<f32>(rendered_frames) * delta_time);
                cloud_sky_ao.trace.update(device, static_cast<u32>(frame), sky_ao_params);
                update_cloud_sky_ao(sky, cloud_sky_ao, sky_ao_params.frame, static_cast<u32>(frame));
            }

            pbr_sample::update_ghost_sweep(ghost, rendered_frames, draw_items);
            pbr_sample::update_strata_hzb_demo(strata_demo, rendered_frames, device, draw_items);

            graph->set_backbuffer(device.backbuffer());
 // The screen-space passes write their camera matrices per frame; the graph itself is
 // only rebuilt on resize or a toggle.
            renderer::ScreenSpaceView frame_screen_view;
            frame_screen_view.view = camera.view();
            frame_screen_view.projection = camera.projection(aspect);
            frame_screen_view.near_plane = camera.near_plane();
            frame_screen_view.far_plane = camera.far_plane();
            frame_screen_view.width = scene_extent.width;
            frame_screen_view.height = scene_extent.height;
            ssao_pass.set_view(frame_screen_view);
            ssr_pass.set_view(frame_screen_view);
            ssr_readback_view = frame_screen_view;
            screen_space_composite.set_view(frame_screen_view);

 // Rivet camera data and history reset detection. The previous view-projection is the
 // unjittered matrix written last frame, and the guard discards history on camera
 // cuts and resolution changes.
            if (rivet_enabled) {
                if (rivet_history_guard.update(camera.position(), view, scene_extent.width,
                                               scene_extent.height)) {
                    rivet_pass.request_reset();
                    jitter_index = 0;
                }
                rivet_pass.set_frame(camera_data.view_projection_unjittered.inverse(),
                                     camera_data.prev_view_projection, camera.near_plane(),
                                     camera.far_plane(),
                                     std::tan(radians(camera.field_of_view_y_degrees()) * 0.5f));
            }

            refresh_tonemap_post();
            tonemap_params.grain_seed = static_cast<u32>(frame_number);
            auto_exposure.set_delta_time(delta_time);
            if (glint_enabled && glint.pass.valid()) {
                glint.sun.direction = sun.direction;
                glint.sun.color = sun.color * sun.direct_intensity;
                glint.sun.ambient = sun.sky_illuminance() * 0.25f;
                glint.pass.update_frame(glint.volume, glint.sun, device.frame_index(), camera.position());
            }
            if (!vtex.surfaces.empty()) {
 // Read each surface's two-frame-old feedback ring, schedule
 // uploads, and stage/copy them before the graph samples the
 // page table.
                const usize vtex_slot = static_cast<usize>(frame_number % device.frames_in_flight());
                for (auto& surface : vtex.surfaces) {
                    surface->runtime.begin_frame(frame_number, graph->texture(vtex.depth_handle),
                                                 frames[vtex_slot].view.get());
                    surface->runtime.record_uploads(device.command_list(), frame_number);
                    surface->runtime.log_stats(frame_number, rendered_frames < 3);
                }
            }
            const bool glint_async =
                async_compute_enabled && glint_enabled && glint.pass.valid() && glint.pass.enabled();
            if (glint_async) {
 // Record the probe passes on the async queue. The atlases are owned by the graphics
 // family between frames, so the compute list acquires them first and releases them
 // back at the end; Device::submit_compute() orders the submission and end_frame()
 // makes graphics wait on the compute semaphore before the sampling stages.
                rhi::CommandList& compute_commands = device.compute_command_list();
                compute_commands.acquire_texture(*glint.pass.irradiance_atlas(),
                                                 device.graphics_queue_family(), rhi::TextureLayout::General);
                compute_commands.acquire_texture(*glint.pass.depth_atlas(), device.graphics_queue_family(),
                                                 rhi::TextureLayout::General);
                glint.pass.record_probe_passes(compute_commands);
                compute_commands.release_texture(*glint.pass.irradiance_atlas(),
                                                 device.graphics_queue_family());
                compute_commands.release_texture(*glint.pass.depth_atlas(), device.graphics_queue_family());
                if (!device.submit_compute()) {
                    WHALE_LOG_WARN("app", "the async Glint probe submission was not recorded");
                }
            }
            if (glint_async) {
 // Take ownership back on the graphics queue before the graph samples the atlases.
                rhi::CommandList& graphics_commands = device.command_list();
                graphics_commands.acquire_texture(*glint.pass.irradiance_atlas(),
                                                  device.compute_queue_family(),
                                                  rhi::TextureLayout::ShaderRead);
                graphics_commands.acquire_texture(*glint.pass.depth_atlas(), device.compute_queue_family(),
                                                  rhi::TextureLayout::ShaderRead);
            }
            scene_renderer.execute(device.command_list());
            if (glint_async) {
 // Hand the atlases back to the async family for the next frame's update. The
 // release is recorded after every reader in this submission.
                rhi::CommandList& graphics_commands = device.command_list();
                graphics_commands.release_texture(*glint.pass.irradiance_atlas(),
                                                  device.compute_queue_family());
                graphics_commands.release_texture(*glint.pass.depth_atlas(), device.compute_queue_family());
            }
            if (lux_enabled && lux.ready) {
                lux.history_valid[frame] = true;
            }
            profiler.end_frame();
            if (options.ember && ember_pass.valid() && rendered_frames % 120 == 0) {
                pbr_sample::log_ember_stats(camera, projection_unjittered, ember_pass, rendered_frames);
            }
            if (options.exposure_readback && auto_exposure.automatic()) {
                if (device.frame_index() >= 2 && rendered_frames > 0 && rendered_frames % 30 == 0) {
                    f32 adapted = 0.0f;
                    f32 average_log = 0.0f;
                    if (auto_exposure.read_debug(static_cast<u32>(device.frame_index()), adapted,
                                                 average_log)) {
                        WHALE_LOG_INFO("app", "exposure {:.4f} (avg log2 luma {:.3f})", adapted, average_log);
                    }
                }
                (void)auto_exposure.capture(device, static_cast<u32>(device.frame_index()));
            }
            const bool wants_capture =
                !options.dump_frame.empty() || !options.golden_reference.empty() || options.update_golden;
            if (wants_capture && options.frames != 0 && rendered_frames + 1 >= options.frames) {
                const u64 size = static_cast<u64>(device.width()) * device.height() * 4;
                capture_buffer = device.create_buffer(nullptr, size, rhi::BufferUsage::Staging);
                capture_recorded =
                    capture_buffer != nullptr &&
                    device.capture_texture(offscreen_target ? *offscreen_target : device.backbuffer(),
 *capture_buffer);
                WHALE_LOG_INFO("app", "capture staged: {}", capture_recorded);
            }
 // Capture the frame that this submission recorded; end_frame() advances the
 // counter, so reading it afterwards selects the next slot.
            const u64 recorded_frame = device.frame_index();
            device.end_frame();

 // Optional production SSR readback. It copies the exact GBuffer inputs and trace/
 // temporal/resolve outputs the rendered frame used, then lets the unit test replay the
 // CPU oracles. It never adds a graph pass. The default records the final frame into
 // the given directory; --ssr-readback-frames N > 1 records the trailing N frames into
 // frame_<index>/ subdirectories plus a multiframe.txt index.
            const u32 readback_frame_count = std::min(options.ssr_readback_frames, options.frames);
            const u64 first_readback_ordinal = static_cast<u64>(options.frames + 1u - readback_frame_count);
            if (!options.ssr_readback_dir.empty() && options.frames != 0 &&
                static_cast<u64>(rendered_frames) + 1u >= first_readback_ordinal) {
                device.wait_idle();
                if (!ssr_pass.valid() || graph == nullptr) {
                    WHALE_LOG_ERROR("app", "SSR readback requested but the SSR pass or graph is unavailable");
                } else {
                    SsrReadbackFrame readback;
                    readback.scene = graph->texture(ssr_readback_scene);
                    readback.depth = graph->texture(ssr_readback_depth);
                    readback.normals = graph->texture(ssr_readback_normals);
                    readback.material = graph->texture(ssr_readback_material);
                    readback.velocity = graph->texture(ssr_readback_velocity);
                    readback.trace = ssr_pass.trace_texture();
                    readback.classification = ssr_pass.classification_texture();
                    readback.resolve_input = ssr_pass.resolve_input_texture();
                    readback.history_read = ssr_pass.history_texture(ssr_pass.last_history_read_slot());
                    readback.history_write = ssr_pass.history_texture(ssr_pass.last_history_write_slot());
                    readback.reflection = graph->texture(ssr_readback_reflection);
                    readback.frame_index = recorded_frame;
                    readback.history_read_slot = ssr_pass.last_history_read_slot();
                    readback.history_write_slot = ssr_pass.last_history_write_slot();
                    readback.trace_jitter = ssr_pass.last_trace_jitter();
                    readback.temporal = ssr_settings.temporal.enabled &&
                                        ssr_readback_velocity != renderer::FrameGraph::kInvalid;
                    readback.frame_reset = ssr_pass.last_frame_reset();
                    readback.has_normals = ssr_readback_normals != renderer::FrameGraph::kInvalid;
                    readback.has_material = ssr_readback_material != renderer::FrameGraph::kInvalid;
                    readback.normals_encoded = false;
                    if (strata_hzb_enabled && options.ssr_hiz) {
                        readback.hzb = strata_hzb_pass.buffer_for_frame(recorded_frame);
                        readback.hzb_layout = ssr_readback_hzb_layout;
                        readback.hzb_slot =
                            static_cast<u32>(recorded_frame % std::max(strata_hzb_pass.slot_count(), 1u));
                        readback.hzb_slot_count = strata_hzb_pass.slot_count();
                        readback.hzb_build_ready = ssr_hzb_frame_ready;
                        readback.hzb_trace_active = ssr_pass.last_trace_hzb_active();
                    }
                    std::filesystem::path readback_directory = options.ssr_readback_dir;
                    std::string readback_subdirectory;
                    if (readback_frame_count > 1u) {
                        readback_subdirectory = "frame_" + std::to_string(recorded_frame);
                        readback_directory /= readback_subdirectory;
                    }
                    if (!capture_ssr_readback(device, readback_directory, ssr_settings, ssr_readback_view,
                                              readback)) {
                        WHALE_LOG_ERROR("app", "SSR readback failed");
                    } else if (readback_frame_count > 1u) {
                        ssr_readback_entries.push_back(
                            SsrReadbackFrameEntry{recorded_frame, readback_subdirectory});
                        if (!write_ssr_readback_index(options.ssr_readback_dir, ssr_readback_entries)) {
                            WHALE_LOG_ERROR("app", "SSR readback: multiframe index write failed");
                        }
                    }
                }
            }

 // One-shot GPU visibility readback for the software-raster evidence. It submits and
 // waits, so it runs only on the final requested frame.
            if (strata_sw_ready && options.frames != 0u && rendered_frames + 1u >= options.frames) {
                device.wait_idle();
                renderer::strata::StrataSwImage gpu_image;
                if (strata_sw_pass.readback(recorded_frame, gpu_image) && gpu_image.valid()) {
                    WHALE_LOG_INFO("strata",
                                   "software raster GPU readback: {} triangles, {} fragments, {} "
                                   "covered, {} subpixel, {} alpha-cut, {} cluster slots",
                                   gpu_image.stats.triangles, gpu_image.stats.fragments,
                                   gpu_image.stats.covered, gpu_image.stats.subpixel,
                                   gpu_image.stats.alpha_discarded, strata_sw_pass.slot_count());
                }
            }

 // One-shot cut census for the HZB lane evidence. Readback submits and waits, so it
 // runs after end_frame() and only once per process.
            if (!strata_cullers.empty() && rendered_frames == options.strata_census_frame) {
                u32 main_total = 0;
                u32 rejected_total = 0;
                u32 repaired_total = 0;
                u32 cluster_total = 0;
                u32 page_virtual = 0;
                u32 page_resident = 0;
                u32 page_root = 0;
                u32 page_slots = 0;
                u32 page_in = 0;
                u32 page_out = 0;
                u32 page_evicted = 0;
                u32 page_fallback = 0;
                u32 page_unmapped = 0;
                u64 page_bytes = 0;
                u64 page_budget = 0;
                u64 page_geometry_bytes = 0;
                u32 page_clusters = 0;
                u32 page_geometry_cullers = 0;
                for (const auto& culler : strata_cullers) {
                    std::vector<u32> visible(culler->capacity());
                    std::vector<u32> repair_visible(culler->capacity());
                    std::vector<u32> rejected_list(culler->capacity());
                    std::vector<u32> args(culler->capacity() * 5u);
                    u32 count = 0;
                    u32 rejected = 0;
                    u32 repaired = 0;
                    if (culler->readback(count, visible, args)) {
                        main_total += count;
                    }
                    if (culler->readback_repair(rejected, repaired, repair_visible, rejected_list)) {
                        rejected_total += rejected;
                        if (strata_repair_enabled) {
                            repaired_total += repaired;
                        }
                    }
                    cluster_total += culler->cluster_count();
                    if (culler->pages_enabled()) {
                        const auto& stats = culler->page_stats();
                        page_virtual += stats.virtual_pages;
                        page_resident += stats.resident_pages;
                        page_root += stats.root_pages;
                        page_slots += stats.physical_slots;
                        page_in += stats.stream_in;
                        page_out += stats.stream_out;
                        page_evicted += stats.evictions;
                        page_fallback += stats.fallback_clusters;
                        page_unmapped += stats.unmapped_clusters;
                        page_bytes += stats.resident_bytes;
                        page_budget += stats.budget_bytes;
                        page_clusters += culler->cluster_count();
                        if (culler->geometry_pages_enabled()) {
                            ++page_geometry_cullers;
                            page_geometry_bytes +=
                                static_cast<u64>(stats.resident_pages) * stats.geometry_stride;
                        }
                    }
                }
                const u32 final_visible = main_total + repaired_total;
                WHALE_LOG_INFO("strata",
                               "cut census: pre-repair rejected {}, repaired {}, final visible {} "
                               "of {} (pyramid {}, occlusion {}, mip 0 {}, repair {})",
                               rejected_total, repaired_total, final_visible, cluster_total,
                               strata_hzb_enabled ? "on" : "off", strata_hzb_occlusion ? "on" : "off",
                               options.strata_hzb_half ? "half" : "full",
                               strata_repair_enabled ? "on" : "off");
                if (options.strata_pages) {
                    const f64 hit_rate = page_clusters == 0u
                                             ? 0.0
                                             : static_cast<f64>(page_clusters - page_fallback) /
                                                   static_cast<f64>(page_clusters);
                    WHALE_LOG_INFO("strata",
                                   "page census: virtual {}, resident {}, root {}, slots {} "
                                   "bytes {}/{} stream-in {}, stream-out {}, evicted {}, "
                                   "fallback clusters {}, unmapped {}, geometry tiers {}, "
                                   "resident geometry bytes {}, cluster page hits {:.4f}",
                                   page_virtual, page_resident, page_root, page_slots, page_bytes,
                                   page_budget, page_in, page_out, page_evicted, page_fallback, page_unmapped,
                                   page_geometry_cullers, page_geometry_bytes, hit_rate);
                }
                if (!options.strata_census_csv.empty()) {
                    std::ofstream csv(options.strata_census_csv, std::ios::out | std::ios::trunc);
                    if (csv) {
                        csv << "frame,scene,pyramid,occlusion,mip0,repair,clusters,"
                               "pre_repair_rejected,repaired,final_visible\n";
                        csv << rendered_frames << ',' << (courtyard_scene ? "courtyard" : "pbr") << ','
                            << (strata_hzb_enabled ? "on" : "off") << ','
                            << (strata_hzb_occlusion ? "on" : "off") << ','
                            << (options.strata_hzb_half ? "half" : "full") << ','
                            << (strata_repair_enabled ? "on" : "off") << ',' << cluster_total << ','
                            << rejected_total << ',' << repaired_total << ',' << final_visible << '\n';
                        WHALE_LOG_INFO("strata", "cut census CSV written to {}", options.strata_census_csv);
                    } else {
                        WHALE_LOG_WARN("strata", "could not write the cut census CSV '{}'",
                                       options.strata_census_csv);
                    }
                }
            }

 // Lane C.6: poll the cut's page requests and hand the merged list to the streamer. The
 // readback submits and waits, so it runs every `interval` frames; between polls the
 // request buffer keeps accumulating misses, which is what a streaming system wants.
            if (options.strata_page_requests && !strata_cullers.empty() &&
                rendered_frames % std::max(options.strata_page_request_interval, 1u) == 0u) {
                std::vector<u32> requests(renderer::strata::kStrataMaxPageRequests, 0u);
                u32 total = 0u;
                for (const auto& culler : strata_cullers) {
                    if (!culler->page_requests_enabled()) {
                        continue;
                    }
                    total += culler->readback_page_requests(requests);
                }
                if (total != 0u && rendered_frames >= options.strata_page_request_interval) {
                    WHALE_LOG_INFO("strata", "page requests frame {}: {} page(s), first {}", rendered_frames,
                                   total, requests[0]);
                }
            }

            if (options.strata_pages_debug && !strata_cullers.empty() && rendered_frames % 30u == 0u) {
                u32 resident = 0;
                u32 virtual_pages = 0;
                u32 slots = 0;
                u32 fallback = 0;
                u64 bytes = 0;
                for (const auto& culler : strata_cullers) {
                    if (!culler->pages_enabled()) {
                        continue;
                    }
                    const auto& stats = culler->page_stats();
                    resident += stats.resident_pages;
                    virtual_pages += stats.virtual_pages;
                    slots += stats.physical_slots;
                    fallback += stats.fallback_clusters;
                    bytes += stats.resident_bytes;
                }
                WHALE_LOG_INFO("strata",
                               "page debug frame {}: resident {}/{} in {} slots, {} bytes, "
                               "{} fallback clusters",
                               rendered_frames, resident, virtual_pages, slots, bytes, fallback);
            }

            const auto frame_end = std::chrono::steady_clock::now();
            const u32 ordinal = rendered_frames;
            ++rendered_frames;

            if (options.bench && !bench_first_frame_recorded) {
                bench_first_frame_recorded = true;
                bench_report.first_frame_ms =
                    std::chrono::duration<f64, std::milli>(frame_end - process_start).count();
                bench_report.load_ms = bench_report.first_frame_ms;
                WHALE_LOG_INFO("bench", "first frame after {:.2f} ms (load proxy)",
                               bench_report.first_frame_ms);
            }

            if (options.bench && ordinal >= bench_warmup && ordinal < bench_warmup + bench_measured) {
                const profiling::FrameCounters counters = profiling::snapshot_counters();
                profiling::FrameSample sample;
                sample.frame = frame_number;
                sample.cpu_ms = std::chrono::duration<f64, std::milli>(frame_end - frame_start).count();
                sample.sim_ms = std::chrono::duration<f64, std::milli>(sim_end - sim_start).count();
                sample.render_ms = std::max(0.0, sample.cpu_ms - sample.sim_ms);
                sample.draws = counters.draws;
                sample.instances = counters.instances;
                sample.triangles = counters.triangles;
                sample.vram_mb = static_cast<f64>(counters.tracked_bytes) / (1024.0 * 1024.0);
                sample.pso_creates = counters.pipes_created;
                sample.pso_compile_ms = counters.pipe_compile_ms;
                const auto gpu = bench_gpu_by_frame.find(sample.frame);
                if (gpu != bench_gpu_by_frame.end()) {
                    sample.gpu_ms = gpu->second;
                    sample.gpu_valid = profiler.gpu_timing() && sample.gpu_ms > 0.0;
                }
                bench_report.vram_peak_mb = std::max(bench_report.vram_peak_mb, sample.vram_mb);
                bench_report.vram_steady_mb = sample.vram_mb;
                bench_report.pso_creates += sample.pso_creates;
                bench_report.pso_compile_ms += sample.pso_compile_ms;
                bench_report.pso_compile_max_ms =
                    std::max(bench_report.pso_compile_max_ms, counters.pipe_compile_max_ms);
                if (sample.pso_creates > 0) {
                    ++bench_report.pso_hitch_frames;
                }
                bench_report.frames.push_back(sample);
            }
        }

        if (options.bench) {
            if (rendered_frames >= bench_total) {
                break;
            }
        } else if (options.frames != 0 && rendered_frames >= options.frames) {
            break;
        }
    }

    device.wait_idle();
    if (cooked_uploader) {
        cooked_uploader->retire_all();
    }
    cooked_content.close();
    const f64 elapsed = std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
    WHALE_LOG_INFO("app", "rendered {} frames in {:.2f}s", rendered_frames, elapsed);
    if (cloth.frames > 0) {
        WHALE_LOG_INFO(
            "cloth",
            "{} simulated frames, {:.3f} ms/frame, max stretch {:.4f}, max speed {:.3f} m/s, resets {}",
            cloth.frames, cloth.total_ms / static_cast<f64>(cloth.frames),
            static_cast<f64>(cloth.max_stretch), static_cast<f64>(cloth.max_speed), cloth.resets);
    }
    if (skin_upload_frames > 0) {
        const f64 frames = static_cast<f64>(skin_upload_frames);
        if (character.gpu_skin_active) {
            WHALE_LOG_INFO("skin",
                           "{} frames, gpu-skin: palette upload {:.4f} ms/frame ({} slot(s)), "
                           "CPU fallback skinning {:.4f} ms/frame ({})",
                           skin_upload_frames, skin_cache_upload_ms / frames,
                           character.skin_cache.instance_capacity(), skin_cpu_fallback_ms / frames,
                           character.skin_cache.uses_cpu_fallback() ? "active" : "not used");
        } else {
            WHALE_LOG_INFO("skin",
                           "{} frames, palette path: palette upload {:.4f} ms/frame over {} material(s); "
                           "the vertex shader evaluates the palette once per draw",
                           skin_upload_frames, skin_legacy_upload_ms / frames, character.materials.size());
        }
    }

    int exit_code = 0;
    const bool wants_capture =
        !options.dump_frame.empty() || !options.golden_reference.empty() || options.update_golden;

    int bench_exit = 0;
    if (options.bench) {
        pbr_sample::BenchInputs bench_inputs{options,   device,     profiler,
                                            bench_report, bench_gpu_by_frame, bench_measured};
        bench_exit = pbr_sample::finalize_bench(bench_inputs);
    }

    if (wants_capture) {
        pbr_sample::CaptureInputs capture_inputs{options,
                                                device,
                                                capture_buffer.get(),
                                                offscreen_target.get(),
                                                capture_recorded,
                                                color_chart_scene,
                                                ghost_object,
                                                camera.view_projection(static_cast<f32>(device.width()) /
                                                                       static_cast<f32>(
                                                                           std::max(1u, device.height()))),
                                                exposure,
                                                tonemap_operator};
        exit_code = pbr_sample::capture_frame(capture_inputs);
    }

    scene_renderer.reset();
    graph = nullptr;
    offscreen_target.reset();
    capture_buffer.reset();
    tonemap = renderer::TonemapPass{};
    lfv_splat.destroy();
    bloom = renderer::BloomPass{};
    auto_exposure.destroy();
    taa.destroy();
    rivet_pass.destroy();
    ssao_pass.destroy();
    ssr_pass.destroy();
    screen_space_composite.destroy();
    motion_blur_pass.destroy();
    dof_pass.destroy();
    grading_pass.destroy();
    sky.destroy();
    fog_pass.destroy();
    cloud_pass.destroy();
    cloud_noise.destroy();
    outline_pass.destroy();
    outline_mask_pass.destroy();
    shadow_debug_pipeline.reset();
    for (auto& pipeline : deferred.opaque) {
        pipeline.reset();
    }
    for (auto& pipeline : deferred.page) {
        pipeline.reset();
    }
    for (auto& pipeline : deferred.page_skinned) {
        pipeline.reset();
    }
    for (auto& pipeline : deferred.page_alpha) {
        pipeline.reset();
    }
    for (auto& pipeline : deferred.page_skinned_alpha) {
        pipeline.reset();
    }
    for (auto& pipeline : deferred.page_vtex) {
        pipeline.reset();
    }
    for (auto& pipeline : deferred.page_skinned_vtex) {
        pipeline.reset();
    }
    for (auto& pipeline : transparent_page_pipeline) {
        pipeline.reset();
    }
    for (auto& pipeline : deferred.page_prev_palette) {
        pipeline.reset();
    }
    for (auto& pipeline : deferred.page_bindless) {
        pipeline.reset();
    }
    for (auto& pipeline : deferred.vtex) {
        pipeline.reset();
    }
    for (auto& pipeline : deferred.bindless) {
        pipeline.reset();
    }
    for (auto& pipeline : deferred.bindless_vtex) {
        pipeline.reset();
    }
    for (auto& pipeline : deferred.batch) {
        pipeline.reset();
    }
 // The per-cascade shadow cullers own buffers and descriptor sets, so they have to go before the
 // device does; leaving them to scope exit leaks 108 objects and faults on teardown.
    shadow_cullers.clear();
    for (auto& pipeline : deferred.skin_cache) {
        pipeline.reset();
    }
    for (auto& pipeline : deferred.alpha) {
        pipeline.reset();
    }
    for (auto& pipeline : deferred.alpha_skinned) {
        pipeline.reset();
    }
    deferred.lighting.destroy();
 // The atlas texture is referenced by the Lux descriptor sets, so the lane releases the sets
 // first, while the device is still alive.
    lux.destroy();
    glint.pass.destroy();
    glint.reflections_pass.destroy();
    glint.surface_pass.destroy();
    decal_pass.destroy();
    decal_normal_texture.reset();
    decal_albedo_texture.reset();
    shadow_pipelines.clear();
    umbra_shadow_pipelines.clear();
    skin_shaders.clear();
    skin_umbra_shaders.clear();
    character.skin_cache.destroy();
    cloth.solver.destroy();
    vtex_shaders.clear();
    vtex_umbra_shaders.clear();
    vtex.surfaces.clear();
    vtex_layout.reset();
    shaders.clear();
    umbra_shaders.clear();
    bindless_shaders.clear();
    bindless_umbra_shaders.clear();
    bindless_vtex_shaders.clear();
    bindless_vtex_umbra_shaders.clear();
    strata_page_shaders.clear();
    strata_page_skinned_shaders.clear();
    strata_page_vtex_shaders.clear();
    strata_page_skinned_vtex_shaders.clear();
    strata_geometry_layout.reset();
 // `--scene-cull`: the batch family owns pipelines and the set-8 layout; both are device objects.
    scene_cull_shaders.clear();
    scene_cull_material_layout.reset();
    if (bindless_active) {
        WHALE_LOG_INFO("bindless",
                       "material path: bindless, {} materials, {}/{} texture slots used, "
                       "{} descriptor array writes",
                       scene_builder.material_count(), bindless_textures.used_slots(),
                       bindless_textures.capacity(), bindless_textures.descriptor_writes());
    } else {
        WHALE_LOG_INFO("bindless", "material path: per-material descriptor sets (fallback), {} materials",
                       scene_builder.material_count());
    }
 // Materials released their array slots above; destroy the shared set while the device and
 // its update-after-bind pool are still alive.
    bindless_textures.destroy();
    draw_items.clear();
    scene_builder.clear();
    cooked_meshes.clear();
    cooked_textures.clear();
    cooked_uploader.reset();
    ibl_set.reset();
    ibl = renderer::IblTextures{};
    for (FrameResources& frame : frames) {
        for (auto& set : frame.cascade_set) {
            set.reset();
        }
        for (auto& buffer : frame.cascade) {
            buffer.reset();
        }
        frame.umbra.set.reset();
        frame.umbra.page_table.reset();
        frame.umbra.params.reset();
        frame.lux_light_function_records.reset();
        frame.shadow_set.reset();
        frame.shadow.reset();
        frame.set.reset();
        frame.view.reset();
        frame.lights.reset();
        frame.camera.reset();
    }
 // The scheduler was declared before the device, so its record buffers must go explicitly rather
 // than at scope exit, where the device would already be destroyed.
    lux_shadows.destroy();
    shadow_texture.reset();
    umbra_atlas.reset();
    texture_store.textures.clear();
    lut_sampler.reset();
    ibl_sampler.reset();
    material_sampler.reset();
    shadow_sampler.reset();
    raw_shadow_sampler.reset();
    ambient_volume_field.destroy();
    empty_layout.reset();
    ibl_layout.reset();
    material_layout.reset();
    material_bindless_layout.reset();
    bindless_empty_layout.reset();
    camera_layout.reset();
    shadow_receiver_layout.reset();
    shadow_depth_layout.reset();
    umbra_receiver_layout.reset();
    strata_cullers.clear();
 // `--scene-cull` owns the geometry arena and one culler per batch; both are device objects.
    scene_cull.destroy();
 // The cullers only borrow these buffers, so they go first (above) and the table releases them
 // before the device. Both must happen before device.destroy().
    shared_cluster_tables.clear();
    strata_hzb_pass.destroy();
    strata_sw_pass.destroy();
 // Cloud shadow map + fallback are device objects; they must be released with the device still
 // alive so the loader does not report leaked images, buffers or samplers at vkDestroyDevice().
    cloud_shadows.filter.destroy();
    cloud_shadows.pass.destroy();
    cloud_shadows.fallback.destroy();
    cloud_sky_ao.filter.destroy();
    cloud_sky_ao.trace.destroy();
    multiscatter.pass.destroy();
    for (auto& culler : lux.cullers) {
        culler.reset();
    }
    ember_pass.destroy();
    layered_material_buffer.reset();
    device.destroy();
    window.destroy();
    platform::Window::shutdown();
    log_shutdown();
 // A capture failure takes precedence over the benchmark status when both modes ran.
    if (wants_capture && exit_code != 0) {
        return exit_code;
    }
    if (options.bench) {
        return bench_exit;
    }
    return exit_code;
}
