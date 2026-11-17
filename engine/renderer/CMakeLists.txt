add_library(whale_renderer STATIC
    cull/HizOcclusion.cpp
    cull/CascadeCache.cpp
    cull/SceneCullerCpu.cpp
    cull/GeometryArena.cpp
    cluster/ClusterCuller.cpp
    cluster/ClusterGrid.cpp
    cluster/ShadowAtlas.cpp
    cluster/ShadowTilePacker.cpp
    cluster/ShadowTileAtlas.cpp
    src/SceneData.cpp
    src/RenderPhases.cpp
    src/LodSelection.cpp
    src/SceneRenderer.cpp
    strata/StrataClusterTable.cpp
    strata/StrataCuller.cpp
    strata/StrataHzb.cpp
    strata/StrataInstanceSlots.cpp
    strata/StrataPageRequests.cpp
    strata/StrataDynamicOccluders.cpp
    strata/StrataPageStreamer.cpp
    strata/StrataPageTable.cpp
    strata/StrataSwPass.cpp
    strata/StrataSwRaster.cpp
    umbra/PagedShadowMap.cpp
    src/AmbientVolume.cpp
    src/AssetUpload.cpp
    src/AssetStreamer.cpp
    src/AssetUploadTracker.cpp
    src/Atmosphere.cpp
    src/DecalMath.cpp
    src/AtmosphereMultiScatter.cpp
    src/AtmosphereMultiScatterPass.cpp
    src/CloudLocalLights.cpp
    src/CloudDistantSkyLight.cpp
    src/CloudGroundContribution.cpp
    src/CloudPerSampleTransmittance.cpp
    src/CloudSecondLight.cpp
    src/AutoExposure.cpp
    src/BindlessTextures.cpp
    src/Bloom.cpp
    src/Camera.cpp
    src/CloudNoiseVolume.cpp
    src/CloudShadow.cpp
    src/CloudShadowFallback.cpp
    src/CloudShadowFilter.cpp
    src/CloudShadowFilterPass.cpp
    src/CloudShadowPass.cpp
    src/CloudSkyAO.cpp
    src/CloudSkyAOFilterPass.cpp
    src/SkyLightComponent.cpp
    src/ColorPipeline.cpp
    src/DeferredLighting.cpp
    src/ColorGrading.cpp
    src/DepthOfField.cpp
    src/GBuffer.cpp
    src/Glint.cpp
    # Glint's concern-split units (module-layout split lane): the helper
    # namespaces live in src/GlintSupport.h.
    src/GlintVolume.cpp
    src/GlintCpuReference.cpp
    src/GlintClamps.cpp
    # Second-bounce radiosity (glint-bounce2 stage 1): the CPU reference and energy gate.
    src/GlintBounce2.cpp
    src/GlintNearField.cpp
    src/GlintLocalLights.cpp
    src/GlintLocalShadows.cpp
    src/GlintPassImpl.cpp
    src/GlintReflections.cpp
    src/GlintSurfaces.cpp
    # Glint surface split (module-layout split lane): helpers in GlintSurfacesSupport.h
    src/GlintSurfaceResidency.cpp
    src/GlintSurfaceCache.cpp
    src/GpuSkinCache.cpp
    src/GpuCloth.cpp
    src/GpuSprout.cpp
    ember/Ember.cpp
    src/Foliage.cpp
    src/Ibl.cpp
    src/Landscape.cpp
    src/LayeredMaterial.cpp
    # Lightmaps: CPU atlas/encoding contract, offline baker units, GPU apply + UV prepass.
    src/Lightmap.cpp
    src/LightmapBake.cpp
    src/LightmapBakeShading.cpp
    src/LightmapPass.cpp
    # IES LM-63 profiles: parser/interpolation contract and the normalized RGBA16F atlas.
    src/IesProfile.cpp
    src/IesAtlas.cpp
    # Light functions: atlas bake/dedup, projection records and the Lux multiplier.
    src/LightFunction.cpp
    src/LightFunctionAtlas.cpp
    src/Material.cpp
    lux/Lux.cpp
    lux/LuxClusterPlan.cpp
    # Emissive surface proxies: emissive geometry as cluster lights for Lux.
    lux/LuxEmissiveProxies.cpp
    lux/LocalShadowAtlas.cpp
    src/Mesh.cpp
    src/MobileForwardRenderer.cpp
    src/MotionBlur.cpp
    src/Outline.cpp
    src/OutlineEdge.cpp
    # Planar reflections: CPU contract, capture prefilter and receive-side composite.
    src/PlanarReflection.cpp
    src/PlanarReflectionComposite.cpp
    src/PlanarReflectionPass.cpp
    src/Pcss.cpp
    src/PostReference.cpp
    src/PostStack.cpp
    src/QualityPreset.cpp
    src/RayTracing.cpp
    # Ray-traced effect passes (lane A). Split by concern: shadow pass, reflection pass and the
    # composite live in their own units; the shared pass facade is RtGpuPasses.h.
    src/RtGpuShadows.cpp
    src/RtGpuReflections.cpp
    src/RtGpuComposite.cpp
    src/RtGpuShaderIo.cpp
    src/RenderScale.cpp
    src/ScreenSpace.cpp
    # ScreenSpace's concern-split units (module-layout split lane): the helper
    # namespaces live in src/ScreenSpaceSupport.h, the three passes plus the SSR
    # temporal helpers in the units below.
    src/ScreenSpaceSsao.cpp
    src/ScreenSpaceSsr.cpp
    src/ScreenSpaceComposite.cpp
    # Stage two of the split (screen-space free functions and record_* members).
    src/ScreenSpaceNoise.cpp
    src/ScreenSpaceResolve.cpp
    src/ScreenSpaceTrace.cpp
    src/ScreenSpaceCones.cpp
    # Stage two of the split: the free functions and the leftover record_* members.
    src/ScreenSpaceNoise.cpp
    src/ScreenSpaceResolve.cpp
    src/ScreenSpaceTrace.cpp
    src/ScreenSpaceCones.cpp
    src/Shadow.cpp
    src/ShadowDebugDump.cpp
    src/SkinPalette.cpp
    src/Stereo.cpp
    src/StyleProfile.cpp
    src/Sky.cpp
    src/Taa.cpp
    src/TaaCpu.cpp
    src/Tonemap.cpp
    src/VirtualTexture.cpp
    src/LocalFogCalibration.cpp
    src/LocalFogVolume.cpp
    src/LocalFogVolumeView.cpp
    src/LocalFogVolumeShading.cpp
    src/LocalFogSplatPass.cpp
    src/VolumetricFog.cpp
    src/VolumetricCloud.cpp
    src/VolumetricCloudPass.cpp
    rivet/Rivet.cpp
)

target_include_directories(whale_renderer PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    # R2 clustered lighting lives in cluster/ behind the renderer include root so the module
    # can be consumed as "cluster/..." without adding to the public include/ tree.
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(whale_renderer PUBLIC
    whale_material
    whale_rhi_backend
    whale_asset
    whale_ember
    whale_cloth
)

if(MSVC)
    target_compile_options(whale_renderer PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_renderer PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# The device half of the renderer: the units that call into a live RHI object
# (CommandList recording, buffer uploads, framebuffer/pass construction). They
# only link against a backend that exists, so they live behind the same
# WHALE_BUILD_GRAPHICS gate as whale_rhi_vulkan instead of failing a headless
# configure with thousands of unresolved rhi symbols.
if(WHALE_BUILD_GRAPHICS)
add_library(whale_renderer_device STATIC
    cull/SceneCuller.cpp
    strata/StrataHzbPass.cpp
    src/FrameGraph.cpp
    src/Decal.cpp
    src/Profiler.cpp
    src/ShaderLibrary.cpp
    src/HlodGpuMerge.cpp
)

target_include_directories(whale_renderer_device PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(whale_renderer_device PUBLIC
    whale_renderer
    whale_rhi_backend
    whale_material
    whale_asset
)

if(MSVC)
    target_compile_options(whale_renderer_device PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_renderer_device PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
endif()
