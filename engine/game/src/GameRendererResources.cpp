// GameRendererResources.cpp - Static and mosaic resource creation.
//
// Split out of engine/game/src/GameRenderer.cpp by the module-layout split lane. The
// definitions moved verbatim; GameRenderer::Impl now lives in GameRendererImpl.h.

#include "whale/game/GameRenderer.h"

#include "whale/asset/CookedMesh.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/Gltf.h"
#include "whale/asset/Image.h"
#include "whale/core/Log.h"
#include "whale/game/GameWorld.h"
#include "whale/game/MosaicDraw.h"
#include "whale/math/Mat4.h"
#include "whale/math/Math.h"
#include "whale/math/ShadowCascade.h"
#include "whale/renderer/AmbientVolume.h"
#include "whale/renderer/AssetUpload.h"
#include "whale/renderer/Bloom.h"
#include "whale/renderer/Camera.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Ibl.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/renderer/Profiler.h"
#include "whale/renderer/ShaderLibrary.h"
#include "whale/renderer/Shadow.h"
#include "whale/renderer/Sky.h"
#include "whale/renderer/Tonemap.h"
#include "whale/rhi/Device.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>


#include "GameRendererImpl.h"

namespace whale::game {

bool GameRenderer::Impl::create_static_resources(std::string* error) {
    static const rhi::DescriptorBinding camera_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding material_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
        // M24 toon ramp sampler; Material always writes binding 6.
        {6, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding ibl_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding shadow_receiver_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding shadow_depth_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
    };

    camera_layout = device->create_descriptor_set_layout(camera_bindings);
    material_layout = device->create_descriptor_set_layout(material_bindings);
    ibl_layout = device->create_descriptor_set_layout(ibl_bindings);
    shadow_layout = device->create_descriptor_set_layout(shadow_receiver_bindings);
    shadow_depth_layout = device->create_descriptor_set_layout(shadow_depth_bindings);
    unused_layout4 = device->create_descriptor_set_layout({});
    unused_layout5 = device->create_descriptor_set_layout({});
    ambient_volumes = std::make_unique<renderer::AmbientVolumeField>();
    if (!ambient_volumes->create(*device, kFramesInFlight)) {
        if (error != nullptr) {
            *error = "failed to create the ambient volume field";
        }
        return false;
    }
    if (!camera_layout || !material_layout || !ibl_layout || !shadow_layout ||
        !shadow_depth_layout || !unused_layout4 || !unused_layout5) {
        if (error != nullptr) {
            *error = "failed to create descriptor set layouts";
        }
        return false;
    }

    rhi::SamplerDesc material_desc;
    material_desc.linear = true;
    material_desc.repeat = true;
    material_desc.mip_linear = true;
    material_desc.anisotropy = 8;
    material_sampler = device->create_sampler(material_desc);

    rhi::SamplerDesc ibl_desc;
    ibl_desc.linear = true;
    ibl_desc.repeat = false;
    ibl_desc.mip_linear = true;
    ibl_sampler = device->create_sampler(ibl_desc);

    rhi::SamplerDesc lut_desc;
    lut_desc.linear = true;
    lut_desc.repeat = false;
    lut_desc.mip_linear = false;
    lut_sampler = device->create_sampler(lut_desc);

    rhi::SamplerDesc shadow_desc;
    shadow_desc.linear = true;
    shadow_desc.repeat = false;
    shadow_desc.mip_linear = false;
    shadow_desc.compare = true;
    shadow_desc.compare_less_or_equal = true;
    shadow_sampler = device->create_sampler(shadow_desc);

    rhi::SamplerDesc raw_desc;
    raw_desc.linear = false;
    raw_desc.repeat = false;
    raw_desc.mip_linear = false;
    raw_shadow_sampler = device->create_sampler(raw_desc);
    if (!material_sampler || !ibl_sampler || !lut_sampler || !shadow_sampler || !raw_shadow_sampler) {
        if (error != nullptr) {
            *error = "failed to create samplers";
        }
        return false;
    }
    if (!cloud_shadow_fallback.create(*device, error)) {
        return false;
    }

    white_srgb = solid(rhi::TextureFormat::Rgba8Srgb, {255, 255, 255, 255}, "game_white");
    flat_normal = solid(rhi::TextureFormat::Rgba8Unorm, {128, 128, 255, 255}, "game_flat_normal");
    default_orm = solid(rhi::TextureFormat::Rgba8Unorm, {255, 255, 255, 255}, "game_default_orm");
    black_emissive = solid(rhi::TextureFormat::Rgba8Srgb, {0, 0, 0, 255}, "game_black_emissive");
    if (white_srgb == nullptr || flat_normal == nullptr || default_orm == nullptr ||
        black_emissive == nullptr) {
        if (error != nullptr) {
            *error = "failed to create fallback textures";
        }
        return false;
    }

    rhi::TextureDesc shadow_desc_texture;
    shadow_desc_texture.width = kShadowResolution;
    shadow_desc_texture.height = kShadowResolution;
    shadow_desc_texture.format = rhi::TextureFormat::Depth32Float;
    shadow_desc_texture.usage = rhi::TextureUsage::DepthAttachment | rhi::TextureUsage::Sampled |
                                rhi::TextureUsage::TransferSrc;
    shadow_desc_texture.layers = kShadowCascades;
    shadow_desc_texture.name = "game_shadow_cascades";
    shadow_texture = device->create_texture(shadow_desc_texture);
    if (!shadow_texture) {
        if (error != nullptr) {
            *error = "failed to create the shadow depth array";
        }
        return false;
    }

    rhi::TextureDesc exposure_desc;
    exposure_desc.width = 1;
    exposure_desc.height = 1;
    exposure_desc.format = rhi::TextureFormat::R32Float;
    exposure_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    exposure_desc.name = "game_exposure";
    exposure_texture = device->create_texture(exposure_desc);
    const f32 exposure_value = 0.0f; // exp2(0) = 1.0
    if (!exposure_texture || !device->upload_texture(*exposure_texture, &exposure_value,
                                                     sizeof(exposure_value))) {
        if (error != nullptr) {
            *error = "failed to create the manual exposure texture";
        }
        return false;
    }

    rhi::TextureDesc black_desc;
    black_desc.width = 1;
    black_desc.height = 1;
    black_desc.format = rhi::TextureFormat::Rgba8Unorm;
    black_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    black_desc.name = "game_black_bloom";
    black_bloom = device->create_texture(black_desc);
    const u8 zero_rgba[4] = {0, 0, 0, 0};
    if (!black_bloom || !device->upload_texture(*black_bloom, zero_rgba, sizeof(zero_rgba))) {
        if (error != nullptr) {
            *error = "failed to create the bloom fallback texture";
        }
        return false;
    }

    for (FrameResources& frame : frames) {
        frame.camera = device->create_buffer(nullptr, sizeof(CameraUniforms), rhi::BufferUsage::Uniform);
        frame.lights = device->create_buffer(nullptr, sizeof(LightUniforms), rhi::BufferUsage::Uniform);
        frame.view = device->create_buffer(nullptr, sizeof(ViewParams), rhi::BufferUsage::Uniform);
        frame.set = device->create_descriptor_set(*camera_layout);
        frame.shadow =
            device->create_buffer(nullptr, sizeof(renderer::ShadowUniforms), rhi::BufferUsage::Uniform);
        frame.shadow_set = device->create_descriptor_set(*shadow_layout);
        if (!frame.camera || !frame.lights || !frame.view || !frame.set || !frame.shadow ||
            !frame.shadow_set) {
            if (error != nullptr) {
                *error = "failed to create per-frame resources";
            }
            return false;
        }
        frame.set->write_uniform_buffer(0, *frame.camera, sizeof(CameraUniforms));
        frame.set->write_uniform_buffer(1, *frame.lights, sizeof(LightUniforms));
        frame.set->write_uniform_buffer(2, *frame.view, sizeof(ViewParams));
        frame.shadow_set->write_uniform_buffer(0, *frame.shadow, sizeof(renderer::ShadowUniforms));
        frame.shadow_set->write_combined_image_sampler(1, *shadow_texture, *shadow_sampler);
        frame.shadow_set->write_combined_image_sampler(2, *shadow_texture, *raw_shadow_sampler);
        frame.shadow_set->write_combined_image_sampler(4, *cloud_shadow_fallback.map(),
                                                       *cloud_shadow_fallback.sampler());
        frame.shadow_set->write_uniform_buffer(5, *cloud_shadow_fallback.uniforms(),
                                               sizeof(renderer::CloudShadowUniforms));

        for (u32 cascade = 0; cascade < kMaxShadowCascades; ++cascade) {
            frame.cascade[cascade] = device->create_buffer(nullptr, sizeof(Mat4), rhi::BufferUsage::Uniform);
            frame.cascade_set[cascade] = device->create_descriptor_set(*shadow_depth_layout);
            if (!frame.cascade[cascade] || !frame.cascade_set[cascade]) {
                if (error != nullptr) {
                    *error = "failed to create cascade resources";
                }
                return false;
            }
            frame.cascade_set[cascade]->write_uniform_buffer(0, *frame.cascade[cascade], sizeof(Mat4));
        }
    }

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
    shaders = std::make_unique<renderer::ShaderLibrary>(*device);
    renderer::ShaderLibraryDesc shader_desc;
    shader_desc.vertex_path = shader_directory / "pbr.vert.spv";
    shader_desc.skinned_vertex_path = shader_directory / "pbr_skinned.vert.spv";
    shader_desc.fragment_directory = shader_directory;
    shader_desc.attributes = static_attributes;
    shader_desc.skinned_attributes = attributes;
    const rhi::DescriptorSetLayout* pbr_layouts[] = {
        camera_layout.get(),      material_layout.get(), ibl_layout.get(),
        shadow_layout.get(),      unused_layout4.get(),   unused_layout5.get(),
        ambient_volumes->descriptor_layout()};
    shader_desc.set_layouts = pbr_layouts;
    shader_desc.vertex_stride = sizeof(renderer::MeshVertex);
    if (!shaders->load(shader_desc)) {
        if (error != nullptr) {
            *error = "failed to load PBR shaders";
        }
        return false;
    }

    shadow_vertex_code = read_binary_file(shader_directory / "shadow_depth.vert.spv");
    shadow_skinned_code = read_binary_file(shader_directory / "shadow_depth_skinned.vert.spv");
    shadow_fragment_code = read_binary_file(shader_directory / "shadow_depth.frag.spv");
    if (shadow_vertex_code.empty() || shadow_skinned_code.empty() || shadow_fragment_code.empty()) {
        if (error != nullptr) {
            *error = "failed to read shadow shaders";
        }
        return false;
    }
    shadow_attributes = {
        rhi::VertexAttribute{0, static_cast<u32>(offsetof(renderer::MeshVertex, position)),
                             rhi::VertexFormat::Float3},
        rhi::VertexAttribute{2, static_cast<u32>(offsetof(renderer::MeshVertex, uv)),
                             rhi::VertexFormat::Float2},
        rhi::VertexAttribute{4, static_cast<u32>(offsetof(renderer::MeshVertex, joints)),
                             rhi::VertexFormat::Float4},
        rhi::VertexAttribute{5, static_cast<u32>(offsetof(renderer::MeshVertex, weights)),
                             rhi::VertexFormat::Float4},
    };
    shadow_static_attributes = {shadow_attributes[0], shadow_attributes[1]};
    renderer::ShadowPipelineDesc shadow_pipeline_desc;
    shadow_pipeline_desc.vertex_spirv = shadow_vertex_code;
    shadow_pipeline_desc.skinned_vertex_spirv = shadow_skinned_code;
    shadow_pipeline_desc.alpha_fragment_spirv = shadow_fragment_code;
    shadow_pipeline_desc.attributes = shadow_static_attributes;
    shadow_pipeline_desc.skinned_attributes = shadow_attributes;
    shadow_pipeline_desc.shadow_layout = shadow_depth_layout.get();
    shadow_pipeline_desc.material_layout = material_layout.get();
    shadow_pipeline_desc.vertex_stride = sizeof(renderer::MeshVertex);
    shadow_pipeline_desc.cull_front_faces = false;
    if (!shadow_pipelines.create(*device, shadow_pipeline_desc)) {
        if (error != nullptr) {
            *error = "failed to create shadow pipelines";
        }
        return false;
    }

    // R10 sky atmosphere. The visible sky samples the transmittance and per-frame sky-view LUTs;
    // the transmittance LUT only depends on static atmosphere constants and is baked once.
    {
        std::string sky_error;
        if (!sky.create(*device, shader_directory, *camera_layout, {}, &sky_error)) {
            if (error != nullptr) {
                *error = "sky atmosphere setup failed: " + sky_error;
            }
            return false;
        }
        if (!sky.bake_transmittance(*device, &sky_error)) {
            if (error != nullptr) {
                *error = "sky transmittance bake failed: " + sky_error;
            }
            return false;
        }
    }

    if (!tonemap.create(*device, shader_directory / "fullscreen.vert.spv",
                        shader_directory / "tonemap.frag.spv")) {
        if (error != nullptr) {
            *error = "failed to create the tonemap pass";
        }
        return false;
    }

    bloom_ready = bloom.create(*device, shader_directory / "fullscreen.vert.spv",
                               shader_directory / "bloom_setup.frag.spv",
                               shader_directory / "bloom_down.frag.spv",
                               shader_directory / "bloom_up.frag.spv");
    if (!bloom_ready) {
        WHALE_LOG_WARN("game.render", "bloom disabled: pipeline creation failed");
    }

    std::string ibl_error;
    renderer::IblDesc ibl_bake;
    ibl_bake.sun_direction = sun_direction;
    ibl_bake.sun_color = sun_color * kSkySunScale;
    ibl_bake.sky_intensity = 1.0f;
    ibl_bake.sky_size = 256;
    ibl_bake.prefilter_size = 128;
    ibl_bake.prefilter_mips = 8;
    if (!renderer::bake_ibl(*device, shader_directory, ibl, ibl_bake, &ibl_error)) {
        if (error != nullptr) {
            *error = "IBL bake failed: " + ibl_error;
        }
        return false;
    }
    ibl_set = device->create_descriptor_set(*ibl_layout);
    if (!ibl_set) {
        if (error != nullptr) {
            *error = "failed to allocate the IBL descriptor set";
        }
        return false;
    }
    ibl_set->write_combined_image_sampler(0, *ibl.irradiance, *ibl_sampler);
    ibl_set->write_combined_image_sampler(1, *ibl.prefiltered, *ibl_sampler);
    ibl_set->write_combined_image_sampler(2, *ibl.brdf_lut, *lut_sampler);

    shadow_settings.cascade_count = kShadowCascades;
    shadow_settings.resolution = kShadowResolution;
    shadow_settings.max_distance = 70.0f;
    shadow_settings.normal_bias = 1.5f;
    shadow_settings.constant_bias = 0.01f;
    return create_mosaic_resources(error);
}

bool GameRenderer::Impl::create_mosaic_resources(std::string* error) {
    // Unit box (1 m edge, centred) scaled by each instance matrix.
    std::vector<renderer::MeshVertex> vertices;
    std::vector<u32> indices;
    build_box(vertices, indices, 0.5f);
    const std::vector<renderer::Submesh> submeshes = {
        {0, static_cast<u32>(indices.size()), 0}};
    mosaic_mesh = std::make_unique<renderer::Mesh>();
    if (!mosaic_mesh->create(*device, vertices, indices, submeshes)) {
        if (error != nullptr) {
            *error = "failed to create the Mosaic instance box mesh";
        }
        return false;
    }

    static const std::array<rhi::VertexAttribute, 4> instance_attributes = {
        rhi::VertexAttribute{6, 0, rhi::VertexFormat::Float4},
        rhi::VertexAttribute{7, 16, rhi::VertexFormat::Float4},
        rhi::VertexAttribute{8, 32, rhi::VertexFormat::Float4},
        rhi::VertexAttribute{9, 48, rhi::VertexFormat::Float4},
    };
    const rhi::VertexAttribute pbr_attributes[] = {
        {0, static_cast<u32>(offsetof(renderer::MeshVertex, position)), rhi::VertexFormat::Float3},
        {1, static_cast<u32>(offsetof(renderer::MeshVertex, normal)), rhi::VertexFormat::Float3},
        {2, static_cast<u32>(offsetof(renderer::MeshVertex, uv)), rhi::VertexFormat::Float2},
        {3, static_cast<u32>(offsetof(renderer::MeshVertex, tangent)), rhi::VertexFormat::Float4},
    };
    const rhi::VertexAttribute shadow_attributes[] = {
        {0, static_cast<u32>(offsetof(renderer::MeshVertex, position)), rhi::VertexFormat::Float3},
        {2, static_cast<u32>(offsetof(renderer::MeshVertex, uv)), rhi::VertexFormat::Float2},
    };

    const std::vector<u8> instanced_vertex =
        read_binary_file(shader_directory / "pbr_instanced.vert.spv");
    const std::vector<u8> base_fragment = read_binary_file(shader_directory / "pbr.0.frag.spv");
    shadow_instanced_code = read_binary_file(shader_directory / "shadow_depth_instanced.vert.spv");
    if (instanced_vertex.empty() || base_fragment.empty() || shadow_instanced_code.empty()) {
        if (error != nullptr) {
            *error = "failed to read the instanced Mosaic shaders";
        }
        return false;
    }

    const rhi::DescriptorSetLayout* opaque_layouts[] = {
        camera_layout.get(),      material_layout.get(), ibl_layout.get(),
        shadow_layout.get(),      unused_layout4.get(),   unused_layout5.get(),
        ambient_volumes->descriptor_layout()};
    rhi::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_spirv = instanced_vertex;
    pipeline_desc.fragment_spirv = base_fragment;
    pipeline_desc.attributes = pbr_attributes;
    pipeline_desc.instance_attributes = instance_attributes;
    pipeline_desc.descriptor_layouts = opaque_layouts;
    pipeline_desc.vertex_stride = sizeof(renderer::MeshVertex);
    pipeline_desc.instance_stride = sizeof(Mat4);
    pipeline_desc.depth_test = true;
    pipeline_desc.depth_write = true;
    pipeline_desc.cull_back_faces = true;
    pipeline_desc.use_swapchain_format = false;
    pipeline_desc.color_format = rhi::TextureFormat::Rgba16Float;
    pipeline_desc.color_format1 = rhi::TextureFormat::Rg16Float;
    pipeline_desc.color_attachment_count = 2;
    pipeline_desc.front_face_clockwise = true;
    mosaic_pipeline = device->create_pipeline(pipeline_desc);
    if (!mosaic_pipeline) {
        if (error != nullptr) {
            *error = "failed to create the instanced Mosaic pipeline";
        }
        return false;
    }

    const rhi::DescriptorSetLayout* shadow_layouts[] = {shadow_depth_layout.get(),
                                                        material_layout.get()};
    rhi::PipelineDesc shadow_desc;
    shadow_desc.vertex_spirv = shadow_instanced_code;
    shadow_desc.attributes = shadow_attributes;
    shadow_desc.instance_attributes = instance_attributes;
    shadow_desc.descriptor_layouts = shadow_layouts;
    shadow_desc.vertex_stride = sizeof(renderer::MeshVertex);
    shadow_desc.instance_stride = sizeof(Mat4);
    shadow_desc.depth_test = true;
    shadow_desc.depth_write = true;
    shadow_desc.depth_attachment = true;
    shadow_desc.depth_format = rhi::TextureFormat::Depth32Float;
    shadow_desc.depth_only = true;
    shadow_desc.color_attachment_count = 0;
    shadow_desc.cull_back_faces = true;
    shadow_desc.front_face_clockwise = true;
    shadow_desc.depth_bias_enable = true;
    shadow_desc.depth_bias_slope = 1.5f;
    mosaic_shadow_pipeline = device->create_pipeline(shadow_desc);
    if (!mosaic_shadow_pipeline) {
        if (error != nullptr) {
            *error = "failed to create the instanced Mosaic shadow pipeline";
        }
        return false;
    }
    WHALE_LOG_INFO("game.render", "Mosaic instance path ready (unit box, {} buckets max)",
                 mosaic_buckets.size());
    return true;
}


} // namespace whale::game
