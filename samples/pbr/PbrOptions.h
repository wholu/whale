#pragma once

#include "lux/LocalShadowAtlas.h"
#include "lux/Lux.h"
#include "rivet/Rivet.h"
#include "strata/StrataSwPass.h"
#include "umbra/PagedShadowMap.h"
#include "whale/asset/VirtualTexture.h"
#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/renderer/Glint.h"
#include "whale/renderer/GlintSurfaces.h"
#include "whale/renderer/Outline.h"
#include "whale/renderer/Pcss.h"
#include "whale/renderer/PostStack.h"
#include "whale/renderer/QualityPreset.h"
#include "whale/renderer/ScreenSpace.h"
#include "whale/renderer/StyleProfile.h"

#include <string>

namespace whale::pbr_sample {

struct Options {
    whale::u32 frames = 0;
 // Submission ring depth, clamped to [2, 3]. Default 2 keeps the historical behavior.
    whale::u32 frames_in_flight = 2;
    bool validation = whale::kDebugBuild;
    bool resize_stress = false;
    bool force_render_pass = false;
    bool shadows = true;
    bool freeze_cascades = false;
 // Re-render a shadow cascade only when its contents changed (light, snapped centre, caster set).
 // Opt-in: with the flag off every cascade is redrawn exactly as before.
    bool cache_cascades = false;
    bool debug_shadow_factor = false;
    bool debug_shadow_cascades = false;
    bool debug_shadow_map = false;
    whale::u32 cascade_count = 4;
    whale::u32 shadow_resolution = 2048;
    whale::f32 normal_bias = 1.5f;
    whale::f32 constant_bias = 0.01f;
 // PCSS receiver. Off by default so the hard/PCF goldens stay bit-identical.
    bool pcss = false;
    whale::f32 shadow_softness = 0.08f;
    whale::u32 pcss_blocker_samples = 16;
    whale::u32 pcss_filter_samples = 16;
 // V1 paged shadow atlas. Off by default so the four-cascade output stays pixel-identical.
    bool umbra = false;
    bool umbra_debug = false;
    whale::u32 umbra_pages = whale::renderer::umbra::kDefaultPhysicalPages;
    bool profile = false;
    std::string profile_csv;
    bool bloom = true;
    whale::f32 bloom_threshold = 1.0f;
    whale::f32 bloom_strength = 0.10f;
    bool auto_exposure = true;
    bool exposure_readback = false;
    whale::f32 exposure_key = 0.18f;
    whale::f32 exposure_compensation = 0.0f;
    bool exposure_compensation_explicit = false;
 // P0 colour-pipeline lane. All defaults keep the existing exposure/tonemap response.
    bool ev100_set = false;
    whale::f32 ev100 = 0.0f;
    bool auto_exposure_percentile_set = false;
    whale::f32 auto_exposure_percentile = 0.0f;
    whale::f32 exposure_speed_up = 3.0f;
    whale::f32 exposure_speed_down = 1.0f;
    std::string tonemap = "aces";
    whale::f32 tonemap_exposure = 1.0f;
    whale::f32 tonemap_white_point = 1.0f;
    bool tonemap_dither = false;
    bool tonemap_operator_explicit = false;
    bool tonemap_exposure_explicit = false;
    bool tonemap_white_explicit = false;
    bool color_chart = false;
 // Versioned style profile. Empty keeps the historical CLI/knob path.
    std::string style;
    bool style_active = false;
    whale::renderer::StyleProfile style_profile;
    whale::renderer::StyleProfileUniforms style_uniforms;
    bool style_invalid = false;
    std::string style_error;
 // Quality preset. Empty keeps the historical per-feature CLI path. Presets are applied
 // before explicit flags; the sparse override block records which flags were present.
    std::string preset;
    std::string preset_base;
    bool preset_active = false;
    bool preset_invalid = false;
    std::string preset_error;
    whale::renderer::QualityResolved quality_resolved;
    whale::renderer::QualityOverrides quality_overrides;
    bool taa = true;
    whale::f32 taa_sharpen = 0.10f;
 // T1 temporal super resolution. Off by default; `--rivet` selects it and disables TAA.
    bool rivet = false;
    whale::f32 rivet_scale = 2.0f;      // output / internal upscale factor (1.5 or 2)
    whale::f32 rivet_sharpness = 0.20f; // 0..1 unsharp at output resolution
    bool rivet_sharpness_set = false;   // --rivet-sharpness overrides the ladder profile
    whale::renderer::rivet::RivetQuality rivet_quality =
        whale::renderer::rivet::RivetQuality::Balanced; // --rivet-mode
    whale::u32 rivet_debug = 0;      // 1 history, 2 rejection, 3 clamp, 4 confidence, 5 COP
    bool rivet_hud = false;          // full-resolution checker overlay for the UI-smear gate
    bool rivet_ghost = false;        // synthetic emissive moving box + ghosting measurement
    bool rivet_thin = false;         // thin emissive rod variant of the ghost scene
    bool rivet_cop = false;          // closest-occluder packing (v3)
    whale::u32 rivet_cop_radius = 1; // 1 => 3x3, 2 => 5x5 previous-frame taps
    bool rivet_cop_debug = false;    // debug 5: COP candidate mask
    whale::f32 render_scale = 1.0f;  // scene scale when Rivet is off; 1.0 is native
    std::string dump_frame;

 // R9 post stack. Defaults are off so existing goldens are unchanged; `--post-toggle`
 // selects a row of the golden toggle matrix (PostStack.h).
    whale::renderer::PostStackSettings post;
    std::string post_toggle;
    bool invalid_post_toggle = false;
    bool invalid = false;
 // Optional DOT dump of the latest compiled frame graph (test/diagnostic aid).
    std::string graph_dot;

 // Deterministic / offscreen capture.
    bool headless = false;
 // Reproducible capture for parity tests: hidden window, fixed 60 Hz step, no temporal
 // effects, frozen camera and a frame-index-driven animation clock.
    bool deterministic = false;
    whale::u32 width = 1280;
    whale::u32 height = 720;
    std::string golden_reference;
    bool update_golden = false;
    std::string diff_output;
    whale::u32 pixel_tolerance = 2;
    whale::f64 max_bad_pixel_ratio = 0.005;
    whale::f64 min_ssim = 0.98;

 // Stylized/toon presentation (M24). The PBR path is unchanged when these stay off.
    bool toon = false;
 // R1 deferred path. Forward stays the default; `--deferred` selects the GBuffer + compute
 // lighting path. Toon forces forward.
    bool deferred = false;
 // R3 screen-space effects (off by default so the forward/deferred goldens are unchanged).
    bool ssao = false;
    whale::f32 ssao_radius = 0.55f;
    whale::f32 ssao_intensity = 1.6f;
    bool ssr = false;
    whale::u32 ssr_steps = 12;
 // Optional Hi-Z acceleration over the Strata min/max depth pyramid. Off by default: SSR then
 // runs the linear march, and `--ssr-hiz` binds the same pyramid the Strata culler uses (the
 // pass is created for SSR even when Strata itself is off). It does not opt Strata occlusion or
 // repair in; those stay behind --strata-hzb / --strata-hzb-no-repair.
    bool ssr_hiz = false;
    whale::u32 ssr_hiz_start_level = 3;
    whale::u32 ssr_hiz_max_cells = whale::renderer::kSsrHzbDefaultCells;
 // Opt-in cone-traced, tile-classified SSR. It is a distinct path from the default linear/Hi-Z
 // trace so the default image stays byte-identical.
    bool ssr_cone = false;
 // Deterministic evidence captures disable the cross-frame SSR history, which is the only
 // source of the measured 1-2 LSB process variance. Runtime temporal accumulation is unchanged.
    bool ssr_no_temporal = false;
 // Sample-only diagnostic dump of one frame's production GBuffer SSR inputs and outputs. Empty
 // keeps normal rendering untouched; the unit test parses the directory with the CPU oracles.
    std::string ssr_readback_dir;
 // Number of consecutive trailing frames --ssr-readback records. 1 keeps the original layout
 // (files directly in the readback directory, final frame only). Above 1 each frame gets its
 // own frame_<index>/ subdirectory with the same files plus a multiframe.txt index.
    whale::u32 ssr_readback_frames = 1;
 // Diagnostic-only companion to --ssr-readback: report frame_ready=false to the SSR trace while
 // the pyramid build still succeeds, so the production data exercises the gate's forced-linear
 // branch. Requires --ssr-hiz and --ssr-readback.
    bool ssr_readback_force_linear = false;
 // Debug view id (1 albedo, 2 normal, 3 roughness, 4 metallic, 5 AO, 8 shadow factor,
 // 10 probe irradiance, 11 probe coverage, 12 probe validity/confidence, 13 probe/IBL ratio).
    whale::u32 debug_view = 0;
 // R4: loads the demo courtyard without toon shading so deferred decals can be demonstrated.
    bool courtyard = false;
 // True only when the user passed --courtyard. Internal demos (Rivet ghost/thin) force the
 // courtyard geometry for their synthetic scene and must keep the pre-look-dev response.
    bool courtyard_explicit = false;
 // R4 deferred DBuffer decals; requires --deferred (toon/forward stay unchanged).
    bool decals = false;
 // R12 Glint L1 probe GI; off by default. Requires --deferred. `--gi-probes` selects the probe
 // irradiance debug view (10) and implies --glint.
    bool glint = false;
    bool gi_probes = false;
 // Asynchronous compute ring. Off by default: the Glint probe passes stay in the graphics
 // command buffer. `--async-compute` moves them to a second queue when the device has one.
    bool async_compute = false;

 // Lux many-light lane. Off by default; `--lux` implies --deferred and spawns the
 // animated 1,024-light courtyard demo. The budget is light evaluations per pixel per frame.
    bool lux = false;
    whale::u32 lux_budget = whale::renderer::lux::kDefaultBudget;
    whale::u32 lux_count = 1024;
    bool lux_debug = false;
 // Lux local-light shadows: spot pages and point cube faces in the shared Umbra atlas.
    bool lux_shadows = false;
    whale::u32 lux_shadow_pages = whale::renderer::lux::kLocalShadowDefaultPages;
    bool lux_shadow_debug = false;
 // GPU particle pipeline (compute simulation + indirect particle renderers).
 // Off by default so the CPU/default path is pixel-identical.
    bool ember = false;
    bool ember_debug = false;
    bool ember_lit = false;
    bool ember_shadow_debug = false;
    bool ember_sdf_mesh = false;
    whale::u32 ember_light_budget = 64;
 // GPU skin cache read path for the animated character. Off by default: when
 // set, one compute dispatch per frame evaluates the character palette into
 // per-frame-slot cache buffers and the forward + shadow vertex modules fetch
 // them at gl_VertexIndex instead of re-skinning per draw. When compute is
 // unavailable the facade's CPU fallback fills the same buffers.
    bool gpu_skin = false;
 // Deterministic animation demonstrations layered after the player update:
 // a hand target and a synthetic 18 cm step under the left foot.
    bool anim_ik = false;
    bool anim_foot = false;
 // Trace the ground for the feet instead of using the synthetic samples:
 // the analytic ground field carries the floor and the 18 cm step.
    bool anim_foot_trace = false;
    whale::Vec3 glint_min{-21.0f, 0.0f, -21.0f};
    whale::Vec3 glint_max{21.0f, 9.0f, 21.0f};
    whale::u32 glint_rays = 64;
    whale::u32 glint_probe_budget = 256;
    whale::f32 glint_intensity = 1.0f;
    whale::f32 glint_hysteresis = 0.94f;
 // World-scale camera-following probe selection. Off by default; --glint-world keeps the R12
 // fixed volume and output.
    bool glint_world = false;
    whale::f32 glint_world_radius = whale::renderer::kGlintWorldDefaultRadius;
    whale::f32 glint_world_far = whale::renderer::kGlintWorldDefaultFarWeight;
    bool glint_world_budget_set = false;
 // Deterministic headless camera pan for the world-selection motion capture, metres per frame.
    whale::f32 glint_world_motion = 0.0f;
 // Deterministic +X camera pan used to exercise the DoF speed gate, metres per frame.
    whale::f32 camera_motion = 0.0f;
 // Glint L2 surface cache and rough reflections. Off by default; each implies --glint.
    bool glint_surfaces = false;
    bool glint_reflections = false;
    whale::f32 glint_reflection_roughness = 0.9f;
    whale::f32 glint_reflection_intensity = 1.0f;
    std::string glint_surface_debug; // cards, pages, radiosity, reflection
 // P1 Glint quality lane. All off by default; `--glint` alone stays the R12 path.
    bool glint_quality = false;
    bool glint_denoise = false;
    bool glint_adaptive_rays = false;
    bool glint_hzb = false;
    bool glint_quality_debug = false;
 // P1 denoise knobs. clamp is the neighbour-bound slack fraction; history is the retained
 // radiosity fraction; denoise_debug switches the radiosity view to history confidence.
    whale::f32 glint_clamp = whale::renderer::kGlintClampExpand;
    bool glint_clamp_set = false;
    whale::f32 glint_history = whale::renderer::kGlintSurfaceDefaultHistory;
    bool glint_history_set = false;
    bool glint_denoise_debug = false;
 // L2 diffuse injection: sample the card radiosity for the shading normal and replace the sky
 // IBL diffuse term by weight * confidence. Off by default; implies --glint --glint-surfaces.
    bool glint_diffuse = false;
 // Second-bounce radiosity (--glint-bounce2). Adds a second light generation to the surface
 // cache so bounce light travels one more hop inside a frame instead of only converging
 // across frames.
 // GIP-5: local lights (including the Lux emissive proxies) also feed the surface-cache radiosity
 // solve. Opt-in, so every pre-GIP-5 capture stays byte-identical.
    bool glint_local_lights = false;
 // GIP-5 follow-up: the radiosity solve may trace a bounded, biased shadow ray per local light, so a
 // lamp stops bouncing through a thin wall. Opt-in; off keeps every pre-shadow capture byte-identical.
    bool glint_local_shadows = false;
    whale::u32 glint_local_shadow_max_rays = whale::renderer::kGlintLocalShadowMaxTraced;
    bool glint_bounce2 = false;
    whale::f32 glint_bounce2_gain = whale::renderer::kGlintBounce2DefaultGain;
 // Lane B stage 2: the second-generation producer replaces part of the probe irradiance with a
 // screen-space gather of the previous frame's shaded colour. Opt-in, and it implies bounce 2,
 // because the gather exists to give that pass a near field it can trust.
    bool glint_near_field = false;
    whale::f32 glint_near_field_radius = whale::renderer::kGlintNearFieldDefaultRadius;
    whale::f32 glint_near_field_strength = whale::renderer::kGlintNearFieldDefaultStrength;
 // Stage 3: depth-aware tap rejection for the near-field gather. Opt-in, and it implies
 // near-field, because a visibility test without the gather has nothing to gate.
    bool glint_near_field_depth = false;
 // Dynamic-emissive demo: a lava pool on the courtyard floor whose emissive pulses with the
 // frame index through GlintSurfaceCachePass::update_boxes / GlintPass::update_boxes. Opt-in
 // scene content; the box only exists under --lava, so every flag-off frame is unchanged.
    bool lava = false;
    whale::f32 glint_diffuse_weight = whale::renderer::kGlintDiffuseDefaultWeight;
    bool glint_diffuse_debug = false;
 // AmbientVolume local ambient zones. Off by default. `--ambient-volumes <file>` loads the text
 // format (see docs/ambient-volumes.md); `--ambient-volume-demo` builds two overlapping volumes;
 // `--ambient-volumes-debug` selects debug view 17 (coverage / grid count / radiance weight).
    bool ambient_volumes = false;
    bool ambient_volume_demo = false;
    bool ambient_volumes_debug = false;
    std::string ambient_volumes_file;
    bool outline = true;
    bool toon_ramp = true;
    bool outline_explicit = false;
    bool toon_explicit = false;
    bool post_explicit = false;
    whale::f32 outline_width = 2.0f; // pixels
    whale::f32 outline_threshold = 0.05f;
    whale::f32 outline_normal_threshold = 0.0f; // 0 keeps the legacy depth-only edge
    whale::renderer::OutlineMode outline_mode = whale::renderer::OutlineMode::Depth;
    bool outline_mode_explicit = false;
 // Negative keeps the profile value; a non-negative override drives captures and look-dev.
    whale::f32 shadow_banding_override = -1.0f;
    whale::Vec3 outline_color{0.035f, 0.025f, 0.045f};

 // C1 cloth: a cape attached to the character's spine/hips. It uses the GPU
 // frame-slot path when a compute device is present and falls back to the
 // CPU XPBD solver otherwise. `--cloth-sync` forces the synchronous
 // immediate-submit path for comparison captures.
    bool cloth = false;
    bool cloth_debug = false;
    bool cloth_sync = false;
    whale::Vec3 cloth_wind{};

 // R10 sky atmosphere, height fog, and time of day.
    whale::f32 time_of_day = 10.0f; // solar hours [0, 24)
    whale::f32 latitude = 35.0f;    // degrees north
    whale::f32 sky_intensity = 1.0f;
    bool fog = true;
    bool volumetric_fog = true;
 // Opt-in local fog volumes (ellipsoidal media injected into the froxel march). Off by
 // default so the default image and every golden capture are unchanged; requires volumetric
 // fog for the compute path (the analytic fallback ignores local volumes).
    bool local_fog = false;
 // v2: fit the splat blend gain once at startup from the analytic/froxel CPU
 // calibration. Off by default so existing frames and goldens are unchanged.
    bool local_fog_calibrate = false;
    whale::f32 fog_density = 0.0025f; // extinction per metre at y = 0
    whale::f32 fog_height = 120.0f;   // scale height, metres
    whale::f32 fog_distance = 300.0f; // metres
    whale::f32 fog_anisotropy = 0.6f;

 // reference-style volumetric cloud shell. Opt-in so the default sky/fog frame and the existing
 // golden captures are unchanged. Altitudes are kilometres; density is extinction per metre.
    bool clouds = false;
    whale::f32 cloud_coverage = 0.55f;
    whale::f32 cloud_density = 0.012f;
    whale::f32 cloud_bottom_km = 1.5f;
    whale::f32 cloud_height_km = 4.0f;
    whale::f32 cloud_distance_m = 24000.0f;
    whale::f32 cloud_wind_x = 8.0f;
    whale::f32 cloud_wind_z = 3.0f;
 // Baked flipbook shape/detail noise sampled with the reference's PseudoVolumeTexture convention. Off by
 // default: the procedural fBm path stays byte-identical to the pre-lane captures.
    bool cloud_noise_texture = false;

 // the reference's `CLOUD_PER_SAMPLE_ATMOSPHERE_TRANSMITTANCE` permutation
 // (VolumetricCloud.usf:620-624, 869-877; switched by
 // `ShouldUsePerSampleAtmosphereTransmittance`, VolumetricCloudRendering.cpp:493-497): when
 // on, the cloud trace re-evaluates the atmosphere transmittance at every sample and consumes
 // the outer-space illuminance. Off by default: the reference's cloud proxy flag is also off unless the
 // project opts in, so the default frame stays byte-identical.
    bool cloud_per_sample_transmittance = false;

 // the reference's second atmosphere light (`AtmosphereLights[1]`, ScenePrivate.h:1012-1017): the moon
 // in a two-sun scene. the reference gates the cloud march on the light existing AND its
 // `CloudScatteredLuminanceScale` having a positive channel
 // (RendererScene.cpp:1470-1488). Off by default: a one-sun scene is the reference's default too.
    bool cloud_second_light = false;
    whale::f32 second_light_elevation_degrees = 25.0f;
    whale::f32 second_light_azimuth_degrees = 210.0f;
    whale::f32 second_light_illuminance = 0.05f;
    whale::f32 second_light_scale = 1.0f;

 // the reference's `CLOUD_SAMPLE_LOCAL_LIGHTS` permutation (VolumetricCloud.usf:1188-1298): the scene's
 // point lights in-scatter inside the cloud deck. Off by default so the default frame stays
 // byte-identical; the reference gates it per quality settings as well.
    bool cloud_local_lights = false;
    whale::u32 cloud_local_lights_max = 4;
    whale::f32 cloud_local_lights_shadow_samples = 6.0f;

 // the reference's distant sky light luminance (VolumetricCloud.usf:693-714, 891-900): the octave-zero
 // ambient comes from a 64-direction sphere integration of the atmosphere at
 // `r.SkyAtmosphere.DistantSkyLightLUT.Altitude` (default 6 km) instead of the scalar
 // approximation. Off by default so the default frame stays byte-identical.
    bool cloud_distant_sky_light = false;
    whale::f32 cloud_distant_sky_light_altitude_km = 6.0f;

 // the reference's `MATERIAL_VOLUMETRIC_ADVANCED_GROUND_CONTRIBUTION` permutation
 // (VolumetricCloud.usf:913-982): the ground bounce grows the octave-zero ambient. The
 // permutation is material-authored in the reference, so it is opt-in here too. Off by default so the
 // default frame stays byte-identical.
    bool cloud_ground_contribution = false;
    whale::f32 cloud_ground_albedo = 0.4f;

 // reference-style volumetric cloud shadow map. Follows the cloud gate: it runs only when both
 // --clouds and this flag are on, and --no-cloud-shadows overrides it. The set-3 fallback
 // (white map + zero strength) keeps the disabled path a no-op. Extent is the half-extent
 // per side in kilometres; the reference's directional-light default is 150 km, while the 32 km sample
 // default keeps the 512-map dense over the near ground.
    bool cloud_shadows = true;
    whale::f32 cloud_shadow_strength = 1.0f;
    whale::f32 cloud_shadow_extent_km = 32.0f;
    whale::u32 cloud_shadow_resolution = 512;
    whale::f32 cloud_shadow_depth_bias_km = 0.0f;
 // the reference's `r.VolumetricCloud.ShadowMap.SpatialFiltering`: the number of 2x2 gather iterations,
 // clamped to [0, 4], default 1 (VolumetricCloudRendering.cpp:210-213).
    whale::u32 cloud_shadow_spatial = 1;
 // the reference's `r.VolumetricCloud.ShadowMap.TemporalFiltering.NewFrameWeight`: the current frame's
 // blend weight, where 1.0 disables the blend (VolumetricCloudRendering.cpp:215-218).
    whale::f32 cloud_shadow_temporal_weight = 1.0f;

 // reference-style cloud SkyAO (`bCloudAmbientOcclusion`): an opt-in ground-anchored hemisphere
 // integration that darkens the visible sky under the cloud deck. Off by default because the reference's
 // SkyLight flag also defaults to false; the cloud gate still applies.
 // * extent is the half-extent of the ortho map in kilometres (the reference default 150),
 // * strength is baked into the traced optical depth (the reference default 1),
 // * resolution follows the reference's 512 base map, clamped to [16, 2048],
 // * aperture scales the sampled hemisphere: 0 zenith only, 1 full hemisphere (the reference default
 // 0.05),
 // * trace-samples is `r.VolumetricCloud.SkyAO.TraceSampleCount` (the reference default 10),
 // * snap-km is `r.VolumetricCloud.SkyAO.SnapLength` (the reference default 20),
 // * filtering toggles `r.VolumetricCloud.SkyAO.Filtering` (the reference default on).
 // `--no-cloud-sky-ao-filtering` is a separate flag (see PbrOptions.cpp).
    bool cloud_sky_ao = false;
 // reference-style SkyLightComponent fields that drive the cloud SkyAO map
 // (SkyLightComponent.cpp:341-345). The renderer's SkyLightComponentParams
 // mirror holds the reference's defaults; these options override them. Negative values
 // mean "not set", which keeps the pre-existing `--cloud-sky-ao-*` value.
    bool skylight_cloud_ao = false;
    whale::f32 skylight_extent_km = -1.0f;
    whale::f32 skylight_strength = -1.0f;
    whale::f32 skylight_resolution_scale = -1.0f;
    whale::f32 skylight_aperture = -1.0f;
 // reference-style atmosphere multiple scattering (SkyAtmosphere.usf:713-755). On by default when
 // `--cloud-sky-ao` is on, because the reference's SkyView LUT bake always enables the multi-scattering
 // permutation and the SkyAO consumer multiplies that term, so the two cannot be separated.
 // * factor is the reference's `Atmosphere.MultiScatteringFactor` (default 1),
 // * sample-count is `r.SkyAtmosphere.MultiScatteringLUT.SampleCount` (the reference default 15),
 // * high-quality switches the reference's 64-direction sphere integration on.
    bool cloud_sky_ao_multiscatter = true;
    whale::f32 cloud_sky_ao_multiscatter_factor = 1.0f;
    whale::u32 cloud_sky_ao_multiscatter_samples = 15u;
    bool cloud_sky_ao_multiscatter_high_quality = false;
    whale::f32 cloud_sky_ao_strength = 1.0f;
    whale::f32 cloud_sky_ao_extent_km = 150.0f;
    whale::u32 cloud_sky_ao_resolution = 512;
    whale::f32 cloud_sky_ao_aperture = 0.05f;
    whale::u32 cloud_sky_ao_trace_samples = 10;
    whale::f32 cloud_sky_ao_snap_km = 20.0f;
    bool cloud_sky_ao_filtering = true;

 // Cooked asset set (M16d); empty keeps the glTF/procedural default path.
    std::string cooked;

 // R11 Strata virtual-geometry path. Off by default; the plain mesh path is
 // unchanged. GPU cull + indexed indirect draws over clusters.
    bool strata = false;
    bool strata_synthetic = false;
    whale::f32 strata_error_px = 1.0f;
 // R11b two-pass HZB occlusion. Off by default; `--strata-hzb` implies --strata and tests
 // each frame's cut against the pyramid built from the previous frame's depth.
    bool strata_hzb = false;
 // `--scene-cull`: the GPU-driven opaque path. Static opaque items are packed into one geometry
 // arena, culled by a compute dispatch (frustum only for now) and drawn with
 // draw_indexed_indirect_count, one call per pipeline batch. Off by default and byte-identical when
 // off: the per-item path is untouched unless the flag is given.
    bool scene_cull = false;
 // Half-extent mip 0 (default), the full-resolution variant for the cost matrix, and the
 // current-frame repair pass (default). `--strata-hzb-no-repair` selects the merged
 // conservative main-pass-only behavior.
    bool strata_hzb_half = true;
    bool strata_hzb_repair = true;
 // Deterministic moving-occluder scene used for the repair capture.
    bool strata_hzb_demo = false;
 // Stamp the tiles covered by animated (skinned) items as non-occluding in the pyramid, so a cluster
 // behind an occluder that has moved on is not rejected for a frame (lane C.5a).
    bool strata_hzb_dynamic = false;
 // Lane C.3b demo: copies of one box drawn from a single culler through the page geometry path
 // (0 = off, which is the byte-identical default).
    whale::u32 strata_instances = 0;
 // One-shot census frame and optional CSV row.
    whale::u32 strata_census_frame = 3;
    std::string strata_census_csv;
 // Cluster page streaming. Off by default; `--strata-pages` implies --strata.
 // The budget caps one culler's physical page pool; root pages are pinned.
    bool strata_pages = false;
    whale::f64 strata_pages_budget_mb = 16.0;
    bool strata_pages_debug = false;
 // Lane C.6: let the cut raise page requests for the pages it had to resolve through the fallback
 // map, and feed the merged list into the residency update. Off keeps residency distance-only.
    bool strata_page_requests = false;
 // Frames between request readbacks. Each readback submits and waits, so the default is every
 // eighth frame - the residency update is a working-set decision, not a per-frame one.
    whale::u32 strata_page_request_interval = 8;
 // v2 quantized geometry pages. Implies --strata-pages. The budget covers the
 // cluster record slot plus the geometry blob slot; 0 keeps the page budget.
    bool strata_geometry_pages = false;
    whale::f64 strata_geometry_budget_mb = 256.0;
 // v2 opt-in: skinned Strata page draws use the previous-frame palette
 // permutation (set 1 binding 7) for motion vectors. Requires geometry pages.
    bool strata_prev_palette = false;
 // v2 opt-in: blended page permutation for translucent Strata items. Uses a
 // depth-test/no-depth-write pipeline and draws transparent items back-to-front.
    bool strata_transparent_page = false;
 // Strata software raster / visibility buffer debug preview. Off by default; the flag is
 // independent of --strata and replaces the final image with the resolve view.
    bool strata_sw = false;
    whale::u32 strata_sw_width = 0;
    whale::u32 strata_sw_height = 0;
    whale::u32 strata_sw_mode = whale::renderer::strata::kStrataSwResolveTriangles;
 // Deferred GBuffer fill from the software-raster visibility result instead of the debug
 // preview. Implies --strata-sw, requires --deferred, and keeps the existing lighting pass.
    bool strata_sw_gbuffer = false;
 // Deterministic A/B scene: one untextured quad grid rendered through the mesh GBuffer or the
 // visibility GBuffer. Every other draw item stays alive for shadows but is skipped by the
 // GBuffer pass so the two captures describe the same triangles.
    bool strata_sw_ab = false;
 // Replace the static A/B fixture with a two-bone skinned item that also carries a constant
 // world-position offset. Implies --strata-sw-ab. The mesh path uses the same palette and
 // model translation, so both GBuffer paths describe the same animated vertices.
    bool strata_sw_skin = false;
 // Alpha-masked variant of the skinned A/B fixture: the two-bone item keeps its palette and
 // world-position offset but also carries the hole alpha mask, so it exercises the skinned
 // cutout draw (the flat indexed draw and the Strata page draw). Implies --strata-sw-ab
 // and --strata-sw-skin.
    bool strata_sw_skin_alpha = false;

 // P1 virtual texturing. Off by default; `--vtex` replaces the checker
 // floor's base colour with a cooked .kvtex product. The product is loaded
 // from --vtex-file, or discovered in the --cooked manifest when present.
    bool vtex = false;
    bool vtex_debug = false;
 // 0 legacy split, 1 sampled, 2 residency, 5 full page-state heat map.
    whale::u32 vtex_debug_view = 0;
 // Maximum anisotropic taps (1 disables anisotropic sampling).
    whale::u32 vtex_aniso = whale::asset::kVtexMaxAnisoTaps;
    std::string vtex_file;
    whale::f64 vtex_budget_mb = 512.0;
    whale::u32 vtex_uploads = whale::asset::kVtexDefaultUploadsPerFrame;
    whale::u32 vtex_tile = 16;
 // Number of independent virtual-textured surfaces. 1 is the checker floor;
 // 2 adds a backdrop wall with its own residency, page table and feedback
 // plane. Both load the same product file unless a future flag overrides it.
    whale::u32 vtex_surfaces = 1;
 // S1 Lamina-lite layered materials. Off by default; selects a dedicated 3+ layer scene
 // and the packed-slab path in the deferred lighting pass.
    bool lamina = false;
    bool lamina_debug = false;
 // Lamina closure-style scene. `--lamina-layers N` selects the closure form and clamps
 // every authored material to the first N closures (1..4).
    bool lamina_closures = false;
    whale::u32 lamina_layers = 4;

 // Bindless material textures (descriptor indexing). Off by default; the capacity is a
 // request clamped to DeviceCapabilities::max_bindless_textures and includes the reserved
 // fallback slot.
    bool bindless = false;
    whale::u32 bindless_capacity = 64;

 // M28 benchmark mode. Defaults follow docs/bench.md; `--frames` is reinterpreted as the
 // measured-frame count once `--bench` is present.
    bool bench = false;
    whale::u32 bench_frames = 600;
    whale::u32 bench_warmup = 120;
    whale::u32 bench_width = 1920;
    whale::u32 bench_height = 1080;
    whale::u32 bench_seed = 1407;
    whale::u32 bench_run_index = 0;
    whale::u32 bench_runs = 1;
    bool bench_cold_cache = false;
    bool bench_render = true;
    std::string bench_scene = "pbr";
    std::string bench_quality = "medium";
    std::string bench_present = "fifo";
    std::string bench_csv;
    std::string bench_json;
    std::string bench_baseline;
    std::string bench_label;
    std::string bench_render_arg = "on";
};

Options parse_options(int argc, char** argv);

} // namespace whale::pbr_sample
