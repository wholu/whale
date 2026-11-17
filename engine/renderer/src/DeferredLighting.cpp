#include "whale/renderer/DeferredLighting.h"

#include "whale/core/Log.h"
#include "whale/renderer/AmbientVolume.h"
#include "whale/renderer/Decal.h"
#include "whale/renderer/Glint.h"
#include "whale/renderer/GlintSurfaces.h"

#include "umbra/PagedShadowMap.h"

#include <algorithm>
#include <fstream>
#include <string>

namespace whale::renderer {
namespace {

std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

constexpr u32 kGroupSize = 8;

} // namespace

DeferredLightingPass::DeferredLightingPass() = default;
DeferredLightingPass::~DeferredLightingPass() = default;

bool DeferredLightingPass::create(rhi::Device& device, const std::filesystem::path& compute_shader,
                                  bool umbra) {
    destroy();
    device_ = &device;
    umbra_ = umbra;

    static const rhi::DescriptorBinding frame_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding gbuffer_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding ibl_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding shadow_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding umbra_shadow_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding output_bindings[] = {
        {0, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding decal_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding probe_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        // Glint L2 diffuse injection: card table, page table, surface texels, indirect atlas and
        // the per-frame weight/card-count block. Empty defaults keep the set complete when the
        // surface cache or --glint-diffuse is off.
        {4, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {6, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {7, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {8, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        // Second-generation indirect atlas (glint-bounce2). An empty default plus a zero gain keeps
        // the injection identical when the lane is off.
        {9, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding layered_bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding ambient_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };

    frame_layout_ = device.create_descriptor_set_layout(frame_bindings);
    gbuffer_layout_ = device.create_descriptor_set_layout(gbuffer_bindings);
    ibl_layout_ = device.create_descriptor_set_layout(ibl_bindings);
    shadow_layout_ = device.create_descriptor_set_layout(shadow_bindings);
    if (umbra_) {
        umbra_shadow_layout_ = device.create_descriptor_set_layout(umbra_shadow_bindings);
    }
    output_layout_ = device.create_descriptor_set_layout(output_bindings);
    decal_layout_ = device.create_descriptor_set_layout(decal_bindings);
    probe_layout_ = device.create_descriptor_set_layout(probe_bindings);
    layered_layout_ = device.create_descriptor_set_layout(layered_bindings);
    ambient_layout_ = device.create_descriptor_set_layout(ambient_bindings);
    if (!frame_layout_ || !gbuffer_layout_ || !ibl_layout_ || !shadow_layout_ ||
        !output_layout_ || !decal_layout_ || !probe_layout_ || !layered_layout_ ||
        !ambient_layout_ || (umbra_ && !umbra_shadow_layout_)) {
        WHALE_LOG_ERROR("deferred", "failed to create deferred lighting descriptor layouts");
        destroy();
        return false;
    }

    rhi::SamplerDesc point_desc;
    point_desc.linear = false;
    point_desc.repeat = false;
    point_desc.mip_linear = false;
    point_sampler_ = device.create_sampler(point_desc);

    rhi::SamplerDesc ibl_desc;
    ibl_desc.linear = true;
    ibl_desc.repeat = false;
    ibl_desc.mip_linear = true;
    ibl_sampler_ = device.create_sampler(ibl_desc);

    rhi::SamplerDesc compare_desc;
    compare_desc.linear = true;
    compare_desc.repeat = false;
    compare_desc.mip_linear = false;
    compare_desc.compare = true;
    compare_desc.compare_less_or_equal = true;
    shadow_compare_sampler_ = device.create_sampler(compare_desc);

    rhi::SamplerDesc raw_desc;
    raw_desc.linear = false;
    raw_desc.repeat = false;
    raw_desc.mip_linear = false;
    shadow_raw_sampler_ = device.create_sampler(raw_desc);
    if (!point_sampler_ || !ibl_sampler_ || !shadow_compare_sampler_ || !shadow_raw_sampler_) {
        WHALE_LOG_ERROR("deferred", "failed to create deferred lighting samplers");
        destroy();
        return false;
    }
    std::string fallback_error;
    if (!cloud_shadow_fallback_.create(device, &fallback_error)) {
        WHALE_LOG_ERROR("deferred", "failed to create the cloud shadow fallback: {}", fallback_error);
        destroy();
        return false;
    }

    const std::vector<u8> code = read_binary_file(compute_shader);
    if (code.empty()) {
        WHALE_LOG_ERROR("deferred", "failed to read '{}'", compute_shader.string());
        destroy();
        return false;
    }

    // 1x1 transparent DBuffer defaults: coverage 0 makes the decal blend branch-free for every
    // pixel when the frame has no decal pass.
    const auto create_empty_decal = [&device](const char* name) {
        rhi::TextureDesc desc;
        desc.width = 1;
        desc.height = 1;
        desc.format = DecalFormats::kAlbedo;
        desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        desc.name = name;
        auto texture = device.create_texture(desc);
        if (!texture) {
            return std::unique_ptr<rhi::Texture>{};
        }
        const std::array<u8, 4> zero{0, 0, 0, 0};
        if (!device.upload_texture(*texture, zero.data(), zero.size())) {
            return std::unique_ptr<rhi::Texture>{};
        }
        return texture;
    };
    empty_decal_albedo_ = create_empty_decal("decal_albedo_empty");
    empty_decal_normal_ = create_empty_decal("decal_normal_empty");
    empty_decal_material_ = create_empty_decal("decal_material_empty");
    if (!empty_decal_albedo_ || !empty_decal_normal_ || !empty_decal_material_) {
        WHALE_LOG_ERROR("deferred", "failed to create empty decal DBuffer textures");
        destroy();
        return false;
    }

    // Glint defaults: a 1x1 RGBA16F atlas (never sampled when enabled == 0), a zeroed volume
    // block and one zeroed probe state so set 6 is complete without a GlintPass.
    const auto create_empty_probe = [&device](const char* name) {
        rhi::TextureDesc desc;
        desc.width = 1;
        desc.height = 1;
        desc.format = rhi::TextureFormat::Rgba16Float;
        desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        desc.name = name;
        auto texture = device.create_texture(desc);
        if (!texture) {
            return std::unique_ptr<rhi::Texture>{};
        }
        const std::array<f32, 4> zero{0.0f, 0.0f, 0.0f, 0.0f};
        if (!device.upload_texture(*texture, zero.data(), sizeof(zero))) {
            return std::unique_ptr<rhi::Texture>{};
        }
        return texture;
    };
    empty_probe_irradiance_ = create_empty_probe("glint_irradiance_empty");
    empty_probe_depth_ = create_empty_probe("glint_depth_empty");
    const std::array<u8, sizeof(GlintGpuVolume)> zero_volume{};
    empty_probe_volume_ = device.create_buffer(zero_volume.data(), zero_volume.size(),
                                               rhi::BufferUsage::Uniform);
    const std::array<u8, 32> zero_state{};
    empty_probe_state_ = device.create_buffer(zero_state.data(), zero_state.size(),
                                              rhi::BufferUsage::Storage);
    // L2 diffuse defaults: enough zeroed storage to satisfy the descriptor range. The shader's
    // card count is zero, so these buffers are never indexed.
    const auto create_empty_storage = [&device](u64 size) {
        std::vector<u8> zero(static_cast<usize>(size), 0u);
        return device.create_buffer(zero.data(), size, rhi::BufferUsage::Storage);
    };
    empty_glint_cards_ = create_empty_storage(sizeof(GlintGpuSurfaceCard));
    empty_glint_pages_ = create_empty_storage(sizeof(GlintGpuSurfacePage));
    empty_glint_surface_ = create_empty_storage(sizeof(u32) * 5u);
    empty_glint_indirect_ = create_empty_storage(sizeof(u32) * 2u);
    empty_glint_bounce2_ = create_empty_storage(sizeof(u32) * 2u);
    const std::array<u8, sizeof(GlintGpuDiffuseParams)> zero_diffuse{};
    empty_glint_diffuse_params_ =
        device.create_buffer(zero_diffuse.data(), zero_diffuse.size(), rhi::BufferUsage::Uniform);
    const std::array<u8, sizeof(LayeredMaterialGpu)> zero_layered{};
    empty_layered_materials_ = device.create_buffer(
        zero_layered.data(), zero_layered.size(), rhi::BufferUsage::Storage);
    const AmbientVolumeParams zero_ambient{};
    empty_ambient_params_ = device.create_buffer(&zero_ambient, sizeof(zero_ambient),
                                                 rhi::BufferUsage::Uniform);
    const std::array<u32, 1> zero_ambient_grid{0u};
    empty_ambient_grid_ = device.create_buffer(
        zero_ambient_grid.data(), sizeof(zero_ambient_grid), rhi::BufferUsage::Storage);
    if (!empty_probe_irradiance_ || !empty_probe_depth_ || !empty_probe_volume_ ||
        !empty_probe_state_ || !empty_glint_cards_ || !empty_glint_pages_ ||
        !empty_glint_surface_ || !empty_glint_indirect_ || !empty_glint_bounce2_ ||
        !empty_glint_diffuse_params_ ||
        !empty_layered_materials_ || !empty_ambient_params_ || !empty_ambient_grid_) {
        WHALE_LOG_ERROR("deferred", "failed to create the empty Glint probe defaults");
        destroy();
        return false;
    }

    const rhi::DescriptorSetLayout* layouts[] = {
        frame_layout_.get(), gbuffer_layout_.get(), ibl_layout_.get(),
        umbra_ ? umbra_shadow_layout_.get() : shadow_layout_.get(), output_layout_.get(),
        decal_layout_.get(), probe_layout_.get(), layered_layout_.get(), ambient_layout_.get()};
    rhi::ComputePipelineDesc desc;
    desc.spirv = code;
    desc.descriptor_layouts = layouts;
    desc.name = "deferred.lighting";
    pipeline_ = device.create_compute_pipeline(desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("deferred", "failed to create the deferred lighting pipeline");
        destroy();
        return false;
    }
    return true;
}

void DeferredLightingPass::destroy() {
    slots_.clear();
    empty_glint_diffuse_params_.reset();
    empty_glint_bounce2_.reset();
    empty_glint_indirect_.reset();
    empty_glint_surface_.reset();
    empty_glint_pages_.reset();
    empty_glint_cards_.reset();
    empty_layered_materials_.reset();
    empty_ambient_grid_.reset();
    empty_ambient_params_.reset();
    empty_probe_state_.reset();
    empty_probe_volume_.reset();
    empty_probe_depth_.reset();
    empty_probe_irradiance_.reset();
    empty_decal_material_.reset();
    empty_decal_normal_.reset();
    empty_decal_albedo_.reset();
    pipeline_.reset();
    cloud_shadow_fallback_.destroy();
    shadow_raw_sampler_.reset();
    shadow_compare_sampler_.reset();
    ibl_sampler_.reset();
    point_sampler_.reset();
    layered_layout_.reset();
    ambient_layout_.reset();
    probe_layout_.reset();
    decal_layout_.reset();
    output_layout_.reset();
    shadow_layout_.reset();
    umbra_shadow_layout_.reset();
    ibl_layout_.reset();
    gbuffer_layout_.reset();
    frame_layout_.reset();
    device_ = nullptr;
}

bool DeferredLightingPass::valid() const {
    return device_ != nullptr && pipeline_ != nullptr;
}

TextureHandle DeferredLightingPass::add_to_graph(FrameGraph& graph, const GBufferTargets& gbuffer,
                                                 TextureHandle shadow,
                                                 const DeferredLightingResources& resources,
                                                 const DecalTargets* decals) {
    if (!valid() || !gbuffer.valid() || !resources.valid()) {
        WHALE_LOG_ERROR("deferred", "lighting pass called without a valid pipeline or resources");
        return FrameGraph::kInvalid;
    }

    if (umbra_ && (resources.umbra_params.size() != resources.camera.size() ||
                 resources.umbra_page_tables.size() != resources.camera.size() ||
                 resources.umbra_atlas == nullptr)) {
        WHALE_LOG_ERROR("deferred", "UMBRA pipeline called without the page table resources");
        return FrameGraph::kInvalid;
    }
    rhi::TextureDesc output_desc;
    output_desc.width = gbuffer.width;
    output_desc.height = gbuffer.height;
    output_desc.format = rhi::TextureFormat::Rgba16Float;
    // TransferSrc lets the Glint reflection history copy read the lit image without an extra
    // shader. The flag changes no pixels and is harmless on the feature-off path.
    output_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                        rhi::TextureUsage::TransferSrc;
    output_desc.name = "deferred_lighting";
    const TextureHandle output = graph.create_texture(output_desc);
    if (output == FrameGraph::kInvalid) {
        return FrameGraph::kInvalid;
    }

    rhi::Texture* albedo = graph.texture(gbuffer.albedo);
    rhi::Texture* normal = graph.texture(gbuffer.normal);
    rhi::Texture* material = graph.texture(gbuffer.material);
    rhi::Texture* depth = graph.texture(gbuffer.depth);
    rhi::Texture* lit = graph.texture(output);
    if (albedo == nullptr || normal == nullptr || material == nullptr || depth == nullptr ||
        lit == nullptr) {
        WHALE_LOG_ERROR("deferred", "GBuffer handle did not resolve to a texture");
        return FrameGraph::kInvalid;
    }

    const bool has_decals = decals != nullptr && decals->valid();
    rhi::Texture* decal_albedo = has_decals ? graph.texture(decals->albedo) : nullptr;
    rhi::Texture* decal_normal = has_decals ? graph.texture(decals->normal) : nullptr;
    rhi::Texture* decal_material = has_decals ? graph.texture(decals->material) : nullptr;
    if (has_decals && (decal_albedo == nullptr || decal_normal == nullptr ||
                       decal_material == nullptr)) {
        WHALE_LOG_ERROR("deferred", "decal DBuffer handles did not resolve to textures");
        return FrameGraph::kInvalid;
    }

    const usize slot_count = resources.camera.size();
    slots_.clear();
    slots_.resize(slot_count);
    for (usize index = 0; index < slot_count; ++index) {
        FrameSlot& slot = slots_[index];
        slot.frame = device_->create_descriptor_set(*frame_layout_);
        slot.gbuffer = device_->create_descriptor_set(*gbuffer_layout_);
        slot.ibl = device_->create_descriptor_set(*ibl_layout_);
        slot.shadow = device_->create_descriptor_set(umbra_ ? *umbra_shadow_layout_ : *shadow_layout_);
        slot.output = device_->create_descriptor_set(*output_layout_);
        slot.decals = device_->create_descriptor_set(*decal_layout_);
        slot.probes = device_->create_descriptor_set(*probe_layout_);
        slot.layered = device_->create_descriptor_set(*layered_layout_);
        slot.ambient = device_->create_descriptor_set(*ambient_layout_);
        slot.glint_diffuse_params = device_->create_buffer(
            nullptr, sizeof(GlintGpuDiffuseParams), rhi::BufferUsage::Uniform);
        if (!slot.frame || !slot.gbuffer || !slot.ibl || !slot.shadow || !slot.output ||
            !slot.decals || !slot.probes || !slot.layered || !slot.ambient ||
            !slot.glint_diffuse_params) {
            WHALE_LOG_ERROR("deferred", "failed to allocate deferred lighting descriptor sets");
            slots_.clear();
            return FrameGraph::kInvalid;
        }
        slot.frame->write_uniform_buffer(0, *resources.camera[index], resources.camera[index]->size());
        slot.frame->write_uniform_buffer(1, *resources.lights[index], resources.lights[index]->size());
        slot.frame->write_uniform_buffer(2, *resources.view[index], resources.view[index]->size());

        slot.gbuffer->write_combined_image_sampler(0, *albedo, *point_sampler_);
        slot.gbuffer->write_combined_image_sampler(1, *normal, *point_sampler_);
        slot.gbuffer->write_combined_image_sampler(2, *material, *point_sampler_);
        slot.gbuffer->write_combined_image_sampler(3, *depth, *point_sampler_);

        slot.ibl->write_combined_image_sampler(0, *resources.irradiance, *ibl_sampler_);
        slot.ibl->write_combined_image_sampler(1, *resources.prefiltered, *ibl_sampler_);
        slot.ibl->write_combined_image_sampler(2, *resources.brdf_lut, *ibl_sampler_);

        if (umbra_) {
            slot.shadow->write_uniform_buffer(0, *resources.umbra_params[index],
                                              sizeof(umbra::UmbraGpuParams));
            slot.shadow->write_uniform_buffer(1, *resources.umbra_page_tables[index],
                                              sizeof(umbra::UmbraPageTableGpu));
            slot.shadow->write_combined_image_sampler(2, *resources.umbra_atlas,
                                                      *shadow_compare_sampler_);
            slot.shadow->write_combined_image_sampler(3, *resources.umbra_atlas,
                                                      *shadow_raw_sampler_);
        } else {
            slot.shadow->write_uniform_buffer(0, *resources.shadow[index],
                                              resources.shadow[index]->size());
            slot.shadow->write_combined_image_sampler(1, *resources.shadow_map,
                                                      *shadow_compare_sampler_);
            slot.shadow->write_combined_image_sampler(2, *resources.shadow_map,
                                                      *shadow_raw_sampler_);
        }

        // Volumetric cloud shadows share bindings 4/5 in both permutations. A null map or an
        // empty span selects the white/zero fallback, whose zero strength makes the receiver
        // return lit before it reads either resource.
        const rhi::Texture* cloud_shadow_map = resources.cloud_shadow_map != nullptr
                                                   ? resources.cloud_shadow_map
                                                   : cloud_shadow_fallback_.map();
        const rhi::Buffer* cloud_shadow_uniforms =
            (!resources.cloud_shadow.empty() && resources.cloud_shadow[index] != nullptr)
                ? resources.cloud_shadow[index]
                : cloud_shadow_fallback_.uniforms();
        slot.shadow->write_combined_image_sampler(4, *cloud_shadow_map,
                                                  *cloud_shadow_fallback_.sampler());
        slot.shadow->write_uniform_buffer(5, *cloud_shadow_uniforms,
                                          sizeof(CloudShadowUniforms));

        slot.output->write_storage_image(0, *lit);

        slot.decals->write_combined_image_sampler(
            0, decal_albedo != nullptr ? *decal_albedo : *empty_decal_albedo_, *point_sampler_);
        slot.decals->write_combined_image_sampler(
            1, decal_normal != nullptr ? *decal_normal : *empty_decal_normal_, *point_sampler_);
        slot.decals->write_combined_image_sampler(
            2, decal_material != nullptr ? *decal_material : *empty_decal_material_,
            *point_sampler_);

        const rhi::Texture* probe_irradiance =
            resources.probe_irradiance != nullptr ? resources.probe_irradiance
                                                  : empty_probe_irradiance_.get();
        const rhi::Texture* probe_depth =
            resources.probe_depth != nullptr ? resources.probe_depth : empty_probe_depth_.get();
        const rhi::Buffer* probe_volume =
            resources.probe_volume != nullptr ? resources.probe_volume : empty_probe_volume_.get();
        if (index < resources.probe_volumes.size() && resources.probe_volumes[index] != nullptr) {
            probe_volume = resources.probe_volumes[index];
        }
        const rhi::Buffer* probe_state =
            resources.probe_state != nullptr ? resources.probe_state : empty_probe_state_.get();
        slot.probes->write_combined_image_sampler(0, *probe_irradiance, *point_sampler_);
        slot.probes->write_combined_image_sampler(1, *probe_depth, *point_sampler_);
        slot.probes->write_uniform_buffer(2, *probe_volume, sizeof(GlintGpuVolume));
        slot.probes->write_storage_buffer(3, *probe_state, probe_state->size());

        // Glint L2 diffuse injection. All four inputs must be present and the weight non-zero;
        // otherwise the zeroed defaults keep the sky path byte-identical.
        const bool l2_diffuse =
            resources.glint_diffuse && resources.glint_diffuse_weight > 0.0f &&
            resources.glint_surface_card_count > 0u &&
            resources.glint_surface_cards != nullptr && resources.glint_surface_pages != nullptr &&
            resources.glint_surface_texels != nullptr &&
            resources.glint_surface_indirect != nullptr;
        const rhi::Buffer* l2_cards =
            l2_diffuse ? resources.glint_surface_cards : empty_glint_cards_.get();
        const rhi::Buffer* l2_pages =
            l2_diffuse ? resources.glint_surface_pages : empty_glint_pages_.get();
        const rhi::Buffer* l2_surface =
            l2_diffuse ? resources.glint_surface_texels : empty_glint_surface_.get();
        const rhi::Buffer* l2_indirect =
            l2_diffuse ? resources.glint_surface_indirect : empty_glint_indirect_.get();
        const rhi::Buffer* l2_bounce2 =
            (l2_diffuse && resources.glint_surface_bounce2 != nullptr && resources.glint_bounce2_gain > 0.0f)
                ? resources.glint_surface_bounce2
                : empty_glint_bounce2_.get();
        const rhi::Buffer* l2_params = empty_glint_diffuse_params_.get();
        if (l2_diffuse) {
            GlintGpuDiffuseParams block{};
            block.params[0] = std::clamp(resources.glint_diffuse_weight, 0.0f, 1.0f);
            block.params[1] = kGlintMaxRayRadiance;
            block.params[2] = kGlintDiffuseParentConfidence;
            // Reserved before this lane: the second-bounce gain. Zero keeps the injection on the
            // first generation, which is what makes the lane-off frame byte-identical.
            block.params[3] = l2_bounce2 == resources.glint_surface_bounce2 && resources.glint_surface_bounce2 != nullptr
                                  ? std::clamp(resources.glint_bounce2_gain, 0.0f, 1.0f)
                                  : 0.0f;
            block.config[0] = resources.glint_surface_card_count;
            block.config[1] = kGlintSurfaceIndirectSize;
            block.config[2] = kGlintSurfacePageSize;
            block.config[3] = resources.glint_surface_denoise ? 1u : 0u;
            slot.glint_diffuse_params->write(&block, sizeof(block));
            l2_params = slot.glint_diffuse_params.get();
        }
        slot.probes->write_storage_buffer(4, *l2_cards, l2_cards->size());
        slot.probes->write_storage_buffer(5, *l2_pages, l2_pages->size());
        slot.probes->write_storage_buffer(6, *l2_surface, l2_surface->size());
        slot.probes->write_storage_buffer(7, *l2_indirect, l2_indirect->size());
        slot.probes->write_uniform_buffer(8, *l2_params, sizeof(GlintGpuDiffuseParams));
        slot.probes->write_storage_buffer(9, *l2_bounce2, l2_bounce2->size());

        const rhi::Buffer* layered =
            resources.layered_materials != nullptr ? resources.layered_materials
                                                   : empty_layered_materials_.get();
        slot.layered->write_storage_buffer(0, *layered, layered->size());

        const rhi::Buffer* ambient_params = resources.ambient_volume_params != nullptr
                                                ? resources.ambient_volume_params
                                                : empty_ambient_params_.get();
        const rhi::Buffer* ambient_grid = resources.ambient_volume_grid != nullptr
                                              ? resources.ambient_volume_grid
                                              : empty_ambient_grid_.get();
        slot.ambient->write_uniform_buffer(0, *ambient_params, ambient_params->size());
        slot.ambient->write_storage_buffer(1, *ambient_grid, ambient_grid->size());
    }

    const std::array<TextureHandle, 4> reads = {gbuffer.albedo, gbuffer.normal, gbuffer.material,
                                                gbuffer.depth};
    const std::array<TextureHandle, 1> writes = {output};
    const u32 width = gbuffer.width;
    const u32 height = gbuffer.height;
    graph.add_compute_pass(
        "deferred.lighting", reads, writes, [this, width, height](rhi::CommandList& commands) {
            if (slots_.empty()) {
                return;
            }
            const usize slot =
                static_cast<usize>(device_->frame_index() % static_cast<u64>(slots_.size()));
            FrameSlot& bound = slots_[slot];
            commands.bind_compute_pipeline(*pipeline_);
            commands.bind_compute_descriptor_set(Bindings::kFrameSet, *bound.frame);
            commands.bind_compute_descriptor_set(Bindings::kGBufferSet, *bound.gbuffer);
            commands.bind_compute_descriptor_set(Bindings::kIblSet, *bound.ibl);
            commands.bind_compute_descriptor_set(Bindings::kShadowSet, *bound.shadow);
            commands.bind_compute_descriptor_set(Bindings::kOutputSet, *bound.output);
            commands.bind_compute_descriptor_set(Bindings::kDecalSet, *bound.decals);
            commands.bind_compute_descriptor_set(Bindings::kProbeSet, *bound.probes);
            commands.bind_compute_descriptor_set(Bindings::kLayeredSet, *bound.layered);
            commands.bind_compute_descriptor_set(Bindings::kAmbientSet, *bound.ambient);
            commands.dispatch((width + kGroupSize - 1) / kGroupSize,
                              (height + kGroupSize - 1) / kGroupSize, 1);
        });
    if (has_decals) {
        // Keeps decal.project alive and inserts its ColorAttachment -> ShaderRead edge.
        graph.add_read("deferred.lighting", decals->albedo);
        graph.add_read("deferred.lighting", decals->normal);
        graph.add_read("deferred.lighting", decals->material);
    }
    if (shadow != FrameGraph::kInvalid) {
        // Keeps the cascade passes live and inserts the DepthAttachment -> ShaderRead barrier.
        graph.add_read("deferred.lighting", shadow);
    }
    if (resources.probe_irradiance_handle != FrameGraph::kInvalid &&
        resources.probe_depth_handle != FrameGraph::kInvalid) {
        // Keeps glint.probe_update/probe_border alive and inserts General -> ShaderRead edges.
        graph.add_read("deferred.lighting", resources.probe_irradiance_handle);
        graph.add_read("deferred.lighting", resources.probe_depth_handle);
        graph.add_pass_dependency("deferred.lighting", "glint.probe_border");
    }
    if (resources.glint_diffuse && resources.glint_diffuse_weight > 0.0f &&
        resources.glint_surface_card_count > 0u && resources.glint_surface_cards != nullptr &&
        resources.glint_surface_indirect != nullptr) {
        // The L2 buffers are storage buffers external to the graph; the dependency is what orders
        // this pass after the radiosity integration (and the denoise filter when enabled).
        graph.add_pass_dependency(
            "deferred.lighting",
            resources.glint_surface_denoise ? "glint.surface_denoise" : "glint.surface_integrate");
    }
    return output;
}

} // namespace whale::renderer
