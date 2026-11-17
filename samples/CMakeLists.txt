find_program(WHALE_GLSLC
    NAMES glslangValidator
    HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin"
)

if(NOT WHALE_GLSLC)
    message(FATAL_ERROR "glslangValidator not found. Install the Vulkan SDK.")
endif()

set(WHALE_SHADER_OUTPUT_DIR "${CMAKE_BINARY_DIR}/bin/shaders")
set(WHALE_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/triangle.vert.spv")
set(WHALE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/triangle.frag.spv")
set(WHALE_MESH_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/mesh.vert.spv")
set(WHALE_MESH_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/mesh.frag.spv")

add_custom_command(
    OUTPUT "${WHALE_VERT_SPV}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${WHALE_SHADER_OUTPUT_DIR}"
    COMMAND "${WHALE_GLSLC}" -V --target-env vulkan1.2
            "${CMAKE_CURRENT_SOURCE_DIR}/clear/shaders/triangle.vert"
            -o "${WHALE_VERT_SPV}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/clear/shaders/triangle.vert"
    COMMENT "Compiling triangle.vert"
    VERBATIM
)

add_custom_command(
    OUTPUT "${WHALE_FRAG_SPV}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${WHALE_SHADER_OUTPUT_DIR}"
    COMMAND "${WHALE_GLSLC}" -V --target-env vulkan1.2
            "${CMAKE_CURRENT_SOURCE_DIR}/clear/shaders/triangle.frag"
            -o "${WHALE_FRAG_SPV}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/clear/shaders/triangle.frag"
    COMMENT "Compiling triangle.frag"
    VERBATIM
)

add_custom_command(
    OUTPUT "${WHALE_MESH_VERT_SPV}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${WHALE_SHADER_OUTPUT_DIR}"
    COMMAND "${WHALE_GLSLC}" -V --target-env vulkan1.2
            "${CMAKE_CURRENT_SOURCE_DIR}/mesh/shaders/mesh.vert"
            -o "${WHALE_MESH_VERT_SPV}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mesh/shaders/mesh.vert"
    COMMENT "Compiling mesh.vert"
    VERBATIM
)

add_custom_command(
    OUTPUT "${WHALE_MESH_FRAG_SPV}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${WHALE_SHADER_OUTPUT_DIR}"
    COMMAND "${WHALE_GLSLC}" -V --target-env vulkan1.2
            "${CMAKE_CURRENT_SOURCE_DIR}/mesh/shaders/mesh.frag"
            -o "${WHALE_MESH_FRAG_SPV}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mesh/shaders/mesh.frag"
    COMMENT "Compiling mesh.frag"
    VERBATIM
)

set(WHALE_GLSL_INCLUDE "${CMAKE_SOURCE_DIR}/shaders/glsl/include")
set(WHALE_PBR_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/pbr.vert.spv")
set(WHALE_PBR_SKIN_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/pbr_skinned.vert.spv")
# GPU skin cache read path: the same vertex module with the palette evaluation replaced by a
# fetch from the compute cache. Set 4 in the PBR pipeline layout holds the cache descriptor set;
# the GBuffer layout only declares camera(0), material(1), cache(2), so it gets its own module.
set(WHALE_PBR_SKIN_CACHE_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/pbr_skincache.vert.spv")
set(WHALE_PBR_SKIN_CACHE_GBUFFER_VERT_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/pbr_skincache_gbuffer.vert.spv")
set(WHALE_PBR_INSTANCED_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/pbr_instanced.vert.spv")
# GPU-driven material-table batch (`--scene-cull`): instanced vertex module plus the fragment family
# whose material block comes from a per-item table instead of a per-material uniform buffer.
set(WHALE_PBR_BATCH_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/pbr_batch.vert.spv")
set(WHALE_FACE_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/face.vert.spv")
set(WHALE_FACE_SKIN_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/face_skinned.vert.spv")
set(WHALE_FACE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/face.frag.spv")
set(WHALE_FACE_DOUBLE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/face_double.frag.spv")
set(WHALE_FULLSCREEN_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/fullscreen.vert.spv")
set(WHALE_TONEMAP_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/tonemap.frag.spv")
set(WHALE_SKY_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/sky.frag.spv")
# Atmosphere multiple-scattering LUT: a 32x32 transfer function baked once per atmosphere
# parameter change, sampled by the sky-view bake. Disabled by default (flag off) so the default
# frame keeps the single-scattering march.
set(WHALE_ATMOSPHERE_MULTISCATTER_COMP_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/atmosphere_multiscatter.comp.spv")
set(WHALE_ATMOSPHERE_TRANSMITTANCE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/atmosphere_transmittance.frag.spv")
set(WHALE_ATMOSPHERE_SKYVIEW_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/atmosphere_skyview.frag.spv")
set(WHALE_VOLUMETRIC_FOG_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/volumetric_fog.comp.spv")
set(WHALE_FOG_COMPOSITE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/fog_composite.frag.spv")
# R12 volumetric clouds: half-resolution trace + full-resolution depth-aware composite. Opt-in
# through --clouds, so the default shader set and goldens are unchanged.
set(WHALE_VOLUMETRIC_CLOUD_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/volumetric_cloud.comp.spv")
# The per-sample atmosphere transmittance permutation of the same trace
# (VolumetricCloud.usf:620-624, 869-877). Only dispatched when the flag is on; the
# default shader stays the pre-permutation source.
set(WHALE_VOLUMETRIC_CLOUD_PER_SAMPLE_COMP_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/volumetric_cloud_per_sample.comp.spv")
# The second-atmosphere-light permutation (CLOUD_SAMPLE_SECOND_LIGHT,
# VolumetricCloud.usf:626-644 and 1311-1321). Defines both permutation macros; only
# dispatched when the scene state enables the light.
set(WHALE_VOLUMETRIC_CLOUD_SECOND_LIGHT_COMP_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/volumetric_cloud_second_light.comp.spv")
set(WHALE_VOLUMETRIC_CLOUD_COMPOSITE_FRAG_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/volumetric_cloud_composite.frag.spv")
# Optional cloud shadow map. Opt-in with --clouds; the default path binds a fallback instead.
set(WHALE_CLOUD_SHADOW_MAP_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/cloud_shadow_map.comp.spv")
# Spatial-temporal filter chain for that map: one 2x2 gather per spatial iteration and a
# reproject-and-blend temporal pass.
set(WHALE_CLOUD_SHADOW_FILTER_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/cloud_shadow_filter.comp.spv")
set(WHALE_CLOUD_SHADOW_TEMPORAL_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/cloud_shadow_temporal.comp.spv")
# Cloud SkyAO is the opt-in companion map: the same trace shader in mode 0 plus a 64-sample
# hemisphere filter. The pass is only dispatched
# with --cloud-sky-ao; the default frame never runs it.
set(WHALE_CLOUD_SKY_AO_FILTER_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/cloud_sky_ao_filter.comp.spv")
set(WHALE_IBL_SKY_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/ibl_sky.frag.spv")
set(WHALE_IBL_IRRADIANCE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/ibl_irradiance.frag.spv")
set(WHALE_IBL_PREFILTER_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/ibl_prefilter.frag.spv")
set(WHALE_IBL_BRDF_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/ibl_brdf.frag.spv")
set(WHALE_SHADOW_DEPTH_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/shadow_depth.vert.spv")
set(WHALE_SHADOW_DEPTH_UMBRA_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/shadow_depth_umbra.vert.spv")
set(WHALE_SHADOW_DEPTH_SKIN_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/shadow_depth_skinned.vert.spv")
set(WHALE_SHADOW_DEPTH_INSTANCED_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/shadow_depth_instanced.vert.spv")
set(WHALE_SHADOW_DEPTH_UMBRA_SKIN_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/shadow_depth_umbra_skinned.vert.spv")
set(WHALE_SHADOW_DEPTH_SKIN_CACHE_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/shadow_depth_skincache.vert.spv")
set(WHALE_SHADOW_DEPTH_UMBRA_SKIN_CACHE_VERT_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/shadow_depth_umbra_skincache.vert.spv")
set(WHALE_SHADOW_DEPTH_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/shadow_depth.frag.spv")
set(WHALE_SHADOW_DEBUG_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/shadow_debug.frag.spv")
set(WHALE_OUTLINE_EDGE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/outline_edge.frag.spv")
set(WHALE_OUTLINE_MASK_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/outline_mask.frag.spv")
set(WHALE_DECAL_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/decal.vert.spv")
set(WHALE_DECAL_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/decal.frag.spv")
set(WHALE_BLOOM_SETUP_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/bloom_setup.frag.spv")
set(WHALE_BLOOM_DOWN_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/bloom_down.frag.spv")
set(WHALE_BLOOM_UP_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/bloom_up.frag.spv")
set(WHALE_LUMINANCE_FIRST_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/luminance_first.frag.spv")
set(WHALE_LUMINANCE_REDUCE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/luminance_reduce.frag.spv")
set(WHALE_EXPOSURE_ADAPT_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/exposure_adapt.frag.spv")
set(WHALE_EXPOSURE_HISTOGRAM_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/exposure_histogram.comp.spv")
set(WHALE_EXPOSURE_PERCENTILE_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/exposure_percentile.comp.spv")
set(WHALE_TAA_RESOLVE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/taa_resolve.frag.spv")
set(WHALE_UI_COMPOSITE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/ui_composite.frag.spv")
set(WHALE_GBUFFER_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/gbuffer.frag.spv")
# Alpha-test permutation for the mesh GBuffer. Only the Strata visibility A/B fixture selects it,
# so every other deferred item keeps the opaque gbuffer.frag.spv module unchanged.
set(WHALE_GBUFFER_ALPHA_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/gbuffer_alpha.frag.spv")
# Deferred virtual-texture permutation. VTEX_SET=2 because the GBuffer pipeline
# layout is camera(0), material(1), vtex(2).
set(WHALE_GBUFFER_VTEX_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/gbuffer_vtex.frag.spv")
# Bindless descriptor-array permutation. The texture array is set 3 in the GBuffer pipeline
# (camera 0, material 1, reserved 2, bindless 3).
set(WHALE_GBUFFER_BINDLESS_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/gbuffer_bindless.frag.spv")
# Bindless + virtual texture: base colour resolves through set 2 while normal/ORM stay in the
# bindless array at set 3 (camera 0, material 1, vtex 2, bindless 3).
set(WHALE_GBUFFER_BINDLESS_VTEX_FRAG_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/gbuffer_bindless_vtex.frag.spv")
set(WHALE_DEFERRED_LIGHT_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/deferred_light.comp.spv")
set(WHALE_DEFERRED_LIGHT_UMBRA_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/deferred_light_umbra.comp.spv")
set(WHALE_LUX_LIGHTING_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/lux_lighting.comp.spv")
set(WHALE_LUX_RESOLVE_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/lux_resolve.comp.spv")
set(WHALE_LUX_ORB_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/lux_orb.vert.spv")
set(WHALE_LUX_ORB_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/lux_orb.frag.spv")
set(WHALE_CLUSTER_LIGHT_ASSIGN_SPV "${WHALE_SHADER_OUTPUT_DIR}/cluster_light_assign.comp.spv")
set(WHALE_STRATA_CULL_SPV "${WHALE_SHADER_OUTPUT_DIR}/strata_cull.comp.spv")
# Lane E: GPU-driven scene cull (frustum + Hi-Z) for the `--scene-cull` opaque path.
set(WHALE_SCENE_CULL_SPV "${WHALE_SHADER_OUTPUT_DIR}/scene_cull.comp.spv")
set(WHALE_STRATA_GEOMETRY_ARGS_SPV "${WHALE_SHADER_OUTPUT_DIR}/strata_geometry_args.comp.spv")
set(WHALE_STRATA_GEOMETRY_DECODE_SPV "${WHALE_SHADER_OUTPUT_DIR}/strata_geometry_decode.comp.spv")
set(WHALE_STRATA_GEOMETRY_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/strata_geometry.vert.spv")
# Skinned page permutation: same source, set 1 binding 5 palette, page skin
# stream decode. Static pages keep the non-SKINNING module byte-for-byte.
set(WHALE_STRATA_GEOMETRY_SKIN_VERT_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/strata_geometry_skinned.vert.spv")
set(WHALE_STRATA_HZB_BUILD_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/strata_hzb_build.comp.spv")
set(WHALE_STRATA_SW_CLEAR_SPV "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_clear.comp.spv")
set(WHALE_STRATA_SW_RASTER_SPV "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_raster.comp.spv")
# Textured raster permutation: binds the sampled material array so it can evaluate an alpha mask.
# Same source; StrataSwPass picks it when the device supports descriptor indexing.
set(WHALE_STRATA_SW_RASTER_TEXTURED_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_raster_textured.comp.spv")
set(WHALE_STRATA_SW_RESOLVE_SPV "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_resolve.comp.spv")
# Opt-in weighted-blended OIT modules. StrataSwPass reads them from its shader
# directory, so they ship beside the base visibilty modules rather than living in
# the tests only.
set(WHALE_STRATA_SW_OIT_ACCUM_SPV "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_oit_accum.comp.spv")
set(WHALE_STRATA_SW_OIT_ACCUM_TEXTURED_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_oit_accum_textured.comp.spv")
set(WHALE_STRATA_SW_OIT_RESOLVE_SPV "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_oit_resolve.comp.spv")
# Opt-in exact-ordering OIT permutation: per-pixel fragment lists, sorted and
# composited back-to-front source-over in the resolve. Same two permutations
# (default and textured) as the weighted accumulation module.
set(WHALE_STRATA_SW_OIT_EXACT_ACCUM_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_oit_exact_accum.comp.spv")
set(WHALE_STRATA_SW_OIT_EXACT_ACCUM_TEXTURED_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_oit_exact_accum_textured.comp.spv")
set(WHALE_STRATA_SW_OIT_EXACT_RESOLVE_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_oit_exact_resolve.comp.spv")
set(WHALE_STRATA_SW_PREVIEW_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_preview.vert.spv")
set(WHALE_STRATA_SW_PREVIEW_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_preview.frag.spv")
set(WHALE_STRATA_SW_GBUFFER_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_gbuffer.vert.spv")
set(WHALE_STRATA_SW_GBUFFER_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_gbuffer.frag.spv")
# Constant-factor permutation for devices without descriptor indexing. Same source, no texture
# descriptor array; StrataSwPass picks it when the device cannot host the sampled array.
set(WHALE_STRATA_SW_GBUFFER_UNTEXTURED_FRAG_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/strata_sw_gbuffer_untextured.frag.spv")
set(WHALE_LANDSCAPE_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/landscape.vert.spv")
set(WHALE_LANDSCAPE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/landscape.frag.spv")
set(WHALE_FOLIAGE_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/foliage.vert.spv")
set(WHALE_FOLIAGE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/foliage.frag.spv")
set(WHALE_WATER_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/water.vert.spv")
set(WHALE_WATER_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/water.frag.spv")
set(WHALE_LANDSCAPE_SKY_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/landscape_sky.frag.spv")
set(WHALE_LANDSCAPE_POST_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/landscape_post.frag.spv")
set(WHALE_SSAO_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/ssao.comp.spv")
set(WHALE_SSAO_BLUR_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/ssao_blur.comp.spv")
set(WHALE_SSR_TRACE_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/ssr_trace.comp.spv")
set(WHALE_SSR_TEMPORAL_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/ssr_temporal.comp.spv")
set(WHALE_SSR_RESOLVE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/ssr_resolve.frag.spv")
# Ray-traced effect passes (lane A). The two compute shaders require GL_EXT_ray_query; the
# composite is a plain full-screen fragment pass. They are only dispatched on a device that
# reports ray query, so compiling them unconditionally is safe.
set(WHALE_RT_SHADOW_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/rt_shadow.comp.spv")
set(WHALE_RT_REFLECTION_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/rt_reflection.comp.spv")
set(WHALE_RT_COMPOSITE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/rt_composite.frag.spv")
set(WHALE_SCREEN_SPACE_COMPOSITE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/screen_space_composite.frag.spv")
# Planar reflection capture prefilter and receive-side composite.
set(WHALE_PLANAR_REFLECTION_PREFILTER_FRAG_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/planar_reflection_prefilter.frag.spv")
set(WHALE_PLANAR_REFLECTION_COMPOSITE_FRAG_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/planar_reflection_composite.frag.spv")
# Lightmap apply (fullscreen decode) and the UV prepass pair.
set(WHALE_LIGHTMAP_APPLY_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/lightmap_apply.comp.spv")
set(WHALE_LIGHTMAP_UV_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/lightmap_uv.vert.spv")
set(WHALE_LIGHTMAP_UV_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/lightmap_uv.frag.spv")
# Glint L1 probe field.
set(WHALE_GLINT_PROBE_TRACE_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_probe_trace.comp.spv")
set(WHALE_GLINT_PROBE_UPDATE_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_probe_update.comp.spv")
set(WHALE_GLINT_PROBE_BORDER_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_probe_border.comp.spv")
set(WHALE_GLINT_PROBE_BOUNDS_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_probe_bounds.comp.spv")
set(WHALE_GLINT_SURFACE_CAPTURE_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_surface_capture.comp.spv")
set(WHALE_GLINT_SURFACE_MIP_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_surface_mip.comp.spv")
set(WHALE_GLINT_SURFACE_LIGHT_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_surface_light.comp.spv")
set(WHALE_GLINT_SURFACE_PROBE_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_surface_probe.comp.spv")
set(WHALE_GLINT_SURFACE_INTEGRATE_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_surface_integrate.comp.spv")
set(WHALE_GLINT_SURFACE_DENOISE_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_surface_denoise.comp.spv")
set(WHALE_GLINT_SURFACE_BOUNCE2_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_surface_bounce2.comp.spv")
set(WHALE_GLINT_HZB_BUILD_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_hzb_build.comp.spv")
set(WHALE_GLINT_REFLECTION_TRACE_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_reflection_trace.comp.spv")
set(WHALE_GLINT_REFLECTION_DENOISE_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_reflection_denoise.comp.spv")
set(WHALE_GLINT_SURFACE_COMPOSITE_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/glint_surface_composite.comp.spv")
# R9 post stack.
set(WHALE_POST_MOTION_BLUR_TILE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/post_motion_blur_tile.frag.spv")
set(WHALE_POST_MOTION_BLUR_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/post_motion_blur.frag.spv")
set(WHALE_POST_DOF_COC_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/post_dof_coc.frag.spv")
set(WHALE_POST_DOF_GATHER_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/post_dof_gather.frag.spv")
set(WHALE_POST_DOF_COMPOSITE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/post_dof_composite.frag.spv")
set(WHALE_POST_GRADE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/post_grade.frag.spv")
# T1 temporal super resolution.
set(WHALE_RIVET_RESOLVE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/rivet_resolve.frag.spv")
set(WHALE_RIVET_UPSCALE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/rivet_upscale.frag.spv")
set(WHALE_RIVET_SHARPEN_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/rivet_sharpen.frag.spv")
# F1 procedural forest sample.
set(WHALE_SPROUT_TREE_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/sprout_tree.vert.spv")
set(WHALE_SPROUT_TREE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/sprout_tree.frag.spv")
# P1 virtual texturing: feedback scan, residency debug view, and the
# VIRTUAL_TEXTURE fragment permutation used by a second PBR shader library.
set(WHALE_VTEX_FEEDBACK_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/vtex_feedback.comp.spv")
set(WHALE_VTEX_DEBUG_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/vtex_debug.frag.spv")
# GPU particles (compute sim + sprite/mesh/ribbon/light renderers).
set(WHALE_PARTICLES_SPAWN_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_spawn.comp.spv")
set(WHALE_PARTICLES_UPDATE_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_update.comp.spv")
set(WHALE_PARTICLES_CLEAR_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_clear.comp.spv")
set(WHALE_PARTICLES_RESET_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_reset.comp.spv")
set(WHALE_PARTICLES_SORT_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_sort.comp.spv")
set(WHALE_PARTICLES_FINALIZE_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_finalize.comp.spv")
set(WHALE_PARTICLES_ARGS_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_args.comp.spv")
set(WHALE_MESH_SDF_NARROW_BUILD_COMP_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/mesh_sdf_narrow_build.comp.spv")
# Opt-in GPU dense mesh-SDF volume build
# (EmberSettings::sdf_dense_volume_gpu_build): one invocation per voxel writes the
# dense f32 grid, so the opaque collision volume can be device-produced too.
set(WHALE_MESH_SDF_DENSE_BUILD_COMP_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/mesh_sdf_dense_build.comp.spv")
set(WHALE_PARTICLES_SPRITE_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_sprite.vert.spv")
set(WHALE_PARTICLES_SPRITE_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_sprite.frag.spv")
set(WHALE_PARTICLES_SPRITE_LIT_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_sprite_lit.vert.spv")
set(WHALE_PARTICLES_SPRITE_LIT_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_sprite_lit.frag.spv")
set(WHALE_PARTICLES_SPRITE_LIT_UMBRA_FRAG_SPV
    "${WHALE_SHADER_OUTPUT_DIR}/particles_sprite_lit_umbra.frag.spv")
set(WHALE_PARTICLES_MESH_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_mesh.vert.spv")
set(WHALE_PARTICLES_MESH_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_mesh.frag.spv")
set(WHALE_PARTICLES_RIBBON_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_ribbon.vert.spv")
set(WHALE_PARTICLES_RIBBON_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_ribbon.frag.spv")
set(WHALE_PARTICLES_LIGHT_VERT_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_light.vert.spv")
set(WHALE_CLOTH_SIM_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/cloth_sim.comp.spv")
set(WHALE_SPROUT_SCATTER_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/sprout_scatter.comp.spv")
set(WHALE_PARTICLES_LIGHT_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/particles_light.frag.spv")
# Skeletal skin cache compute pass.
set(WHALE_GPU_SKIN_COMP_SPV "${WHALE_SHADER_OUTPUT_DIR}/gpu_skin_cache.comp.spv")

set(WHALE_GLSL_COMMON_DEPENDS
    "${WHALE_GLSL_INCLUDE}/atmosphere.glsl"
    "${WHALE_GLSL_INCLUDE}/atmosphere_multiscatter.glsl"
    "${WHALE_GLSL_INCLUDE}/brdf.glsl"
    "${WHALE_GLSL_INCLUDE}/cloud_field.glsl"
    "${WHALE_GLSL_INCLUDE}/cloud_noise.glsl"
    "${WHALE_GLSL_INCLUDE}/cloud_shadow.glsl"
    "${WHALE_GLSL_INCLUDE}/cloud_sky_ao.glsl"
    "${WHALE_GLSL_INCLUDE}/face.glsl"
    "${WHALE_GLSL_INCLUDE}/glint.glsl"
    "${WHALE_GLSL_INCLUDE}/glint_surface.glsl"
    "${WHALE_GLSL_INCLUDE}/ibl.glsl"
    "${WHALE_GLSL_INCLUDE}/layered.glsl"
    "${WHALE_GLSL_INCLUDE}/lightmap.glsl"
    "${WHALE_GLSL_INCLUDE}/lobe.glsl"
    "${WHALE_GLSL_INCLUDE}/local_shadow.glsl"
    "${WHALE_GLSL_INCLUDE}/material.glsl"
    "${WHALE_GLSL_INCLUDE}/octahedral.glsl"
    "${WHALE_GLSL_INCLUDE}/pcss_common.glsl"
    "${WHALE_GLSL_INCLUDE}/shadow.glsl"
    "${WHALE_GLSL_INCLUDE}/skin_cache.glsl"
    "${WHALE_GLSL_INCLUDE}/skinning.glsl"
    "${WHALE_GLSL_INCLUDE}/sky.glsl"
    "${WHALE_GLSL_INCLUDE}/volumetric_cloud_march.glsl"
    "${WHALE_GLSL_INCLUDE}/toon.glsl"
    "${WHALE_GLSL_INCLUDE}/vtex.glsl"
    "${WHALE_GLSL_INCLUDE}/particles_common.glsl"
    "${WHALE_GLSL_INCLUDE}/mesh_sdf.glsl"
    "${WHALE_GLSL_INCLUDE}/cloud_slab.glsl"
    "${WHALE_GLSL_INCLUDE}/noise.glsl"
    "${WHALE_GLSL_INCLUDE}/sky_gradient.glsl"
    "${WHALE_GLSL_INCLUDE}/particle_flow.glsl"
    "${WHALE_GLSL_INCLUDE}/water.glsl"
)

# Transitive closure of a shader's #include "..." directives, resolved under
# shaders/glsl/include. Every compile rule must depend on the files the compiler
# actually reads: a hand-maintained list cannot stay complete, and a missing entry
# leaves the previous SPIR-V on disk with no reason to rebuild it, so a module
# silently disagrees with the source and its CPU oracle while every file looks
# current. Computed once per source at configure time, so a new include is picked
# up by re-running CMake with no further bookkeeping. The shared common list above
# stays, so a module reading a path this scan cannot resolve still rebuilds when
# those files change.
function(whale_shader_include_closure source out_var)
    set(pending "${source}")
    set(seen "")
    set(front 0)
    list(LENGTH pending pending_length)
    while(pending_length GREATER front)
        list(GET pending ${front} current)
        math(EXPR front "${front} + 1")
        list(LENGTH pending pending_length)
        file(STRINGS "${current}" include_lines REGEX "#include")
        foreach(include_line IN LISTS include_lines)
            if(include_line MATCHES "#include[ \t]*\"([^\"]+)\"")
                set(candidate "${WHALE_GLSL_INCLUDE}/${CMAKE_MATCH_1}")
                if(EXISTS "${candidate}")
                    list(FIND seen "${candidate}" known)
                    if(known LESS 0)
                        list(APPEND seen "${candidate}")
                        list(APPEND pending "${candidate}")
                    endif()
                endif()
            endif()
        endforeach()
    endwhile()
    set(${out_var} "${seen}" PARENT_SCOPE)
endfunction()

function(whale_compile_shader output source)
    get_filename_component(output_dir "${output}" DIRECTORY)
    whale_shader_include_closure("${source}" include_closure)
    add_custom_command(
        OUTPUT "${output}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${output_dir}"
        COMMAND "${WHALE_GLSLC}" -V --target-env vulkan1.2 "-I${WHALE_GLSL_INCLUDE}"
                ${ARGN} "${source}" -o "${output}"
        DEPENDS "${source}" ${WHALE_GLSL_COMMON_DEPENDS} ${include_closure}
        COMMENT "Compiling ${source}"
        VERBATIM
    )
endfunction()

whale_compile_shader("${WHALE_PBR_VERT_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.vert")
whale_compile_shader("${WHALE_PBR_BATCH_VERT_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.vert"
                   -DINSTANCED=1 -DINSTANCE_MATERIAL=1)
whale_compile_shader("${WHALE_PBR_SKIN_VERT_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.vert"
                   -DSKINNING=1)
whale_compile_shader("${WHALE_PBR_SKIN_CACHE_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.vert"
                   -DSKIN_CACHE=1 -DWHALE_SKIN_CACHE_SET=4)
whale_compile_shader("${WHALE_PBR_SKIN_CACHE_GBUFFER_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.vert"
                   -DSKIN_CACHE=1 -DWHALE_SKIN_CACHE_SET=2)
# Instanced cell proxies: per-instance model matrix on vertex buffer binding 1.
whale_compile_shader("${WHALE_PBR_INSTANCED_VERT_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.vert"
                   -DINSTANCED=1)
whale_compile_shader("${WHALE_FACE_VERT_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/face.vert")
whale_compile_shader("${WHALE_FACE_SKIN_VERT_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/face.vert"
                   -DSKINNING=1)
whale_compile_shader("${WHALE_FACE_FRAG_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/face.frag")
whale_compile_shader("${WHALE_FACE_DOUBLE_FRAG_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/face.frag"
                   -DDOUBLE_SIDED=1)
whale_compile_shader("${WHALE_FULLSCREEN_VERT_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/fullscreen.vert")
whale_compile_shader("${WHALE_TONEMAP_FRAG_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/tonemap.frag")
whale_compile_shader("${WHALE_SKY_FRAG_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/sky.frag")
whale_compile_shader("${WHALE_ATMOSPHERE_TRANSMITTANCE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/atmosphere_transmittance.frag")
whale_compile_shader("${WHALE_ATMOSPHERE_SKYVIEW_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/atmosphere_skyview.frag")
whale_compile_shader("${WHALE_ATMOSPHERE_MULTISCATTER_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/atmosphere_multiscatter.comp")
whale_compile_shader("${WHALE_VOLUMETRIC_FOG_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/volumetric_fog.comp")
whale_compile_shader("${WHALE_FOG_COMPOSITE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/fog_composite.frag")
whale_compile_shader("${WHALE_SHADER_OUTPUT_DIR}/lfv_splat.comp.spv"
                    "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/lfv_splat.comp")
whale_compile_shader("${WHALE_SHADER_OUTPUT_DIR}/hlod_merge.comp.spv"
                     "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/hlod_merge.comp")
whale_compile_shader("${WHALE_VOLUMETRIC_CLOUD_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/volumetric_cloud.comp")
whale_compile_shader("${WHALE_VOLUMETRIC_CLOUD_PER_SAMPLE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/volumetric_cloud_per_sample.comp")
whale_compile_shader("${WHALE_VOLUMETRIC_CLOUD_SECOND_LIGHT_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/volumetric_cloud_second_light.comp")
whale_compile_shader("${WHALE_VOLUMETRIC_CLOUD_COMPOSITE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/volumetric_cloud_composite.frag")
whale_compile_shader("${WHALE_CLOUD_SHADOW_MAP_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/cloud_shadow_map.comp")
whale_compile_shader("${WHALE_CLOUD_SHADOW_FILTER_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/cloud_shadow_filter.comp")
whale_compile_shader("${WHALE_CLOUD_SHADOW_TEMPORAL_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/cloud_shadow_temporal.comp")
whale_compile_shader("${WHALE_CLOUD_SKY_AO_FILTER_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/cloud_sky_ao_filter.comp")
whale_compile_shader("${WHALE_IBL_SKY_FRAG_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/ibl_sky.frag")
whale_compile_shader("${WHALE_IBL_IRRADIANCE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/ibl_irradiance.frag")
whale_compile_shader("${WHALE_IBL_PREFILTER_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/ibl_prefilter.frag")
whale_compile_shader("${WHALE_IBL_BRDF_FRAG_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/ibl_brdf.frag")
whale_compile_shader("${WHALE_SHADOW_DEPTH_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/shadow_depth.vert")
whale_compile_shader("${WHALE_SHADOW_DEPTH_UMBRA_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/shadow_depth.vert" -DUMBRA=1)
whale_compile_shader("${WHALE_SHADOW_DEPTH_SKIN_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/shadow_depth.vert" -DSKINNING=1)
whale_compile_shader("${WHALE_SHADOW_DEPTH_INSTANCED_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/shadow_depth.vert" -DINSTANCED=1)
whale_compile_shader("${WHALE_SHADOW_DEPTH_UMBRA_SKIN_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/shadow_depth.vert"
                   -DUMBRA=1 -DSKINNING=1)
whale_compile_shader("${WHALE_SHADOW_DEPTH_SKIN_CACHE_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/shadow_depth.vert"
                   -DSKIN_CACHE=1 -DWHALE_SKIN_CACHE_SET=2)
whale_compile_shader("${WHALE_SHADOW_DEPTH_UMBRA_SKIN_CACHE_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/shadow_depth.vert"
                   -DUMBRA=1 -DSKIN_CACHE=1 -DWHALE_SKIN_CACHE_SET=2)
whale_compile_shader("${WHALE_SHADOW_DEPTH_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/shadow_depth.frag")
whale_compile_shader("${WHALE_SHADOW_DEBUG_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/shadow_debug.frag")
whale_compile_shader("${WHALE_OUTLINE_EDGE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/outline_edge.frag")
whale_compile_shader("${WHALE_OUTLINE_MASK_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/outline_mask.frag")
whale_compile_shader("${WHALE_DECAL_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/decal.vert")
whale_compile_shader("${WHALE_DECAL_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/decal.frag")
whale_compile_shader("${WHALE_BLOOM_SETUP_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/bloom_setup.frag")
whale_compile_shader("${WHALE_BLOOM_DOWN_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/bloom_down.frag")
whale_compile_shader("${WHALE_BLOOM_UP_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/bloom_up.frag")
whale_compile_shader("${WHALE_LUMINANCE_FIRST_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/luminance_first.frag")
whale_compile_shader("${WHALE_LUMINANCE_REDUCE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/luminance_reduce.frag")
whale_compile_shader("${WHALE_EXPOSURE_ADAPT_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/exposure_adapt.frag")
whale_compile_shader("${WHALE_EXPOSURE_HISTOGRAM_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/exposure_histogram.comp")
whale_compile_shader("${WHALE_EXPOSURE_PERCENTILE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/exposure_percentile.comp")
whale_compile_shader("${WHALE_TAA_RESOLVE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/taa_resolve.frag")
whale_compile_shader("${WHALE_UI_COMPOSITE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/ui_composite.frag")
# R1 deferred path: GBuffer MRT fragment and the fullscreen lighting compute.
whale_compile_shader("${WHALE_GBUFFER_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/gbuffer.frag")
whale_compile_shader("${WHALE_GBUFFER_ALPHA_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/gbuffer.frag"
                   -DALPHA_MASK=1)
whale_compile_shader("${WHALE_GBUFFER_VTEX_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/gbuffer.frag"
                   -DVIRTUAL_TEXTURE=1 -DVTEX_SET=2)
whale_compile_shader("${WHALE_GBUFFER_BINDLESS_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/gbuffer.frag"
                   -DBINDLESS=1)
whale_compile_shader("${WHALE_GBUFFER_BINDLESS_VTEX_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/gbuffer.frag"
                   -DBINDLESS=1 -DVIRTUAL_TEXTURE=1 -DVTEX_SET=2)
whale_compile_shader("${WHALE_DEFERRED_LIGHT_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/deferred_light.comp")
whale_compile_shader("${WHALE_DEFERRED_LIGHT_UMBRA_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/deferred_light.comp" -DUMBRA=1)
# Lux stochastic many-light pass, resolve, and demo orbs.
whale_compile_shader("${WHALE_LUX_LIGHTING_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/lux_lighting.comp")
whale_compile_shader("${WHALE_LUX_RESOLVE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/lux_resolve.comp")
whale_compile_shader("${WHALE_LUX_ORB_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/lux_orb.vert")
whale_compile_shader("${WHALE_LUX_ORB_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/lux_orb.frag")
# R2 cluster light assignment compute.
whale_compile_shader("${WHALE_CLUSTER_LIGHT_ASSIGN_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/cluster_light_assign.comp")
# R11 Strata cluster cut + indirect argument compaction.
whale_compile_shader("${WHALE_STRATA_CULL_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_cull.comp")
whale_compile_shader("${WHALE_SCENE_CULL_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/scene_cull.comp")
whale_compile_shader("${WHALE_STRATA_GEOMETRY_ARGS_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_geometry_args.comp")
whale_compile_shader("${WHALE_STRATA_GEOMETRY_DECODE_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_geometry_decode.comp")
whale_compile_shader("${WHALE_STRATA_GEOMETRY_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_geometry.vert")
whale_compile_shader("${WHALE_STRATA_GEOMETRY_SKIN_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_geometry.vert"
                   -DSKINNING=1)
# v2 opt-in: previous-frame palette for skinned page velocity. Descriptor/sample
# wiring is not enabled yet; this permutation is compiled so parity tests can
# compare the shader math with the CPU prev_skin_palette reference.
whale_compile_shader("${WHALE_SHADER_OUTPUT_DIR}/strata_geometry_prev_palette.vert.spv"
                    "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_geometry.vert"
                    -DSKINNING=1 -DWHALE_PREV_PALETTE=1)
whale_compile_shader("${WHALE_STRATA_HZB_BUILD_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_hzb_build.comp")
# R11c Strata software raster: clear, depth/id raster, debug resolve and preview composite.
whale_compile_shader("${WHALE_STRATA_SW_CLEAR_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_clear.comp")
whale_compile_shader("${WHALE_STRATA_SW_RASTER_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_raster.comp"
                   -DSTRATA_SW_ALPHA_TEXTURED=0)
whale_compile_shader("${WHALE_STRATA_SW_RASTER_TEXTURED_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_raster.comp"
                   -DSTRATA_SW_ALPHA_TEXTURED=1)
whale_compile_shader("${WHALE_STRATA_SW_RESOLVE_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_resolve.comp")
# The accumulation module has two permutations: the shipped default reads only
# the material table, and the textured one (STRATA_SW_OIT_TEXTURED=1) also binds
# the sampled texture array so a transparent layer can carry albedo/alpha
# textures. StrataSwPass picks the textured permutation only when the device
# supports descriptor indexing and textures were uploaded.
whale_compile_shader("${WHALE_STRATA_SW_OIT_ACCUM_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_oit_accum.comp"
                   -DSTRATA_SW_OIT_TEXTURED=0)
whale_compile_shader("${WHALE_STRATA_SW_OIT_ACCUM_TEXTURED_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_oit_accum.comp"
                   -DSTRATA_SW_OIT_TEXTURED=1)
whale_compile_shader("${WHALE_STRATA_SW_OIT_RESOLVE_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_oit_resolve.comp")
# The exact-ordering permutation, same two accumulation permutations as the weighted one.
whale_compile_shader("${WHALE_STRATA_SW_OIT_EXACT_ACCUM_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_oit_exact_accum.comp"
                   -DSTRATA_SW_OIT_TEXTURED=0)
whale_compile_shader("${WHALE_STRATA_SW_OIT_EXACT_ACCUM_TEXTURED_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_oit_exact_accum.comp"
                   -DSTRATA_SW_OIT_TEXTURED=1)
whale_compile_shader("${WHALE_STRATA_SW_OIT_EXACT_RESOLVE_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_oit_exact_resolve.comp")
whale_compile_shader("${WHALE_STRATA_SW_PREVIEW_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_preview.vert")
whale_compile_shader("${WHALE_STRATA_SW_PREVIEW_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_preview.frag")
whale_compile_shader("${WHALE_STRATA_SW_GBUFFER_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_gbuffer.vert")
whale_compile_shader("${WHALE_STRATA_SW_GBUFFER_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_gbuffer.frag"
                   -DSTRATA_SW_TEXTURED=1)
whale_compile_shader("${WHALE_STRATA_SW_GBUFFER_UNTEXTURED_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/strata_sw_gbuffer.frag"
                   -DSTRATA_SW_TEXTURED=0)
whale_compile_shader("${WHALE_LANDSCAPE_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/landscape.vert")
whale_compile_shader("${WHALE_LANDSCAPE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/landscape.frag")
whale_compile_shader("${WHALE_FOLIAGE_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/foliage.vert")
whale_compile_shader("${WHALE_FOLIAGE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/foliage.frag")
whale_compile_shader("${WHALE_WATER_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/water.vert")
whale_compile_shader("${WHALE_WATER_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/water.frag")
whale_compile_shader("${WHALE_LANDSCAPE_SKY_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/landscape_sky.frag")
whale_compile_shader("${WHALE_LANDSCAPE_POST_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/landscape_post.frag")
whale_compile_shader("${WHALE_SSAO_COMP_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/ssao.comp")
whale_compile_shader("${WHALE_SSAO_BLUR_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/ssao_blur.comp")
whale_compile_shader("${WHALE_GLINT_PROBE_TRACE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_probe_trace.comp")
whale_compile_shader("${WHALE_GLINT_PROBE_UPDATE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_probe_update.comp")
whale_compile_shader("${WHALE_GLINT_PROBE_BORDER_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_probe_border.comp")
whale_compile_shader("${WHALE_GLINT_PROBE_BOUNDS_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_probe_bounds.comp")
whale_compile_shader("${WHALE_GLINT_SURFACE_CAPTURE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_surface_capture.comp")
whale_compile_shader("${WHALE_GLINT_SURFACE_MIP_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_surface_mip.comp")
whale_compile_shader("${WHALE_GLINT_SURFACE_LIGHT_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_surface_light.comp")
whale_compile_shader("${WHALE_GLINT_SURFACE_PROBE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_surface_probe.comp")
whale_compile_shader("${WHALE_GLINT_SURFACE_INTEGRATE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_surface_integrate.comp")
whale_compile_shader("${WHALE_GLINT_SURFACE_DENOISE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_surface_denoise.comp")
# Second-bounce radiosity (--glint-bounce2).
whale_compile_shader("${WHALE_GLINT_SURFACE_BOUNCE2_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_surface_bounce2.comp")
whale_compile_shader("${WHALE_GLINT_HZB_BUILD_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_hzb_build.comp")
whale_compile_shader("${WHALE_GLINT_REFLECTION_TRACE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_reflection_trace.comp")
whale_compile_shader("${WHALE_GLINT_REFLECTION_DENOISE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_reflection_denoise.comp")
whale_compile_shader("${WHALE_GLINT_SURFACE_COMPOSITE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/glint_surface_composite.comp")
whale_compile_shader("${WHALE_SSR_TRACE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/ssr_trace.comp")
whale_compile_shader("${WHALE_SSR_TEMPORAL_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/ssr_temporal.comp")
whale_compile_shader("${WHALE_SSR_RESOLVE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/ssr_resolve.frag")
# Ray-traced effect passes (lane A).
whale_compile_shader("${WHALE_RT_SHADOW_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/rt_shadow.comp")
whale_compile_shader("${WHALE_RT_REFLECTION_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/rt_reflection.comp")
whale_compile_shader("${WHALE_RT_COMPOSITE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/rt_composite.frag")
whale_compile_shader("${WHALE_SCREEN_SPACE_COMPOSITE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/screen_space_composite.frag")
whale_compile_shader("${WHALE_PLANAR_REFLECTION_PREFILTER_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/planar_reflection_prefilter.frag")
whale_compile_shader("${WHALE_PLANAR_REFLECTION_COMPOSITE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/planar_reflection_composite.frag")
whale_compile_shader("${WHALE_LIGHTMAP_APPLY_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/lightmap_apply.comp")
whale_compile_shader("${WHALE_LIGHTMAP_UV_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/lightmap_uv.vert")
whale_compile_shader("${WHALE_LIGHTMAP_UV_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/lightmap_uv.frag")
whale_compile_shader("${WHALE_POST_MOTION_BLUR_TILE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/post_motion_blur_tile.frag")
whale_compile_shader("${WHALE_POST_MOTION_BLUR_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/post_motion_blur.frag")
whale_compile_shader("${WHALE_POST_DOF_COC_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/post_dof_coc.frag")
whale_compile_shader("${WHALE_POST_DOF_GATHER_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/post_dof_gather.frag")
whale_compile_shader("${WHALE_POST_DOF_COMPOSITE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/post_dof_composite.frag")
whale_compile_shader("${WHALE_POST_GRADE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/post_grade.frag")
whale_compile_shader("${WHALE_RIVET_RESOLVE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/rivet_resolve.frag")
whale_compile_shader("${WHALE_RIVET_UPSCALE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/rivet_upscale.frag")
whale_compile_shader("${WHALE_RIVET_SHARPEN_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/rivet_sharpen.frag")
whale_compile_shader("${WHALE_SPROUT_TREE_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/sprout/shaders/sprout_tree.vert")
whale_compile_shader("${WHALE_SPROUT_TREE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/sprout/shaders/sprout_tree.frag")
whale_compile_shader("${WHALE_VTEX_FEEDBACK_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/vtex_feedback.comp")
whale_compile_shader("${WHALE_VTEX_DEBUG_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/vtex_debug.frag")
# GPU particles.
whale_compile_shader("${WHALE_PARTICLES_SPAWN_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_spawn.comp")
whale_compile_shader("${WHALE_PARTICLES_UPDATE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_update.comp")
whale_compile_shader("${WHALE_PARTICLES_CLEAR_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_clear.comp")
whale_compile_shader("${WHALE_PARTICLES_RESET_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_reset.comp")
whale_compile_shader("${WHALE_PARTICLES_SORT_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_sort.comp")
whale_compile_shader("${WHALE_PARTICLES_FINALIZE_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_finalize.comp")
whale_compile_shader("${WHALE_PARTICLES_ARGS_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_args.comp")
# Opt-in GPU narrow-band SDF build (EmberSettings::sdf_narrow_band_gpu_build).
# EmberPass dispatches this module to build the collision band on the device; the
# tests compile the same shipping module into bin/test_shaders, so one module has
# exactly one rule per output directory.
whale_compile_shader("${WHALE_MESH_SDF_NARROW_BUILD_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/mesh_sdf_narrow_build.comp")
whale_compile_shader("${WHALE_MESH_SDF_DENSE_BUILD_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/mesh_sdf_dense_build.comp")
whale_compile_shader("${WHALE_PARTICLES_SPRITE_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_sprite.vert")
whale_compile_shader("${WHALE_PARTICLES_SPRITE_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_sprite.frag")
# Lit sprite permutations: the same source with the shading block enabled.
whale_compile_shader("${WHALE_PARTICLES_SPRITE_LIT_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_sprite.vert"
                   -DWHALE_PARTICLE_LIT=1)
whale_compile_shader("${WHALE_PARTICLES_SPRITE_LIT_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_sprite.frag"
                   -DWHALE_PARTICLE_LIT=1)
whale_compile_shader("${WHALE_PARTICLES_SPRITE_LIT_UMBRA_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_sprite.frag"
                   -DWHALE_PARTICLE_LIT=1 -DWHALE_PARTICLE_UMBRA=1)
whale_compile_shader("${WHALE_PARTICLES_MESH_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_mesh.vert")
whale_compile_shader("${WHALE_PARTICLES_MESH_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_mesh.frag")
whale_compile_shader("${WHALE_PARTICLES_RIBBON_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_ribbon.vert")
whale_compile_shader("${WHALE_PARTICLES_RIBBON_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_ribbon.frag")
whale_compile_shader("${WHALE_PARTICLES_LIGHT_VERT_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_light.vert")
whale_compile_shader("${WHALE_PARTICLES_LIGHT_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/particles_light.frag")
# Skeletal skin cache.
whale_compile_shader("${WHALE_GPU_SKIN_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/gpu_skin_cache.comp")
whale_compile_shader("${WHALE_CLOTH_SIM_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/cloth_sim.comp")
whale_compile_shader("${WHALE_SPROUT_SCATTER_COMP_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/sprout_scatter.comp")

# 0-15 are the pre-lane permutations. 16-31 repeat each base key with MATERIAL_LOBES enabled;
# ShaderLibrary maps any of the four lobe feature bits to that one family.
set(WHALE_PBR_FRAG_SPVS "")
set(WHALE_PBR_UMBRA_FRAG_SPVS "")
set(WHALE_PBR_BINDLESS_FRAG_SPVS "")
set(WHALE_PBR_BINDLESS_UMBRA_FRAG_SPVS "")
set(WHALE_PBR_BINDLESS_VTEX_FRAG_SPVS "")
set(WHALE_PBR_BINDLESS_VTEX_UMBRA_FRAG_SPVS "")
set(WHALE_PBR_BATCH_FRAG_SPVS "")
foreach(permutation RANGE 0 31)
    set(base "${permutation}")
    set(lobe_definition "")
    if(permutation GREATER_EQUAL 16)
        math(EXPR base "${permutation} - 16")
        set(lobe_definition "-DMATERIAL_LOBES=1")
    endif()
    math(EXPR use_alpha "${base} & 1")
    math(EXPR use_normal "${base} & 2")
    math(EXPR use_double "${base} & 4")
    math(EXPR use_toon "${base} & 8")
    set(definitions "${lobe_definition}")
    if(use_alpha)
        list(APPEND definitions "-DALPHA_MASK=1")
    endif()
    if(use_normal)
        list(APPEND definitions "-DNORMAL_MAP=1")
    endif()
    if(use_double)
        list(APPEND definitions "-DDOUBLE_SIDED=1")
    endif()
    if(use_toon)
        list(APPEND definitions "-DTOON=1")
    endif()
    set(output "${WHALE_SHADER_OUTPUT_DIR}/pbr.${permutation}.frag.spv")
    list(APPEND WHALE_PBR_FRAG_SPVS "${output}")
    whale_compile_shader("${output}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.frag"
                       ${definitions})
    # Paged shadow receiver permutation lives beside the default fragments in a subdirectory so
    # a second ShaderLibrary can select it without touching the default module names.
    set(umbra_output "${WHALE_SHADER_OUTPUT_DIR}/umbra/pbr.${permutation}.frag.spv")
    list(APPEND WHALE_PBR_UMBRA_FRAG_SPVS "${umbra_output}")
    whale_compile_shader("${umbra_output}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.frag"
                       -DUMBRA=1 ${definitions})
    # Bindless material-texture permutation. Kept in its own directory so the sample's bindless
    # ShaderLibrary can select it without changing any fallback module name.
    set(bindless_output "${WHALE_SHADER_OUTPUT_DIR}/bindless/pbr.${permutation}.frag.spv")
    list(APPEND WHALE_PBR_BINDLESS_FRAG_SPVS "${bindless_output}")
    whale_compile_shader("${bindless_output}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.frag"
                       -DBINDLESS=1 ${definitions})
    # Bindless + paged shadow receiver. Set 3 is the UMBRA receiver layout, set 4 stays empty
    # and the shared material array keeps set 5.
    set(bindless_umbra_output
        "${WHALE_SHADER_OUTPUT_DIR}/bindless_umbra/pbr.${permutation}.frag.spv")
    list(APPEND WHALE_PBR_BINDLESS_UMBRA_FRAG_SPVS "${bindless_umbra_output}")
    whale_compile_shader("${bindless_umbra_output}"
                       "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.frag"
                       -DBINDLESS=1 -DUMBRA=1 ${definitions})
    # Bindless + virtual texture. Set 4 resolves the virtual product; normal/ORM/emissive
    # still sample the bindless array at set 5.
    set(bindless_vtex_output
        "${WHALE_SHADER_OUTPUT_DIR}/bindless_vtex/pbr.${permutation}.frag.spv")
    list(APPEND WHALE_PBR_BINDLESS_VTEX_FRAG_SPVS "${bindless_vtex_output}")
    whale_compile_shader("${bindless_vtex_output}"
                       "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.frag"
                       -DBINDLESS=1 -DVIRTUAL_TEXTURE=1 ${definitions})
    # Bindless + virtual texture + paged shadows: both extra sets are live, so the sample
    # selects this family only when --bindless --vtex --umbra all resolve.
    set(bindless_vtex_umbra_output
        "${WHALE_SHADER_OUTPUT_DIR}/bindless_vtex_umbra/pbr.${permutation}.frag.spv")
    list(APPEND WHALE_PBR_BINDLESS_VTEX_UMBRA_FRAG_SPVS "${bindless_vtex_umbra_output}")
    whale_compile_shader("${bindless_vtex_umbra_output}"
                       "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.frag"
                       -DBINDLESS=1 -DVIRTUAL_TEXTURE=1 -DUMBRA=1 ${definitions})
    # GPU-driven batch family. The extra set is 8 (per-item material rows), and the vertex module
    # forwards gl_InstanceIndex as the row index, so this family is only ever drawn through the
    # `--scene-cull` indirect path.
    set(batch_output "${WHALE_SHADER_OUTPUT_DIR}/batch/pbr.${permutation}.frag.spv")
    list(APPEND WHALE_PBR_BATCH_FRAG_SPVS "${batch_output}")
    whale_compile_shader("${batch_output}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.frag"
                       -DBINDLESS=1 -DINSTANCE_MATERIAL=1 ${definitions})
endforeach()

# GPU-driven batch (`--scene-cull`): the deferred twin of batch/pbr.*.frag. The per-item material row
# arrives as flat varyings from pbr_batch.vert and the texture array keeps the GBuffer's set 3, so one
# indirect draw fills the GBuffer with items that have different materials.
set(WHALE_GBUFFER_BATCH_FRAG_SPV "${WHALE_SHADER_OUTPUT_DIR}/gbuffer_batch.frag.spv")
whale_compile_shader("${WHALE_GBUFFER_BATCH_FRAG_SPV}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/gbuffer.frag"
                   -DBINDLESS=1 -DINSTANCE_MATERIAL=1)

# Virtual-textured base-colour variant. The sample loads these through a second
# ShaderLibrary whose fragment prefix is "pbr_vtex" and whose pipeline layout
# adds the virtual texture descriptor set (set 4). The UMBRA half of the matrix
# uses the paged receiver at set 3, so the non-bindless VTEX+UMBRA reference and
# the bindless combined permutation resolve the same shadows.
set(WHALE_VTEX_PBR_FRAG_SPVS "")
set(WHALE_VTEX_UMBRA_PBR_FRAG_SPVS "")
foreach(permutation RANGE 0 31)
    set(base "${permutation}")
    set(lobe_definition "")
    if(permutation GREATER_EQUAL 16)
        math(EXPR base "${permutation} - 16")
        set(lobe_definition "-DMATERIAL_LOBES=1")
    endif()
    math(EXPR use_alpha "${base} & 1")
    math(EXPR use_normal "${base} & 2")
    math(EXPR use_double "${base} & 4")
    math(EXPR use_toon "${base} & 8")
    set(definitions "-DVIRTUAL_TEXTURE=1")
    if(lobe_definition)
        list(APPEND definitions "${lobe_definition}")
    endif()
    if(use_alpha)
        list(APPEND definitions "-DALPHA_MASK=1")
    endif()
    if(use_normal)
        list(APPEND definitions "-DNORMAL_MAP=1")
    endif()
    if(use_double)
        list(APPEND definitions "-DDOUBLE_SIDED=1")
    endif()
    if(use_toon)
        list(APPEND definitions "-DTOON=1")
    endif()
    set(output "${WHALE_SHADER_OUTPUT_DIR}/pbr_vtex.${permutation}.frag.spv")
    list(APPEND WHALE_VTEX_PBR_FRAG_SPVS "${output}")
    whale_compile_shader("${output}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.frag"
                       ${definitions})
    set(output_umbra "${WHALE_SHADER_OUTPUT_DIR}/pbr_vtex_umbra.${permutation}.frag.spv")
    list(APPEND WHALE_VTEX_UMBRA_PBR_FRAG_SPVS "${output_umbra}")
    whale_compile_shader("${output_umbra}" "${CMAKE_CURRENT_SOURCE_DIR}/../shaders/glsl/pbr.frag"
                       -DUMBRA=1 ${definitions})
endforeach()

add_custom_target(whale_shaders DEPENDS
    "${WHALE_VERT_SPV}"
    "${WHALE_FRAG_SPV}"
    "${WHALE_MESH_VERT_SPV}"
    "${WHALE_MESH_FRAG_SPV}"
    "${WHALE_PBR_VERT_SPV}"
    "${WHALE_PBR_SKIN_VERT_SPV}"
    "${WHALE_PBR_SKIN_CACHE_VERT_SPV}"
    "${WHALE_PBR_SKIN_CACHE_GBUFFER_VERT_SPV}"
    "${WHALE_PBR_INSTANCED_VERT_SPV}"
    "${WHALE_PBR_BATCH_VERT_SPV}"
    "${WHALE_FACE_VERT_SPV}"
    "${WHALE_FACE_SKIN_VERT_SPV}"
    "${WHALE_FACE_FRAG_SPV}"
    "${WHALE_FACE_DOUBLE_FRAG_SPV}"
    "${WHALE_FULLSCREEN_VERT_SPV}"
    "${WHALE_TONEMAP_FRAG_SPV}"
    "${WHALE_SKY_FRAG_SPV}"
    "${WHALE_ATMOSPHERE_MULTISCATTER_COMP_SPV}"
    "${WHALE_ATMOSPHERE_TRANSMITTANCE_FRAG_SPV}"
    "${WHALE_ATMOSPHERE_SKYVIEW_FRAG_SPV}"
    "${WHALE_VOLUMETRIC_FOG_COMP_SPV}"
    "${WHALE_FOG_COMPOSITE_FRAG_SPV}"
    "${WHALE_SHADER_OUTPUT_DIR}/hlod_merge.comp.spv"
    "${WHALE_SHADER_OUTPUT_DIR}/strata_geometry_prev_palette.vert.spv"
    "${WHALE_VOLUMETRIC_CLOUD_COMP_SPV}"
    "${WHALE_VOLUMETRIC_CLOUD_PER_SAMPLE_COMP_SPV}"
    "${WHALE_VOLUMETRIC_CLOUD_SECOND_LIGHT_COMP_SPV}"
    "${WHALE_VOLUMETRIC_CLOUD_COMPOSITE_FRAG_SPV}"
    "${WHALE_CLOUD_SHADOW_MAP_COMP_SPV}"
    "${WHALE_CLOUD_SHADOW_FILTER_COMP_SPV}"
    "${WHALE_CLOUD_SHADOW_TEMPORAL_COMP_SPV}"
    "${WHALE_CLOUD_SKY_AO_FILTER_COMP_SPV}"
    "${WHALE_IBL_SKY_FRAG_SPV}"
    "${WHALE_IBL_IRRADIANCE_FRAG_SPV}"
    "${WHALE_IBL_PREFILTER_FRAG_SPV}"
    "${WHALE_IBL_BRDF_FRAG_SPV}"
    "${WHALE_SHADOW_DEPTH_VERT_SPV}"
    "${WHALE_SHADOW_DEPTH_UMBRA_VERT_SPV}"
    "${WHALE_SHADOW_DEPTH_SKIN_VERT_SPV}"
    "${WHALE_SHADOW_DEPTH_INSTANCED_VERT_SPV}"
    "${WHALE_SHADOW_DEPTH_UMBRA_SKIN_VERT_SPV}"
    "${WHALE_SHADOW_DEPTH_SKIN_CACHE_VERT_SPV}"
    "${WHALE_SHADOW_DEPTH_UMBRA_SKIN_CACHE_VERT_SPV}"
    "${WHALE_SHADOW_DEPTH_FRAG_SPV}"
    "${WHALE_SHADOW_DEBUG_FRAG_SPV}"
    "${WHALE_OUTLINE_EDGE_FRAG_SPV}"
    "${WHALE_OUTLINE_MASK_FRAG_SPV}"
    "${WHALE_DECAL_VERT_SPV}"
    "${WHALE_DECAL_FRAG_SPV}"
    "${WHALE_BLOOM_SETUP_FRAG_SPV}"
    "${WHALE_BLOOM_DOWN_FRAG_SPV}"
    "${WHALE_BLOOM_UP_FRAG_SPV}"
    "${WHALE_LUMINANCE_FIRST_FRAG_SPV}"
    "${WHALE_LUMINANCE_REDUCE_FRAG_SPV}"
    "${WHALE_EXPOSURE_ADAPT_FRAG_SPV}"
    "${WHALE_EXPOSURE_HISTOGRAM_COMP_SPV}"
    "${WHALE_EXPOSURE_PERCENTILE_COMP_SPV}"
    "${WHALE_TAA_RESOLVE_FRAG_SPV}"
    "${WHALE_UI_COMPOSITE_FRAG_SPV}"
    "${WHALE_GBUFFER_FRAG_SPV}"
    "${WHALE_GBUFFER_ALPHA_FRAG_SPV}"
    "${WHALE_GBUFFER_BINDLESS_FRAG_SPV}"
    "${WHALE_GBUFFER_BINDLESS_VTEX_FRAG_SPV}"
    "${WHALE_GBUFFER_VTEX_FRAG_SPV}"
    "${WHALE_DEFERRED_LIGHT_COMP_SPV}"
    "${WHALE_DEFERRED_LIGHT_UMBRA_COMP_SPV}"
    "${WHALE_LUX_LIGHTING_COMP_SPV}"
    "${WHALE_LUX_RESOLVE_COMP_SPV}"
    "${WHALE_LUX_ORB_VERT_SPV}"
    "${WHALE_LUX_ORB_FRAG_SPV}"
    "${WHALE_CLUSTER_LIGHT_ASSIGN_SPV}"
    "${WHALE_STRATA_CULL_SPV}"
    "${WHALE_SCENE_CULL_SPV}"
    "${WHALE_STRATA_GEOMETRY_ARGS_SPV}"
    "${WHALE_STRATA_GEOMETRY_DECODE_SPV}"
    "${WHALE_STRATA_GEOMETRY_VERT_SPV}"
    "${WHALE_STRATA_GEOMETRY_SKIN_VERT_SPV}"
    "${WHALE_STRATA_HZB_BUILD_COMP_SPV}"
    "${WHALE_STRATA_SW_CLEAR_SPV}"
    "${WHALE_STRATA_SW_RASTER_SPV}"
    "${WHALE_STRATA_SW_RASTER_TEXTURED_SPV}"
    "${WHALE_STRATA_SW_RESOLVE_SPV}"
    "${WHALE_STRATA_SW_OIT_ACCUM_SPV}"
    "${WHALE_STRATA_SW_OIT_ACCUM_TEXTURED_SPV}"
    "${WHALE_STRATA_SW_OIT_RESOLVE_SPV}"
    "${WHALE_STRATA_SW_OIT_EXACT_ACCUM_SPV}"
    "${WHALE_STRATA_SW_OIT_EXACT_ACCUM_TEXTURED_SPV}"
    "${WHALE_STRATA_SW_OIT_EXACT_RESOLVE_SPV}"
    "${WHALE_STRATA_SW_PREVIEW_VERT_SPV}"
    "${WHALE_STRATA_SW_PREVIEW_FRAG_SPV}"
    "${WHALE_STRATA_SW_GBUFFER_VERT_SPV}"
    "${WHALE_STRATA_SW_GBUFFER_FRAG_SPV}"
    "${WHALE_STRATA_SW_GBUFFER_UNTEXTURED_FRAG_SPV}"
    "${WHALE_LANDSCAPE_VERT_SPV}"
    "${WHALE_LANDSCAPE_FRAG_SPV}"
    "${WHALE_FOLIAGE_VERT_SPV}"
    "${WHALE_FOLIAGE_FRAG_SPV}"
    "${WHALE_WATER_VERT_SPV}"
    "${WHALE_WATER_FRAG_SPV}"
    "${WHALE_LANDSCAPE_SKY_FRAG_SPV}"
    "${WHALE_LANDSCAPE_POST_FRAG_SPV}"
    "${WHALE_SSAO_COMP_SPV}"
    "${WHALE_SSAO_BLUR_COMP_SPV}"
    "${WHALE_SSR_TRACE_COMP_SPV}"
    "${WHALE_SSR_TEMPORAL_COMP_SPV}"
    "${WHALE_SSR_RESOLVE_FRAG_SPV}"
    "${WHALE_RT_SHADOW_COMP_SPV}"
    "${WHALE_RT_REFLECTION_COMP_SPV}"
    "${WHALE_RT_COMPOSITE_FRAG_SPV}"
    "${WHALE_SCREEN_SPACE_COMPOSITE_FRAG_SPV}"
    "${WHALE_PLANAR_REFLECTION_PREFILTER_FRAG_SPV}"
    "${WHALE_PLANAR_REFLECTION_COMPOSITE_FRAG_SPV}"
    "${WHALE_LIGHTMAP_APPLY_COMP_SPV}"
    "${WHALE_LIGHTMAP_UV_VERT_SPV}"
    "${WHALE_LIGHTMAP_UV_FRAG_SPV}"
    "${WHALE_GPU_SKIN_COMP_SPV}"
    "${WHALE_GLINT_PROBE_TRACE_COMP_SPV}"
    "${WHALE_GLINT_PROBE_UPDATE_COMP_SPV}"
    "${WHALE_GLINT_PROBE_BORDER_COMP_SPV}"
    "${WHALE_GLINT_PROBE_BOUNDS_COMP_SPV}"
    "${WHALE_GLINT_SURFACE_CAPTURE_COMP_SPV}"
    "${WHALE_GLINT_SURFACE_MIP_COMP_SPV}"
    "${WHALE_GLINT_SURFACE_LIGHT_COMP_SPV}"
    "${WHALE_GLINT_SURFACE_PROBE_COMP_SPV}"
    "${WHALE_GLINT_SURFACE_INTEGRATE_COMP_SPV}"
    "${WHALE_GLINT_SURFACE_DENOISE_COMP_SPV}"
    "${WHALE_GLINT_SURFACE_BOUNCE2_COMP_SPV}"
    "${WHALE_GLINT_HZB_BUILD_COMP_SPV}"
    "${WHALE_GLINT_REFLECTION_TRACE_COMP_SPV}"
    "${WHALE_GLINT_REFLECTION_DENOISE_COMP_SPV}"
    "${WHALE_GLINT_SURFACE_COMPOSITE_COMP_SPV}"
    "${WHALE_POST_MOTION_BLUR_TILE_FRAG_SPV}"
    "${WHALE_POST_MOTION_BLUR_FRAG_SPV}"
    "${WHALE_POST_DOF_COC_FRAG_SPV}"
    "${WHALE_POST_DOF_GATHER_FRAG_SPV}"
    "${WHALE_POST_DOF_COMPOSITE_FRAG_SPV}"
    "${WHALE_POST_GRADE_FRAG_SPV}"
    "${WHALE_RIVET_RESOLVE_FRAG_SPV}"
    "${WHALE_RIVET_UPSCALE_FRAG_SPV}"
    "${WHALE_RIVET_SHARPEN_FRAG_SPV}"
    "${WHALE_SPROUT_TREE_VERT_SPV}"
    "${WHALE_SPROUT_TREE_FRAG_SPV}"
    "${WHALE_VTEX_FEEDBACK_COMP_SPV}"
    "${WHALE_VTEX_DEBUG_FRAG_SPV}"
    "${WHALE_PARTICLES_SPAWN_COMP_SPV}"
    "${WHALE_PARTICLES_UPDATE_COMP_SPV}"
    "${WHALE_PARTICLES_CLEAR_COMP_SPV}"
    "${WHALE_PARTICLES_RESET_COMP_SPV}"
    "${WHALE_PARTICLES_SORT_COMP_SPV}"
    "${WHALE_PARTICLES_FINALIZE_COMP_SPV}"
    "${WHALE_PARTICLES_ARGS_COMP_SPV}"
    "${WHALE_MESH_SDF_NARROW_BUILD_COMP_SPV}"
    "${WHALE_MESH_SDF_DENSE_BUILD_COMP_SPV}"
    "${WHALE_PARTICLES_SPRITE_VERT_SPV}"
    "${WHALE_PARTICLES_SPRITE_FRAG_SPV}"
    "${WHALE_PARTICLES_SPRITE_LIT_VERT_SPV}"
    "${WHALE_PARTICLES_SPRITE_LIT_FRAG_SPV}"
    "${WHALE_PARTICLES_SPRITE_LIT_UMBRA_FRAG_SPV}"
    "${WHALE_PARTICLES_MESH_VERT_SPV}"
    "${WHALE_PARTICLES_MESH_FRAG_SPV}"
    "${WHALE_PARTICLES_RIBBON_VERT_SPV}"
    "${WHALE_PARTICLES_RIBBON_FRAG_SPV}"
    "${WHALE_PARTICLES_LIGHT_VERT_SPV}"
    "${WHALE_PARTICLES_LIGHT_FRAG_SPV}"
    "${WHALE_CLOTH_SIM_COMP_SPV}"
    "${WHALE_SPROUT_SCATTER_COMP_SPV}"
    ${WHALE_PBR_FRAG_SPVS}
    ${WHALE_PBR_UMBRA_FRAG_SPVS}
    ${WHALE_PBR_BINDLESS_FRAG_SPVS}
    ${WHALE_PBR_BINDLESS_UMBRA_FRAG_SPVS}
    ${WHALE_PBR_BINDLESS_VTEX_FRAG_SPVS}
    ${WHALE_PBR_BINDLESS_VTEX_UMBRA_FRAG_SPVS}
    ${WHALE_PBR_BATCH_FRAG_SPVS}
    ${WHALE_GBUFFER_BATCH_FRAG_SPV}
    ${WHALE_VTEX_PBR_FRAG_SPVS}
    ${WHALE_VTEX_UMBRA_PBR_FRAG_SPVS}
)

add_executable(whale_clear
    clear/main.cpp
)

add_executable(whale_framegraph
    framegraph/main.cpp
)

add_executable(whale_newgame
    newgame/main.cpp
)

add_executable(whale_mesh
    mesh/main.cpp
)

add_executable(whale_pbr
    pbr/main.cpp
    pbr/PbrOptions.cpp
    pbr/PbrBench.cpp
    pbr/PbrCapture.cpp
    pbr/PbrStrataSoftware.cpp
    pbr/PbrPipelines.cpp
    pbr/PbrVirtualTexturing.cpp
    pbr/PbrGBuffer.cpp
    pbr/PbrLux.cpp
    pbr/PbrSceneComposite.cpp
    pbr/PbrDecalAtlas.cpp
    pbr/PbrDescriptorLayouts.cpp
    pbr/PbrDecals.cpp
    pbr/PbrCharacterDemo.cpp
    pbr/PbrClothDemo.cpp
    pbr/PbrDemoScenes.cpp
    pbr/PbrPost.cpp
    pbr/PbrScreenSpace.cpp
    pbr/PbrShadowDebug.cpp
    pbr/PbrAtmosphere.cpp
    pbr/PbrClouds.cpp
    pbr/PbrCloudShadows.cpp
    pbr/PbrCloudSkyAO.cpp
    pbr/PbrMultiScatter.cpp
    pbr/PbrSkyLight.cpp

    pbr/PbrCamera.cpp
    pbr/PbrLocalFog.cpp
    pbr/PbrRuntimeState.cpp
    pbr/PbrSamplers.cpp
    pbr/PbrEmber.cpp
    pbr/PbrGlint.cpp
    pbr/PbrMeshes.cpp
    pbr/PbrTextures.cpp
    pbr/PbrStrataAb.cpp
    pbr/PbrSsrReadback.cpp
    pbr/PbrBenchmark.cpp
    pbr/PbrSceneTypes.cpp
    pbr/PbrCullSetup.cpp
    pbr/PbrStrataSetup.cpp
    pbr/PbrSceneBuilder.cpp
    pbr/PbrSceneContent.cpp
    pbr/PbrUmbraSetup.cpp
    pbr/PbrAssetPipeline.cpp
    pbr/PbrSceneCull.cpp
)

add_executable(whale_visage_demo
    visage/main.cpp
    visage/VisageScene.cpp
)

# CPU-only perceptual gate tool: compares a golden PNG against a capture,
# measures flicker/ghosting, writes JSON, and exits non-zero on a gate failure.
add_executable(whale_visual_diff
    visual-diff/main.cpp
)

# The R1 deferred smoke test in whale_tests spawns this sample. tests/ is added before samples/,
# so the dependency and path define are declared here where the target exists.
if(TARGET whale_tests)
    add_dependencies(whale_tests whale_pbr)
    if(WHALE_SHARED_PATHS)
        # Relative to the CTest working directory (build/<preset>/tests) so the
        # ccache key is worktree-independent.
        file(RELATIVE_PATH _whale_pbr_rel
            "${CMAKE_BINARY_DIR}/tests" "${CMAKE_BINARY_DIR}/bin")
        target_compile_definitions(whale_tests PRIVATE
            "WHALE_PBR_PATH=\"${_whale_pbr_rel}/$<TARGET_FILE_NAME:whale_pbr>\"")
    else()
        target_compile_definitions(whale_tests PRIVATE
            "WHALE_PBR_PATH=\"$<TARGET_FILE:whale_pbr>\"")
    endif()
endif()
add_executable(whale_input_sample
    input/main.cpp
)
set_target_properties(whale_input_sample PROPERTIES OUTPUT_NAME whale_input)

# A1 Cadence offline demo. It needs no window, device, or shader: the same
# binary runs headless in CI and writes a WAV for inspection.
add_executable(whale_audio_graph_demo
    audio-graph/main.cpp
)
set_target_properties(whale_audio_graph_demo PROPERTIES OUTPUT_NAME whale_audio_graph)
target_link_libraries(whale_audio_graph_demo PRIVATE whale_audio_graph)

add_executable(whale_editor
    editor/main.cpp
)

add_executable(whale_game
    game/main.cpp
)

# The Mosaic draw-frame smoke test spawns the game sample with --dump-frame.
if(TARGET whale_tests)
    add_dependencies(whale_tests whale_game)
    if(WHALE_SHARED_PATHS)
        file(RELATIVE_PATH _whale_game_rel
            "${CMAKE_BINARY_DIR}/tests" "${CMAKE_BINARY_DIR}/bin")
        target_compile_definitions(whale_tests PRIVATE
            "WHALE_GAME_PATH=\"${_whale_game_rel}/$<TARGET_FILE_NAME:whale_game>\"")
    else()
        target_compile_definitions(whale_tests PRIVATE
            "WHALE_GAME_PATH=\"$<TARGET_FILE:whale_game>\"")
    endif()
endif()

add_executable(whale_landscape
    landscape/main.cpp
)

add_executable(whale_sprout_sample
    sprout/main.cpp
)
set_target_properties(whale_sprout_sample PROPERTIES OUTPUT_NAME whale_sprout)

# Facet retained-UI demo: HUD, pause menu, animation, data binding and the
# versioned .whaleui asset, painted through engine/ui.
add_executable(whale_facet_demo
    facet/main.cpp
)

if(WHALE_BUILD_SCRIPTING)
    find_program(WHALE_DOTNET_EXECUTABLE
        NAMES dotnet dotnet.exe
        HINTS
            "$ENV{DOTNET_ROOT}"
            "C:/Program Files/dotnet"
            "C:/Program Files (x86)/dotnet"
            "/usr/share/dotnet"
            "/usr/lib/dotnet"
            "/usr/local/share/dotnet"
        DOC "dotnet host used to build the script-game sample assembly"
    )
    if(NOT WHALE_DOTNET_EXECUTABLE)
        message(FATAL_ERROR
            "WHALE_BUILD_SCRIPTING=ON but no dotnet executable was found for samples/script-game.")
    endif()

    add_executable(whale_script_game
        script-game/main.cpp
    )

    set(WHALE_SCRIPT_GAME_SCRIPT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/script-game/Script")
    set(WHALE_SCRIPT_GAME_MANAGED_DIR "${CMAKE_BINARY_DIR}/managed/ScriptGame")
    set(WHALE_SCRIPT_GAME_MANAGED_OBJ_DIR "${CMAKE_BINARY_DIR}/scripting/script-game-obj")
    set(WHALE_SCRIPT_GAME_ASSEMBLY "${WHALE_SCRIPT_GAME_MANAGED_DIR}/ScriptGame.dll")

    file(GLOB WHALE_SCRIPT_GAME_SOURCES CONFIGURE_DEPENDS
        "${WHALE_SCRIPT_GAME_SCRIPT_DIR}/*.cs")

    add_custom_command(
        OUTPUT "${WHALE_SCRIPT_GAME_ASSEMBLY}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${WHALE_SCRIPT_GAME_MANAGED_DIR}"
            "${WHALE_SCRIPT_GAME_MANAGED_OBJ_DIR}"
        COMMAND "${CMAKE_COMMAND}" -E env
            "DOTNET_CLI_TELEMETRY_OPTOUT=1"
            "DOTNET_NOLOGO=1"
            "${WHALE_DOTNET_EXECUTABLE}" build
            "${WHALE_SCRIPT_GAME_SCRIPT_DIR}/ScriptGame.csproj"
            -c Release
            --nologo
            -o "${WHALE_SCRIPT_GAME_MANAGED_DIR}"
            "-p:BaseIntermediateOutputPath=${WHALE_SCRIPT_GAME_MANAGED_OBJ_DIR}/"
            "-p:WhaleGameplayDir=${CMAKE_BINARY_DIR}/managed/Gameplay"
        DEPENDS
            "${WHALE_SCRIPT_GAME_SCRIPT_DIR}/ScriptGame.csproj"
            ${WHALE_SCRIPT_GAME_SOURCES}
            "${CMAKE_BINARY_DIR}/managed/Gameplay/Whale.Gameplay.dll"
        COMMENT "Building script-game sample assembly"
        VERBATIM
    )

    add_custom_target(whale_script_game_managed ALL
        DEPENDS "${WHALE_SCRIPT_GAME_ASSEMBLY}")

    target_link_libraries(whale_script_game PRIVATE
        whale_platform
        whale_rhi_backend
        whale_renderer
        whale_renderer_device
        whale_scene
        whale_scripting
        whale_scripting_gameplay
    )

    target_compile_definitions(whale_script_game PRIVATE
        WHALE_SCRIPT_GAME_MANAGED_DIR="${CMAKE_BINARY_DIR}/managed/Gameplay"
        WHALE_SCRIPT_GAME_SCRIPT="${WHALE_SCRIPT_GAME_ASSEMBLY}"
        WHALE_SCRIPT_GAME_SHADERS="${WHALE_SHADER_OUTPUT_DIR}"
    )

    add_dependencies(whale_script_game whale_script_game_managed whale_shaders whale_gameplay_managed)

    # -----------------------------------------------------------------------
    # V2/A11: gameplay script loaded by whale_game. The native game resolves the
    # built assembly by default and reloads it in place when a rebuild lands.
    # -----------------------------------------------------------------------
    set(WHALE_GAME_SCRIPT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/game/Script")
    set(WHALE_GAME_SCRIPT_OUTPUT_DIR "${CMAKE_BINARY_DIR}/managed/GameScript")
    set(WHALE_GAME_SCRIPT_OBJ_DIR "${CMAKE_BINARY_DIR}/scripting/game-script-obj")
    set(WHALE_GAME_SCRIPT_ASSEMBLY "${WHALE_GAME_SCRIPT_OUTPUT_DIR}/GameScript.dll")

    file(GLOB WHALE_GAME_SCRIPT_SOURCES CONFIGURE_DEPENDS
        "${WHALE_GAME_SCRIPT_DIR}/*.cs")

    add_custom_command(
        OUTPUT "${WHALE_GAME_SCRIPT_ASSEMBLY}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${WHALE_GAME_SCRIPT_OUTPUT_DIR}"
            "${WHALE_GAME_SCRIPT_OBJ_DIR}"
        COMMAND "${CMAKE_COMMAND}" -E env
            "DOTNET_CLI_TELEMETRY_OPTOUT=1"
            "DOTNET_NOLOGO=1"
            "${WHALE_DOTNET_EXECUTABLE}" build
            "${WHALE_GAME_SCRIPT_DIR}/GameScript.csproj"
            -c Release
            --nologo
            -o "${WHALE_GAME_SCRIPT_OUTPUT_DIR}"
            "-p:BaseIntermediateOutputPath=${WHALE_GAME_SCRIPT_OBJ_DIR}/"
            "-p:WhaleGameplayDir=${CMAKE_BINARY_DIR}/managed/Gameplay"
        DEPENDS
            "${WHALE_GAME_SCRIPT_DIR}/GameScript.csproj"
            ${WHALE_GAME_SCRIPT_SOURCES}
            "${CMAKE_BINARY_DIR}/managed/Gameplay/Whale.Gameplay.dll"
        COMMENT "Building whale_game gameplay script assembly"
        VERBATIM
    )

    add_custom_target(whale_game_script_managed ALL
        DEPENDS "${WHALE_GAME_SCRIPT_ASSEMBLY}")

    target_compile_definitions(whale_game_core PRIVATE
        WHALE_GAME_GAMEPLAY_MANAGED_DIR="${CMAKE_BINARY_DIR}/managed/Gameplay"
        WHALE_GAME_DEFAULT_SCRIPT="${WHALE_GAME_SCRIPT_ASSEMBLY}")

    add_dependencies(whale_game whale_gameplay_managed whale_game_script_managed)
endif()

# Crash/telemetry demo. --crash faults on purpose after installing the handler;
# the default path exits 0 so the sample remains usable in smoke runs.
add_executable(whale_crash_demo
    crash/main.cpp
)

add_dependencies(whale_clear whale_shaders)
add_dependencies(whale_framegraph whale_shaders)
add_dependencies(whale_mesh whale_shaders)
add_dependencies(whale_pbr whale_shaders)
add_dependencies(whale_visage_demo whale_shaders)
add_dependencies(whale_landscape whale_shaders)
add_dependencies(whale_sprout_sample whale_shaders whale_assets)
add_dependencies(whale_editor whale_shaders)

target_link_libraries(whale_clear PRIVATE
    whale_platform
    whale_rhi_backend
)

target_link_libraries(whale_framegraph PRIVATE
    whale_platform
    whale_rhi_backend
    whale_renderer
    whale_renderer_device
)

target_link_libraries(whale_newgame PRIVATE
    whale_platform
    whale_rhi_backend
)

target_link_libraries(whale_mesh PRIVATE
    whale_platform
    whale_rhi_backend
    whale_renderer
    whale_renderer_device
    whale_asset
)

target_link_libraries(whale_pbr PRIVATE
    whale_platform
    whale_rhi_backend
    whale_renderer
    whale_renderer_device
    whale_asset
    whale_cloth
    whale_golden_support
    # The sample draws the editor's own inspector panel model, so the log and the docking panel cannot disagree.
    whale_editor_core
)

target_link_libraries(whale_visage_demo PRIVATE
    whale_platform
    whale_rhi_backend
    whale_renderer
    whale_renderer_device
    whale_asset
    whale_animation
    whale_visage
    whale_golden_support
)

target_link_libraries(whale_visual_diff PRIVATE
    whale_golden_support
)

target_link_libraries(whale_input_sample PRIVATE
    whale_platform
    whale_input
)

target_link_libraries(whale_editor PRIVATE
    whale_editor_app
    whale_platform
    whale_rhi_backend
)

target_link_libraries(whale_game PRIVATE
    whale_game_app
)

target_link_libraries(whale_landscape PRIVATE
    whale_platform
    whale_rhi_backend
    whale_renderer
    whale_renderer_device
    whale_golden_support
)

target_link_libraries(whale_sprout_sample PRIVATE
    whale_platform
    whale_rhi_backend
    whale_renderer
    whale_renderer_device
    whale_sprout
    whale_scene
    whale_golden_support
)

target_compile_definitions(whale_sprout_sample PRIVATE
    WHALE_SPROUT_SHADER_DIR="${CMAKE_BINARY_DIR}/bin/shaders"
)

target_link_libraries(whale_facet_demo PRIVATE
    whale_platform
    whale_rhi_backend
    whale_ui
    whale_facet
    whale_golden_support
)

target_compile_definitions(whale_facet_demo PRIVATE
    WHALE_FACET_SHADER_DIR="${WHALE_SHADER_OUTPUT_DIR}"
)

target_compile_definitions(whale_landscape PRIVATE
    WHALE_LANDSCAPE_SHADER_DIR="${CMAKE_BINARY_DIR}/bin/shaders"
)

target_link_libraries(whale_crash_demo PRIVATE
    whale_diagnostics
)

# Developer-only absolute data fallbacks. Release artifacts must not embed the
# checkout path (scripts/package.py --forbid-substring enforces that), and
# shipped layouts resolve data beside the executable or in Contents/Resources.
# Tests and developer builds keep the fallback for convenience.
if(NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    target_compile_definitions(whale_mesh PRIVATE
        WHALE_M4_ASSET_DIR="${CMAKE_SOURCE_DIR}/assets"
    )

    target_compile_definitions(whale_pbr PRIVATE
        WHALE_PBR_ASSET_DIR="${CMAKE_SOURCE_DIR}/assets"
    )

    target_compile_definitions(whale_editor PRIVATE
        WHALE_EDITOR_ASSET_DIR="${CMAKE_SOURCE_DIR}/assets"
        WHALE_EDITOR_SHADER_DIR="${CMAKE_BINARY_DIR}/bin/shaders"
    )

    target_compile_definitions(whale_game PRIVATE
        WHALE_GAME_ASSET_DIR="${CMAKE_SOURCE_DIR}/assets"
        WHALE_GAME_SHADER_DIR="${CMAKE_BINARY_DIR}/bin/shaders"
    )

    target_compile_definitions(whale_sprout_sample PRIVATE
        WHALE_SPROUT_ASSET_DIR="${CMAKE_SOURCE_DIR}/assets"
    )

    target_compile_definitions(whale_facet_demo PRIVATE
        WHALE_FACET_ASSET_DIR="${CMAKE_SOURCE_DIR}/assets"
    )
endif()

add_custom_target(whale_assets
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_SOURCE_DIR}/assets"
            "${CMAKE_BINARY_DIR}/bin/assets"
    COMMENT "Copying runtime assets"
    VERBATIM
)

add_dependencies(whale_mesh whale_assets)
add_dependencies(whale_pbr whale_assets)
add_dependencies(whale_editor whale_assets)
add_dependencies(whale_game whale_assets whale_shaders)
add_dependencies(whale_facet_demo whale_assets whale_shaders)

# Golden-image regression tests need a working Vulkan device (a GPU or lavapipe).
# They are off by default because baselines are device/renderer-specific.
option(WHALE_GOLDEN_TESTS "Enable the whale_pbr golden-image CTest regression" OFF)

if(WHALE_GOLDEN_TESTS)
    set(WHALE_GOLDEN_REFERENCE_DIR "${CMAKE_SOURCE_DIR}/tests/golden")
    set(WHALE_GOLDEN_ARTIFACT_DIR "${CMAKE_BINARY_DIR}/golden")
    file(MAKE_DIRECTORY "${WHALE_GOLDEN_ARTIFACT_DIR}" "${WHALE_GOLDEN_REFERENCE_DIR}")

    set(WHALE_GOLDEN_DEFAULT_REF "${WHALE_GOLDEN_REFERENCE_DIR}/pbr_headless.png")
    set(WHALE_GOLDEN_SHADOW_REF "${WHALE_GOLDEN_REFERENCE_DIR}/pbr_no_shadows.png")
    set(WHALE_GOLDEN_DEFAULT_ACTUAL "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_headless_actual.png")
    set(WHALE_GOLDEN_SHADOW_ACTUAL "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_no_shadows_actual.png")
    set(WHALE_GOLDEN_DEFAULT_DIFF "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_headless_diff.png")
    set(WHALE_GOLDEN_SHADOW_DIFF "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_no_shadows_diff.png")

    add_test(NAME whale_golden
        COMMAND whale_pbr
            --golden "${WHALE_GOLDEN_DEFAULT_REF}"
            --dump-frame "${WHALE_GOLDEN_DEFAULT_ACTUAL}"
            --diff-out "${WHALE_GOLDEN_DEFAULT_DIFF}"
            --frames 30
    )
    add_test(NAME whale_golden_no_shadows
        COMMAND whale_pbr
            --golden "${WHALE_GOLDEN_SHADOW_REF}"
            --dump-frame "${WHALE_GOLDEN_SHADOW_ACTUAL}"
            --diff-out "${WHALE_GOLDEN_SHADOW_DIFF}"
            --shadow-off
            --frames 30
    )
    set_tests_properties(whale_golden whale_golden_no_shadows PROPERTIES
        LABELS "gpu;golden"
        TIMEOUT 240
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # R3 screen-space references. The forward and deferred baselines are captured separately so
    # the pair checks can prove that SSAO/SSR actually change the image (and are not silently
    # disabled by a missing capability).
    set(WHALE_GOLDEN_FORWARD_REF "${WHALE_GOLDEN_REFERENCE_DIR}/pbr_headless.png")
    set(WHALE_GOLDEN_DEFERRED_REF "${WHALE_GOLDEN_REFERENCE_DIR}/pbr_deferred.png")
    set(WHALE_GOLDEN_SSAO_REF "${WHALE_GOLDEN_REFERENCE_DIR}/pbr_ssao.png")
    set(WHALE_GOLDEN_SSR_REF "${WHALE_GOLDEN_REFERENCE_DIR}/pbr_ssr.png")
    set(WHALE_GOLDEN_DEFERRED_SSAO_SSR_REF "${WHALE_GOLDEN_REFERENCE_DIR}/pbr_deferred_ssao_ssr.png")

    add_test(NAME whale_golden_deferred
        COMMAND whale_pbr
            --golden "${WHALE_GOLDEN_DEFERRED_REF}"
            --dump-frame "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_deferred_actual.png"
            --diff-out "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_deferred_diff.png"
            --deferred
            --frames 30
    )
    add_test(NAME whale_golden_ssao
        COMMAND whale_pbr
            --golden "${WHALE_GOLDEN_SSAO_REF}"
            --dump-frame "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_ssao_actual.png"
            --diff-out "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_ssao_diff.png"
            --ssao
            --frames 30
    )
    add_test(NAME whale_golden_ssr
        COMMAND whale_pbr
            --golden "${WHALE_GOLDEN_SSR_REF}"
            --dump-frame "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_ssr_actual.png"
            --diff-out "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_ssr_diff.png"
            --ssr
            --frames 30
    )
    add_test(NAME whale_golden_deferred_ssao_ssr
        COMMAND whale_pbr
            --golden "${WHALE_GOLDEN_DEFERRED_SSAO_SSR_REF}"
            --dump-frame "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_deferred_ssao_ssr_actual.png"
            --diff-out "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_deferred_ssao_ssr_diff.png"
            --deferred --ssao --ssr
            --frames 30
    )
    set_tests_properties(whale_golden_deferred whale_golden_ssao whale_golden_ssr
                         whale_golden_deferred_ssao_ssr PROPERTIES
        LABELS "gpu;golden"
        TIMEOUT 240
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Off/on pairs: compare each reference against its plain baseline. These are CPU-only and run
    # even without a Vulkan device.
    add_test(NAME whale_golden_ssao_pair
        COMMAND $<TARGET_FILE:whale_image_pair_check>
            "${WHALE_GOLDEN_FORWARD_REF}" "${WHALE_GOLDEN_SSAO_REF}"
            --min-different-ratio 0.002
    )
    add_test(NAME whale_golden_ssr_pair
        COMMAND $<TARGET_FILE:whale_image_pair_check>
            "${WHALE_GOLDEN_FORWARD_REF}" "${WHALE_GOLDEN_SSR_REF}"
            --min-different-ratio 0.001
    )
    add_test(NAME whale_golden_deferred_ssao_ssr_pair
        COMMAND $<TARGET_FILE:whale_image_pair_check>
            "${WHALE_GOLDEN_DEFERRED_REF}" "${WHALE_GOLDEN_DEFERRED_SSAO_SSR_REF}"
            --min-different-ratio 0.002
    )
    set_tests_properties(whale_golden_ssao_pair whale_golden_ssr_pair
                         whale_golden_deferred_ssao_ssr_pair PROPERTIES
        LABELS "gpu;golden;pair"
        TIMEOUT 60
    )

    # R10 sky atmosphere: sunrise / noon / sunset captures. The sun direction, exposure and fog
    # are all driven from --time-of-day, so these three references cover the whole feature. They
    # are only registered once the references have been captured on the target device with
    # `whale_golden_update`; a missing reference must not fail a configure or CI run.
    set(WHALE_GOLDEN_SKY_SUNRISE_REF "${WHALE_GOLDEN_REFERENCE_DIR}/sky_sunrise.png")
    set(WHALE_GOLDEN_SKY_NOON_REF "${WHALE_GOLDEN_REFERENCE_DIR}/sky_noon.png")
    set(WHALE_GOLDEN_SKY_SUNSET_REF "${WHALE_GOLDEN_REFERENCE_DIR}/sky_sunset.png")
    if(EXISTS "${WHALE_GOLDEN_SKY_SUNRISE_REF}")
        add_test(NAME whale_golden_sky_sunrise
            COMMAND whale_pbr
                --golden "${WHALE_GOLDEN_SKY_SUNRISE_REF}"
                --dump-frame "${WHALE_GOLDEN_ARTIFACT_DIR}/sky_sunrise_actual.png"
                --diff-out "${WHALE_GOLDEN_ARTIFACT_DIR}/sky_sunrise_diff.png"
                --time-of-day 6.4
                --frames 30
        )
    endif()
    if(EXISTS "${WHALE_GOLDEN_SKY_NOON_REF}")
        add_test(NAME whale_golden_sky_noon
            COMMAND whale_pbr
                --golden "${WHALE_GOLDEN_SKY_NOON_REF}"
                --dump-frame "${WHALE_GOLDEN_ARTIFACT_DIR}/sky_noon_actual.png"
                --diff-out "${WHALE_GOLDEN_ARTIFACT_DIR}/sky_noon_diff.png"
                --time-of-day 12.0
                --frames 30
        )
    endif()
    if(EXISTS "${WHALE_GOLDEN_SKY_SUNSET_REF}")
        add_test(NAME whale_golden_sky_sunset
            COMMAND whale_pbr
                --golden "${WHALE_GOLDEN_SKY_SUNSET_REF}"
                --dump-frame "${WHALE_GOLDEN_ARTIFACT_DIR}/sky_sunset_actual.png"
                --diff-out "${WHALE_GOLDEN_ARTIFACT_DIR}/sky_sunset_diff.png"
                --time-of-day 17.4
                --frames 30
        )
    endif()
    set(WHALE_GOLDEN_SKY_TESTS "")
    foreach(sky_test whale_golden_sky_sunrise whale_golden_sky_noon whale_golden_sky_sunset)
        if(TEST ${sky_test})
            list(APPEND WHALE_GOLDEN_SKY_TESTS ${sky_test})
        endif()
    endforeach()
    if(WHALE_GOLDEN_SKY_TESTS)
        set_tests_properties(${WHALE_GOLDEN_SKY_TESTS} PROPERTIES
            LABELS "gpu;golden"
            TIMEOUT 240
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        )
    endif()

    add_custom_target(whale_golden
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_DEFAULT_REF}"
            --dump-frame "${WHALE_GOLDEN_DEFAULT_ACTUAL}"
            --diff-out "${WHALE_GOLDEN_DEFAULT_DIFF}"
            --frames 30
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_SHADOW_REF}"
            --dump-frame "${WHALE_GOLDEN_SHADOW_ACTUAL}"
            --diff-out "${WHALE_GOLDEN_SHADOW_DIFF}"
            --shadow-off
            --frames 30
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_DEFERRED_REF}"
            --dump-frame "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_deferred_actual.png"
            --deferred
            --frames 30
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_SSAO_REF}"
            --dump-frame "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_ssao_actual.png"
            --ssao
            --frames 30
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_SSR_REF}"
            --dump-frame "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_ssr_actual.png"
            --ssr
            --frames 30
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_DEFERRED_SSAO_SSR_REF}"
            --dump-frame "${WHALE_GOLDEN_ARTIFACT_DIR}/pbr_deferred_ssao_ssr_actual.png"
            --deferred --ssao --ssr
            --frames 30
        COMMAND $<TARGET_FILE:whale_image_pair_check>
            "${WHALE_GOLDEN_FORWARD_REF}" "${WHALE_GOLDEN_SSAO_REF}" --min-different-ratio 0.002
        COMMAND $<TARGET_FILE:whale_image_pair_check>
            "${WHALE_GOLDEN_FORWARD_REF}" "${WHALE_GOLDEN_SSR_REF}" --min-different-ratio 0.001
        COMMAND $<TARGET_FILE:whale_image_pair_check>
            "${WHALE_GOLDEN_DEFERRED_REF}" "${WHALE_GOLDEN_DEFERRED_SSAO_SSR_REF}" --min-different-ratio 0.002
        DEPENDS whale_pbr whale_image_pair_check
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        COMMENT "Comparing whale_pbr frames against the golden references"
        USES_TERMINAL
        VERBATIM
    )

    add_custom_target(whale_golden_update
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_DEFAULT_REF}"
            --update-golden
            --frames 30
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_SHADOW_REF}"
            --update-golden
            --shadow-off
            --frames 30
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_DEFERRED_REF}"
            --update-golden
            --deferred
            --frames 30
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_SSAO_REF}"
            --update-golden
            --ssao
            --frames 30
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_SSR_REF}"
            --update-golden
            --ssr
            --frames 30
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_DEFERRED_SSAO_SSR_REF}"
            --update-golden
            --deferred --ssao --ssr
            --frames 30
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_SKY_SUNRISE_REF}"
            --update-golden
            --time-of-day 6.4
            --frames 30
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_SKY_NOON_REF}"
            --update-golden
            --time-of-day 12.0
            --frames 30
        COMMAND $<TARGET_FILE:whale_pbr>
            --golden "${WHALE_GOLDEN_SKY_SUNSET_REF}"
            --update-golden
            --time-of-day 17.4
            --frames 30

        DEPENDS whale_pbr
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        COMMENT "Regenerating the whale_pbr golden references"
        USES_TERMINAL
        VERBATIM
    )
endif()

if(WHALE_VISUAL_GOLDEN)
    # Image-level perceptual gate. Registration is opt-in
    # because the references are pinned to one GPU/driver pair and a 1280x720
    # capture needs a working Vulkan device. The default configure registers
    # nothing, so `ctest -R visual` skips cleanly with no tests.
    set(WHALE_VISUAL_GOLDEN_DIR "${CMAKE_SOURCE_DIR}/tests/golden/visual")
    set(WHALE_VISUAL_ARTIFACT_DIR "${CMAKE_BINARY_DIR}/visual")
    file(MAKE_DIRECTORY "${WHALE_VISUAL_ARTIFACT_DIR}")

    set(WHALE_VISUAL_THRESHOLD_ARGS "")
    if(WHALE_VISUAL_GOLDEN_TOLERANT)
        list(APPEND WHALE_VISUAL_THRESHOLD_ARGS --cross-gpu)
    endif()

    function(whale_visual_capture_test name fixture)
        add_test(NAME visual_capture_${name}
            COMMAND ${ARGN}
                --dump-frame "${WHALE_VISUAL_ARTIFACT_DIR}/${name}.png")
        set_tests_properties(visual_capture_${name} PROPERTIES
            LABELS "visual;gpu;visual-capture"
            TIMEOUT 300
            FIXTURES_SETUP ${fixture}
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    endfunction()

    function(whale_visual_gate_test name golden actual)
        add_test(NAME visual_${name}
            COMMAND $<TARGET_FILE:whale_visual_diff>
                "${WHALE_VISUAL_GOLDEN_DIR}/${golden}" "${actual}"
                --json "${WHALE_VISUAL_ARTIFACT_DIR}/${name}.json"
                --diff "${WHALE_VISUAL_ARTIFACT_DIR}/${name}_diff.png"
                ${WHALE_VISUAL_THRESHOLD_ARGS} ${ARGN})
        set_tests_properties(visual_${name} PROPERTIES
            LABELS "visual;gpu"
            TIMEOUT 120
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    endfunction()

    # courtyard_toon: three consecutive captures give the flicker metric.
    set(WHALE_VISUAL_TOON_GOLDEN "courtyard_toon.png")
    if(EXISTS "${WHALE_VISUAL_GOLDEN_DIR}/${WHALE_VISUAL_TOON_GOLDEN}")
        whale_visual_capture_test(courtyard_toon_f0 whale_visual_toon_f0
            whale_pbr --deterministic --no-auto-exposure --toon --frames 60)
        whale_visual_capture_test(courtyard_toon_f1 whale_visual_toon_f1
            whale_pbr --deterministic --no-auto-exposure --toon --frames 61)
        whale_visual_capture_test(courtyard_toon_f2 whale_visual_toon_f2
            whale_pbr --deterministic --no-auto-exposure --toon --frames 62)
        whale_visual_gate_test(courtyard_toon "${WHALE_VISUAL_TOON_GOLDEN}"
            "${WHALE_VISUAL_ARTIFACT_DIR}/courtyard_toon_f0.png"
            --flicker
                "${WHALE_VISUAL_ARTIFACT_DIR}/courtyard_toon_f0.png"
                "${WHALE_VISUAL_ARTIFACT_DIR}/courtyard_toon_f1.png"
                "${WHALE_VISUAL_ARTIFACT_DIR}/courtyard_toon_f2.png")
        set_tests_properties(visual_courtyard_toon PROPERTIES
            FIXTURES_REQUIRED "whale_visual_toon_f0;whale_visual_toon_f1;whale_visual_toon_f2")
    endif()

    set(WHALE_VISUAL_REALISTIC_GOLDEN "courtyard_realistic.png")
    if(EXISTS "${WHALE_VISUAL_GOLDEN_DIR}/${WHALE_VISUAL_REALISTIC_GOLDEN}")
        whale_visual_capture_test(courtyard_realistic whale_visual_realistic
            whale_pbr --deterministic --no-auto-exposure
                --courtyard --style realistic --frames 60)
        whale_visual_gate_test(courtyard_realistic "${WHALE_VISUAL_REALISTIC_GOLDEN}"
            "${WHALE_VISUAL_ARTIFACT_DIR}/courtyard_realistic.png")
        set_tests_properties(visual_courtyard_realistic PROPERTIES
            FIXTURES_REQUIRED whale_visual_realistic)
    endif()

    set(WHALE_VISUAL_UMBRA_GOLDEN "courtyard_umbra.png")
    if(EXISTS "${WHALE_VISUAL_GOLDEN_DIR}/${WHALE_VISUAL_UMBRA_GOLDEN}")
        whale_visual_capture_test(courtyard_umbra whale_visual_umbra
            whale_pbr --deterministic --no-auto-exposure
                --courtyard --umbra --frames 60)
        whale_visual_gate_test(courtyard_umbra "${WHALE_VISUAL_UMBRA_GOLDEN}"
            "${WHALE_VISUAL_ARTIFACT_DIR}/courtyard_umbra.png")
        set_tests_properties(visual_courtyard_umbra PROPERTIES
            FIXTURES_REQUIRED whale_visual_umbra)
    endif()

    set(WHALE_VISUAL_VISAGE_GOLDEN "visage_front.png")
    if(EXISTS "${WHALE_VISUAL_GOLDEN_DIR}/${WHALE_VISUAL_VISAGE_GOLDEN}")
        whale_visual_capture_test(visage_front whale_visual_visage
            whale_visage_demo --headless --frames 20)
        whale_visual_gate_test(visage_front "${WHALE_VISUAL_VISAGE_GOLDEN}"
            "${WHALE_VISUAL_ARTIFACT_DIR}/visage_front.png")
        set_tests_properties(visual_visage_front PROPERTIES
            FIXTURES_REQUIRED whale_visual_visage)
    endif()
endif()

if(MSVC)
    target_compile_options(whale_clear PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    target_compile_options(whale_framegraph PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    target_compile_options(whale_mesh PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    target_compile_options(whale_pbr PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    target_compile_options(whale_visual_diff PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    target_compile_options(whale_editor PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    target_compile_options(whale_game PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    target_compile_options(whale_landscape PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    target_compile_options(whale_sprout_sample PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    target_compile_options(whale_facet_demo PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    if(TARGET whale_script_game)
        target_compile_options(whale_script_game PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    endif()
    target_compile_options(whale_crash_demo PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    target_compile_options(whale_audio_graph_demo PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_clear PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(whale_framegraph PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(whale_mesh PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(whale_pbr PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(whale_visual_diff PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(whale_editor PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(whale_game PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(whale_landscape PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(whale_sprout_sample PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(whale_facet_demo PRIVATE -Wall -Wextra -Wpedantic -Werror)
    if(TARGET whale_script_game)
        target_compile_options(whale_script_game PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    target_compile_options(whale_crash_demo PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(whale_audio_graph_demo PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
