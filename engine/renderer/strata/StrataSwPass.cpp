#include "strata/StrataSwPass.h"

#include "whale/core/Log.h"
#include "whale/renderer/GBuffer.h"

#include <algorithm>
#include <array>
#include <bit>
#include <fstream>
#include <vector>

namespace whale::renderer::strata {
namespace {

std::vector<u8> read_binary(const std::filesystem::path& path) {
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

const rhi::DescriptorBinding kComputeBindings[] = {
    {kStrataSwBindingTriangles, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwBindingDepth, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwBindingId, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwBindingStats, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwBindingPreview, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    {kStrataSwBindingMaterials, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwBindingSkin, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwBindingSkinPalettes, rhi::DescriptorType::StorageBuffer,
     rhi::ShaderStage::Compute},
    {kStrataSwBindingSkinIndex, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
};

// Opt-in OIT descriptor layout, separate from the visibility compute layout so the default pass
// allocates nothing extra. Both OIT modules declare this exact set 0 binding table.
const rhi::DescriptorBinding kOitBindings[] = {
    {kStrataSwOitBindingTriangles, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitBindingMaterials, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitBindingAccum, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitBindingTarget, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
};

// The textured accumulation permutation declares one more binding: the sampled material array the
// visibility raster shares. It is created only when the device hosts the array, so a pass without
// descriptor indexing keeps the untextured layout, its pipeline and its bytes unchanged.
const rhi::DescriptorBinding kOitTexturedBindings[] = {
    {kStrataSwOitBindingTriangles, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitBindingMaterials, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitBindingAccum, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitBindingTarget, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitBindingTextures, rhi::DescriptorType::CombinedImageSampler,
     rhi::ShaderStage::Compute, kStrataSwGbufferTextureCapacity, true},
};

// The exact-ordering permutation's own table: triangles, materials, the fragment store, the
// per-pixel counters and the resolved target. The textured variant adds the sampled material array
// on binding 5.
const rhi::DescriptorBinding kOitExactBindings[] = {
    {kStrataSwOitExactBindingTriangles, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitExactBindingMaterials, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitExactBindingFragments, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitExactBindingCounters, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitExactBindingTarget, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
};

const rhi::DescriptorBinding kOitExactTexturedBindings[] = {
    {kStrataSwOitExactBindingTriangles, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitExactBindingMaterials, rhi::DescriptorType::StorageBuffer,
     rhi::ShaderStage::Compute},
    {kStrataSwOitExactBindingFragments, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitExactBindingCounters, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitExactBindingTarget, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {kStrataSwOitExactBindingTextures, rhi::DescriptorType::CombinedImageSampler,
     rhi::ShaderStage::Compute, kStrataSwGbufferTextureCapacity, true},
};

const rhi::DescriptorBinding kPreviewBindings[] = {
    {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
};

// Fragment-stage visibility buffers, the material table and (on the textured permutation) the
// sampled material array. The same buffers are written by the compute raster; the pipeline does
// not need a second visibility target.
const rhi::DescriptorBinding kGbufferBufferBindings[] = {
    {kStrataSwGbufferBindingTriangles, rhi::DescriptorType::StorageBuffer,
     rhi::ShaderStage::Fragment},
    {kStrataSwGbufferBindingDepth, rhi::DescriptorType::StorageBuffer,
     rhi::ShaderStage::Fragment},
    {kStrataSwGbufferBindingId, rhi::DescriptorType::StorageBuffer,
     rhi::ShaderStage::Fragment},
    {kStrataSwGbufferBindingMaterials, rhi::DescriptorType::StorageBuffer,
     rhi::ShaderStage::Fragment},
    {kStrataSwGbufferBindingSkin, rhi::DescriptorType::StorageBuffer,
     rhi::ShaderStage::Fragment},
    {kStrataSwGbufferBindingSkinIndex, rhi::DescriptorType::StorageBuffer,
     rhi::ShaderStage::Fragment},
    {kStrataSwGbufferBindingSkinPalettes, rhi::DescriptorType::StorageBuffer,
     rhi::ShaderStage::Fragment},
};

} // namespace

StrataSwPass::StrataSwPass() = default;
StrataSwPass::~StrataSwPass() = default;

bool StrataSwPass::create(rhi::Device& device, const std::filesystem::path& shader_directory,
                          const StrataSwPassDesc& desc) {
    destroy();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        WHALE_LOG_ERROR("strata", "software raster needs compute and storage-image support");
        return false;
    }
    if (desc.width == 0u || desc.height == 0u) {
        WHALE_LOG_ERROR("strata", "software raster needs a non-zero extent");
        return false;
    }

    const std::vector<u8> clear_code = read_binary(shader_directory / "strata_sw_clear.comp.spv");
 // The textured permutation binds the sampled material array, so only it can evaluate an
 // alpha mask. Everything else uses the base module, where the alpha flag is inert.
    gbuffer_textured_ = desc.gbuffer && device.capabilities().descriptor_indexing;
    const std::vector<u8> raster_code =
        read_binary(shader_directory / (gbuffer_textured_ ? "strata_sw_raster_textured.comp.spv"
                                                          : "strata_sw_raster.comp.spv"));
    const std::vector<u8> resolve_code = read_binary(shader_directory / "strata_sw_resolve.comp.spv");
    const std::vector<u8> preview_vertex =
        read_binary(shader_directory / "strata_sw_preview.vert.spv");
    const std::vector<u8> preview_fragment =
        read_binary(shader_directory / "strata_sw_preview.frag.spv");
    std::vector<u8> gbuffer_vertex;
    std::vector<u8> gbuffer_fragment;
    if (desc.gbuffer) {
        gbuffer_vertex = read_binary(shader_directory / "strata_sw_gbuffer.vert.spv");
 // Untextured permutation: same source, no sampled-image array. Used when the device has
 // no descriptor indexing, so the constant-factor resolve keeps working.
        gbuffer_fragment = read_binary(shader_directory /
                                       (gbuffer_textured_ ? "strata_sw_gbuffer.frag.spv"
                                                          : "strata_sw_gbuffer_untextured.frag.spv"));
    }
 // The opt-in OIT modules are read only when requested. When off, neither buffer is ever
 // touched, so a shader directory without them still creates the byte-identical base pass.
    std::vector<u8> oit_accum_code;
    std::vector<u8> oit_resolve_code;
    if (desc.weighted_blended_oit) {
        oit_shader_directory_ = desc.oit_shader_directory.empty() ? shader_directory
                                                                 : desc.oit_shader_directory;
        oit_accum_code = read_binary(oit_shader_directory_ / "strata_sw_oit_accum.comp.spv");
        oit_resolve_code = read_binary(oit_shader_directory_ / "strata_sw_oit_resolve.comp.spv");
    }
 // The exact-ordering permutation's modules, also read only when requested.
    std::vector<u8> oit_exact_accum_code;
    std::vector<u8> oit_exact_resolve_code;
    if (desc.oit_exact_order) {
        oit_exact_shader_directory_ = desc.oit_exact_shader_directory.empty()
                                         ? shader_directory
                                         : desc.oit_exact_shader_directory;
        oit_exact_accum_code =
            read_binary(oit_exact_shader_directory_ / "strata_sw_oit_exact_accum.comp.spv");
        oit_exact_resolve_code =
            read_binary(oit_exact_shader_directory_ / "strata_sw_oit_exact_resolve.comp.spv");
    }
    if (clear_code.empty() || raster_code.empty() || resolve_code.empty() ||
        preview_vertex.empty() || preview_fragment.empty() ||
        (desc.gbuffer && (gbuffer_vertex.empty() || gbuffer_fragment.empty())) ||
        (desc.weighted_blended_oit && (oit_accum_code.empty() || oit_resolve_code.empty())) ||
        (desc.oit_exact_order &&
         (oit_exact_accum_code.empty() || oit_exact_resolve_code.empty()))) {
        WHALE_LOG_ERROR("strata", "failed to read the software raster shaders from '{}'{}",
                      shader_directory.string(),
                      desc.weighted_blended_oit && (oit_accum_code.empty() || oit_resolve_code.empty())
                          ? " (or the OIT shader directory)"
                          : (desc.oit_exact_order ? " (or the exact-ordering OIT directory)" : ""));
        return false;
    }

    device_ = &device;
    width_ = desc.width;
    height_ = desc.height;
    resolve_mode_ = desc.resolve_mode % 3u;
    per_item_skin_records_ = desc.per_item_skin_records;
    oit_enabled_ = desc.weighted_blended_oit;
    oit_exact_order_ = desc.oit_exact_order;
    oit_backface_cull_ = desc.oit_backface_cull;
    oit_depth_start_ = desc.oit_depth_start;
    oit_exponent_ = desc.oit_exponent;
    oit_weight_floor_ = desc.oit_weight_floor;
    oit_background_ = desc.oit_background;
    oit_fragments_ = 0u;
    oit_overflows_ = 0u;

    compute_layout_ = [&] {
        std::array<rhi::DescriptorBinding, 10> bindings{};
        u32 count = 9u;
        for (u32 index = 0; index < 9u; ++index) {
            bindings[index] = kComputeBindings[index];
        }
        if (gbuffer_textured_) {
            rhi::DescriptorBinding textures{};
            textures.binding = kStrataSwBindingTextures;
            textures.type = rhi::DescriptorType::CombinedImageSampler;
            textures.stages = rhi::ShaderStage::Compute;
            textures.count = kStrataSwGbufferTextureCapacity;
            textures.partially_bound = true;
            bindings[count] = textures;
            ++count;
        }
        return device.create_descriptor_set_layout(
            std::span<const rhi::DescriptorBinding>(bindings.data(), count));
    }();
    preview_layout_ = device.create_descriptor_set_layout(kPreviewBindings);
    if (desc.gbuffer) {
        std::array<rhi::DescriptorBinding, 8> bindings{};
        u32 binding_count = 7u;
        for (u32 index = 0; index < 7u; ++index) {
            bindings[index] = kGbufferBufferBindings[index];
        }
        if (gbuffer_textured_) {
            rhi::DescriptorBinding textures{};
            textures.binding = kStrataSwGbufferBindingTextures;
            textures.type = rhi::DescriptorType::CombinedImageSampler;
            textures.stages = rhi::ShaderStage::Fragment;
            textures.count = kStrataSwGbufferTextureCapacity;
            textures.partially_bound = true;
            bindings[binding_count] = textures;
            ++binding_count;
        }
        gbuffer_layout_ = device.create_descriptor_set_layout(
            std::span<const rhi::DescriptorBinding>(bindings.data(), binding_count));
    }
    if (!compute_layout_ || !preview_layout_ || (desc.gbuffer && !gbuffer_layout_)) {
        WHALE_LOG_ERROR("strata", "failed to create the software raster descriptor layouts");
        destroy();
        return false;
    }

 // The exact-ordering permutation's layouts are built before the slots, like the weighted
 // ones: allocate_slots() creates its per-slot fragment store, counters and sets in one pass.
    if (oit_exact_order_) {
        oit_exact_layout_ = device.create_descriptor_set_layout(kOitExactBindings);
        if (!oit_exact_layout_) {
            WHALE_LOG_ERROR("strata", "failed to create the exact-ordering OIT descriptor layout");
            destroy();
            return false;
        }
        if (gbuffer_textured_ && texture_fallback_ && texture_sampler_) {
            oit_exact_textured_layout_ = device.create_descriptor_set_layout(kOitExactTexturedBindings);
            if (!oit_exact_textured_layout_) {
                WHALE_LOG_INFO("strata",
                              "exact-ordering OIT textured permutation unavailable: no sampled "
                              "material array layout");
            }
        }
    }

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = false;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    preview_sampler_ = device.create_sampler(sampler_desc);
    if (!preview_sampler_) {
        destroy();
        return false;
    }
    if (gbuffer_textured_) {
 // Material sampler: bilinear, repeat, mips. The CPU reference matches bilinear mip 0
 // with clamp-edge; fixtures stay inside [0, 1] at magnification.
        rhi::SamplerDesc texture_desc;
        texture_desc.linear = true;
        texture_desc.repeat = true;
        texture_desc.mip_linear = true;
        texture_sampler_ = device.create_sampler(texture_desc);
        const std::array<u8, 4> white{255u, 255u, 255u, 255u};
        rhi::TextureDesc fallback_desc;
        fallback_desc.width = 1u;
        fallback_desc.height = 1u;
        fallback_desc.format = rhi::TextureFormat::Rgba8Srgb;
        fallback_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        fallback_desc.name = "strata_sw_gbuffer_fallback";
        texture_fallback_ = device.create_texture(fallback_desc);
        if (!texture_sampler_ || !texture_fallback_ ||
            !device.upload_texture(*texture_fallback_, white.data(), white.size())) {
            destroy();
            return false;
        }
    }

 // Descriptor sets are allocated with a real triangle buffer bound; an empty scene uses one
 // zero record so the storage binding is never null.
    std::array<u8, sizeof(TriangleRecord)> dummy{};
    triangle_buffer_ =
        device.create_buffer(dummy.data(), dummy.size(), rhi::BufferUsage::Storage);
    const StrataSwMaterial default_material;
    material_buffer_ = device.create_buffer(&default_material, sizeof(default_material),
                                            rhi::BufferUsage::Storage);
    if (!per_item_skin_records_) {
        std::array<u8, sizeof(SkinTriangleRecord)> dummy_skin{};
        skin_buffer_ =
            device.create_buffer(dummy_skin.data(), dummy_skin.size(), rhi::BufferUsage::Storage);
        skin_bytes_ = dummy_skin.size();
        skin_record_count_ = 1u;
 // One never-read sentinel entry keeps the side-table binding valid for a scene that stays
 // fully static. The shaders only index it when the triangle's flags are positional.
        const std::array<u32, 1> dummy_skin_index = {kStrataSwNoSkinRecord};
        skin_index_buffer_ =
            device.create_buffer(dummy_skin_index.data(), dummy_skin_index.size() * sizeof(u32),
                                 rhi::BufferUsage::Storage);
        skin_index_bytes_ = dummy_skin_index.size() * sizeof(u32);
    }
 // With the per-item opt-in there is no dummy skin record and no sentinel entry at creation:
 // the skin descriptors fall back to the always-live triangle buffer (see write_compute_set),
 // which no shader reads until a positional triangle is uploaded. That keeps every binding
 // valid without allocating a record for a scene that has not uploaded any triangles yet.
 // Frame matrices followed by one identity palette so the palette binding is never null.
    std::vector<Mat4> default_skin(2u + kStrataSwMaxSkinBones, Mat4::identity());
    skin_palette_buffer_ =
        device.create_buffer(default_skin.data(), default_skin.size() * sizeof(Mat4),
                             rhi::BufferUsage::Storage);
    skin_palette_bytes_ = static_cast<u64>(default_skin.size()) * sizeof(Mat4);
    const bool skin_buffers_required = !per_item_skin_records_;
    if (!triangle_buffer_ || !material_buffer_ || !skin_palette_buffer_ ||
        (skin_buffers_required && (!skin_buffer_ || !skin_index_buffer_))) {
        destroy();
        return false;
    }

 // The OIT descriptor layout is needed by allocate_slots() to create the per-slot sets, so it
 // is built before the slots. Both opt-in pipelines share this one layout and one set per slot.
 // The textured accumulation permutation declares one more binding (the sampled material
 // array), so its layout is built here as well: allocate_slots() creates its per-slot sets in
 // the same pass.
    if (oit_enabled_) {
        oit_layout_ = device.create_descriptor_set_layout(kOitBindings);
        if (!oit_layout_) {
            WHALE_LOG_ERROR("strata", "failed to create the OIT descriptor layout");
            destroy();
            return false;
        }
        if (gbuffer_textured_ && texture_fallback_ && texture_sampler_) {
            oit_textured_layout_ = device.create_descriptor_set_layout(kOitTexturedBindings);
            if (!oit_textured_layout_) {
 // No descriptor array: the base permutation stays the only accumulation path.
                WHALE_LOG_INFO("strata",
                              "OIT textured accumulation permutation unavailable: no sampled "
                              "material array layout");
            }
        }
    }

    if (!allocate_slots(desc)) {
        destroy();
        return false;
    }

    rhi::ComputePipelineDesc compute_desc;
    compute_desc.spirv = clear_code;
    const rhi::DescriptorSetLayout* layouts[] = {compute_layout_.get()};
    compute_desc.descriptor_layouts = layouts;
    compute_desc.push_constant_size = 16;
    compute_desc.name = "strata-sw-clear";
    pipeline_clear_ = device.create_compute_pipeline(compute_desc);
    compute_desc.spirv = raster_code;
 // extent_mode + triangle_range + material_texture (material count, bound texture slots).
    compute_desc.push_constant_size = 48;
    compute_desc.name = "strata-sw-raster";
    pipeline_raster_ = device.create_compute_pipeline(compute_desc);
    compute_desc.spirv = resolve_code;
    compute_desc.push_constant_size = 16;
    compute_desc.name = "strata-sw-resolve";
    pipeline_resolve_ = device.create_compute_pipeline(compute_desc);
    if (!pipeline_clear_ || !pipeline_raster_ || !pipeline_resolve_) {
        WHALE_LOG_ERROR("strata", "failed to create the software raster compute pipelines");
        destroy();
        return false;
    }

    if (oit_enabled_) {
        const rhi::DescriptorSetLayout* oit_layouts[] = {oit_layout_.get()};
 // extent + params + config + background = four vec4 = 64 bytes of push constants.
        compute_desc.descriptor_layouts = oit_layouts;
        compute_desc.push_constant_size = 64;
        compute_desc.spirv = oit_accum_code;
        compute_desc.name = "strata-sw-oit-accum";
        pipeline_oit_accum_ = device.create_compute_pipeline(compute_desc);
        compute_desc.spirv = oit_resolve_code;
        compute_desc.name = "strata-sw-oit-resolve";
        pipeline_oit_resolve_ = device.create_compute_pipeline(compute_desc);
 // The textured accumulation permutation. It needs the sampled material array, so it is
 // created only when the device hosts one; otherwise the base permutation stays the only
 // OIT accumulation pipeline and every existing byte is unchanged.
        if (gbuffer_textured_ && texture_fallback_ && texture_sampler_ && oit_textured_layout_) {
            const std::vector<u8> oit_accum_textured_code =
                read_binary(oit_shader_directory_ / "strata_sw_oit_accum_textured.comp.spv");
            if (!oit_accum_textured_code.empty()) {
                const rhi::DescriptorSetLayout* textured_layouts[] = {oit_textured_layout_.get()};
                compute_desc.descriptor_layouts = textured_layouts;
                compute_desc.spirv = oit_accum_textured_code;
                compute_desc.name = "strata-sw-oit-accum-textured";
                pipeline_oit_accum_textured_ = device.create_compute_pipeline(compute_desc);
                if (!pipeline_oit_accum_textured_) {
                    oit_textured_layout_.reset();
                }
            }
        }
        if (!pipeline_oit_accum_ || !pipeline_oit_resolve_) {
            WHALE_LOG_ERROR("strata", "failed to create the weighted-blended OIT pipelines");
            destroy();
            return false;
        }
    }

    if (oit_exact_order_) {
        const rhi::DescriptorSetLayout* exact_layouts[] = {oit_exact_layout_.get()};
 // Same four vec4 of push constants as the weighted permutation.
        compute_desc.descriptor_layouts = exact_layouts;
        compute_desc.push_constant_size = 64;
        compute_desc.spirv = oit_exact_accum_code;
        compute_desc.name = "strata-sw-oit-exact-accum";
        pipeline_oit_exact_accum_ = device.create_compute_pipeline(compute_desc);
        compute_desc.spirv = oit_exact_resolve_code;
        compute_desc.name = "strata-sw-oit-exact-resolve";
        pipeline_oit_exact_resolve_ = device.create_compute_pipeline(compute_desc);
        if (gbuffer_textured_ && texture_fallback_ && texture_sampler_ &&
            oit_exact_textured_layout_) {
            const std::vector<u8> exact_textured_code = read_binary(
                oit_exact_shader_directory_ / "strata_sw_oit_exact_accum_textured.comp.spv");
            if (!exact_textured_code.empty()) {
                const rhi::DescriptorSetLayout* textured_layouts[] = {
                    oit_exact_textured_layout_.get()};
                compute_desc.descriptor_layouts = textured_layouts;
                compute_desc.spirv = exact_textured_code;
                compute_desc.name = "strata-sw-oit-exact-accum-textured";
                pipeline_oit_exact_accum_textured_ = device.create_compute_pipeline(compute_desc);
                if (!pipeline_oit_exact_accum_textured_) {
                    oit_exact_textured_layout_.reset();
                }
            }
        }
        if (!pipeline_oit_exact_accum_ || !pipeline_oit_exact_resolve_) {
            WHALE_LOG_ERROR("strata", "failed to create the exact-ordering OIT pipelines");
            destroy();
            return false;
        }
    }

    const rhi::DescriptorSetLayout* preview_layouts[] = {preview_layout_.get()};
    rhi::PipelineDesc preview_desc;
    preview_desc.vertex_spirv = preview_vertex;
    preview_desc.fragment_spirv = preview_fragment;
    preview_desc.descriptor_layouts = preview_layouts;
    preview_desc.vertex_stride = 0;
    preview_desc.depth_test = false;
    preview_desc.depth_write = false;
    preview_desc.cull_back_faces = false;
    preview_desc.use_swapchain_format = true;
    preview_desc.depth_attachment = false;
    preview_desc.debug_name = "strata_sw_preview";
    pipeline_preview_ = device.create_pipeline(preview_desc);
    if (!pipeline_preview_) {
        WHALE_LOG_ERROR("strata", "failed to create the software raster preview pipeline");
        destroy();
        return false;
    }

    if (desc.gbuffer) {
        const rhi::DescriptorSetLayout* gbuffer_layouts[] = {gbuffer_layout_.get()};
        rhi::PipelineDesc gbuffer_desc;
        gbuffer_desc.vertex_spirv = gbuffer_vertex;
        gbuffer_desc.fragment_spirv = gbuffer_fragment;
        gbuffer_desc.descriptor_layouts = gbuffer_layouts;
        gbuffer_desc.vertex_stride = 0;
        gbuffer_desc.depth_test = true;
        gbuffer_desc.depth_write = true;
        gbuffer_desc.depth_compare = rhi::CompareOp::Always;
        gbuffer_desc.cull_back_faces = false;
        gbuffer_desc.use_swapchain_format = false;
        const auto formats = GBufferFormats::color_formats();
        gbuffer_desc.color_format = formats[0];
        gbuffer_desc.color_format1 = formats[1];
        gbuffer_desc.color_format2 = formats[2];
        gbuffer_desc.color_format3 = formats[3];
        gbuffer_desc.color_attachment_count = GBufferFormats::kColorTargetCount;
        gbuffer_desc.depth_attachment = true;
        gbuffer_desc.depth_format = GBufferFormats::kDepth;
 // extent_material + palette_info (live palette count for the attribute stage).
        gbuffer_desc.push_constant_size = 32;
        gbuffer_desc.debug_name = gbuffer_textured_ ? "strata_sw_gbuffer" : "strata_sw_gbuffer_untextured";
        pipeline_gbuffer_ = device.create_pipeline(gbuffer_desc);
        if (!pipeline_gbuffer_) {
            WHALE_LOG_ERROR("strata", "failed to create the visibility GBuffer resolve pipeline");
            destroy();
            return false;
        }
    }

    WHALE_LOG_INFO("strata",
                 "software raster {}x{}: {} slot(s), visibility {:.2f} MB, preview {:.2f} MB, "
                 "two-pass 32-bit depth/id, {} raster permutation",
                 width_, height_, slot_count_,
                 static_cast<double>(visibility_bytes()) / (1024.0 * 1024.0),
                 static_cast<double>(preview_bytes()) / (1024.0 * 1024.0),
                 gbuffer_textured_ ? "textured alpha-mask" : "base");
    return true;
}

bool StrataSwPass::allocate_slots(const StrataSwPassDesc& desc) {
    if (device_ == nullptr || compute_layout_ == nullptr || preview_layout_ == nullptr ||
        triangle_buffer_ == nullptr) {
        return false;
    }
    slot_count_ = desc.frame_slots != 0u
                      ? std::clamp(desc.frame_slots, 1u, kStrataSwMaxFrameSlots)
                      : std::clamp(device_->frames_in_flight(), 1u, kStrataSwMaxFrameSlots);
    const u64 pixels64 = static_cast<u64>(width_) * static_cast<u64>(height_);
    if (pixels64 == 0u || pixels64 > 0xFFFFFFFFull) {
        WHALE_LOG_ERROR("strata", "software raster extent {}x{} overflows the pixel count", width_,
                      height_);
        return false;
    }
    capacity_ = static_cast<u32>(pixels64);
    const usize pixels = static_cast<usize>(pixels64);
    const u64 buffer_bytes = static_cast<u64>(pixels) * sizeof(u32);
    std::vector<u32> empty_depth(pixels, kStrataSwEmptyDepth);
 // 0xFFFFFFFF is the id-buffer empty sentinel so atomicMin can install the 1-based id.
    std::vector<u32> empty_id(pixels, 0xFFFFFFFFu);
 // The empty value of the per-pixel opaque-background key. It must match
 // kOitKeyEmpty in shaders/glsl/include/strata_sw_oit.glsl: the buffer is allocated
 // with the key words holding it so the resolve can tell "no opaque fragment reached
 // this pixel" from "one did".
    constexpr u32 kOitBackgroundKeyEmpty = 0xFFFFFFFFu;

    const std::array<u32, 4> empty_stats{};
 // Opt-in only: five u32 of fixed-point accumulators per pixel plus two counters, then
 // one opaque-background KEY per pixel, and one packed RGBA8 word per pixel plus the
 // two counters copied out for readback. Both start zeroed apart from the key words;
 // the OIT resolve clears the accumulators - and re-seeds the background key to its
 // empty value - after each record for the next frame.
    std::vector<u32> empty_oit_accum;
    std::vector<u32> empty_oit_target;
    if (oit_enabled_) {
 // Words: [0, pixels*5) accumulators, [pixels*5, pixels*5+2) the two global
 // counters and [pixels*5+2, pixels*6+2) one opaque-background KEY per pixel.
 // Every key word starts at its empty value - they are consecutive, one per
 // pixel - so the resolve can tell "no opaque fragment reached this pixel"
 // from "one did"; the winner's colour is read back from the material table
 // at resolve time, so no colour word is stored.
        empty_oit_accum.assign(pixels * 6u + 2u, 0u);
        for (usize index = pixels * 5u + 2u; index < pixels * 6u + 2u; ++index) {
            empty_oit_accum[index] = kOitBackgroundKeyEmpty;
        }
        empty_oit_target.assign(pixels + 2u, 0u);
    }

    for (u32 slot = 0; slot < slot_count_; ++slot) {
        Slot& out = slots_[slot];
        out.depth = device_->create_buffer(empty_depth.data(), buffer_bytes, rhi::BufferUsage::Storage);
        out.id = device_->create_buffer(empty_id.data(), buffer_bytes, rhi::BufferUsage::Storage);
        out.stats = device_->create_buffer(empty_stats.data(), sizeof(empty_stats),
                                           rhi::BufferUsage::Storage);
        rhi::TextureDesc preview_desc;
        preview_desc.width = width_;
        preview_desc.height = height_;
        preview_desc.format = rhi::TextureFormat::Rgba8Unorm;
        preview_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
        preview_desc.name = "strata_sw_preview";
        out.preview = device_->create_texture(preview_desc);
        out.compute_set = device_->create_descriptor_set(*compute_layout_);
        out.preview_set = device_->create_descriptor_set(*preview_layout_);
        if (gbuffer_layout_) {
            out.gbuffer_set = device_->create_descriptor_set(*gbuffer_layout_);
        }
        if (oit_enabled_) {
            const u64 oit_accum_bytes = static_cast<u64>(empty_oit_accum.size()) * sizeof(u32);
            const u64 oit_target_bytes = static_cast<u64>(empty_oit_target.size()) * sizeof(u32);
            out.oit_accum = device_->create_buffer(empty_oit_accum.data(), oit_accum_bytes,
                                                   rhi::BufferUsage::Storage);
            out.oit_target = device_->create_buffer(empty_oit_target.data(), oit_target_bytes,
                                                    rhi::BufferUsage::Storage);
            out.oit_set = device_->create_descriptor_set(*oit_layout_);
            if (oit_textured_layout_) {
                out.oit_textured_set = device_->create_descriptor_set(*oit_textured_layout_);
            }
        }
        if (oit_exact_order_) {
 // Fragment store: kStrataSwOitExactCapacity records of three u32 words per
 // pixel, plus one counter per pixel and the two global counters, then the
 // opaque-background key word per pixel appended after them, plus one
 // packed RGBA8 word per pixel and the two global counters in the target.
            const usize fragment_words =
                pixels * kStrataSwOitExactCapacity * kStrataSwOitExactWords;
            const usize counter_words = pixels + 2u + pixels;
            std::vector<u32> zero_fragments(fragment_words, 0u);
            std::vector<u32> zero_counters(counter_words, 0u);
 // The background key words start at their empty value so the resolve can
 // tell "no opaque fragment reached this pixel" from "one did". They are
 // consecutive, one per pixel, right after the two global counters; the
 // colour and lock words after them start zeroed and unheld.
            for (usize index = pixels + 2u; index < pixels + 2u + pixels; ++index) {
                zero_counters[index] = kOitBackgroundKeyEmpty;
            }
            std::vector<u32> zero_target(counter_words, 0u);
            out.oit_exact_fragments = device_->create_buffer(zero_fragments.data(),
                                                             fragment_words * sizeof(u32),
                                                             rhi::BufferUsage::Storage);
            out.oit_exact_counters = device_->create_buffer(zero_counters.data(),
                                                            counter_words * sizeof(u32),
                                                            rhi::BufferUsage::Storage);
            out.oit_target = device_->create_buffer(zero_target.data(),
                                                    counter_words * sizeof(u32),
                                                    rhi::BufferUsage::Storage);
            out.oit_exact_set = device_->create_descriptor_set(*oit_exact_layout_);
            if (oit_exact_textured_layout_) {
                out.oit_exact_textured_set =
                    device_->create_descriptor_set(*oit_exact_textured_layout_);
            }
        }
        if (!out.depth || !out.id || !out.stats || !out.preview || !out.compute_set ||
            !out.preview_set || (gbuffer_layout_ && !out.gbuffer_set) ||
            (oit_enabled_ && (!out.oit_accum || !out.oit_target || !out.oit_set)) ||
            (oit_exact_order_ &&
             (!out.oit_exact_fragments || !out.oit_exact_counters || !out.oit_target ||
              !out.oit_exact_set))) {
            WHALE_LOG_ERROR("strata", "failed to allocate software raster slot {}", slot);
            return false;
        }
        write_compute_set(slot);
        write_gbuffer_set(slot);
        write_oit_set(slot);
        out.preview_set->write_combined_image_sampler(0, *out.preview, *preview_sampler_);
    }
    return true;
}

void StrataSwPass::write_compute_set(u32 slot) {
    if (slot >= slot_count_ || !slots_[slot].compute_set) {
        return;
    }
    rhi::DescriptorSet& set = *slots_[slot].compute_set;
    set.write_storage_buffer(kStrataSwBindingTriangles, *triangle_buffer_);
    set.write_storage_buffer(kStrataSwBindingDepth, *slots_[slot].depth);
    set.write_storage_buffer(kStrataSwBindingId, *slots_[slot].id);
    set.write_storage_buffer(kStrataSwBindingStats, *slots_[slot].stats);
    set.write_storage_image(kStrataSwBindingPreview, *slots_[slot].preview);
    set.write_storage_buffer(kStrataSwBindingMaterials, *material_buffer_);
 // In the per-item layout a fully static scene has no skin/side allocation; bind the always-live
 // triangle buffer so the descriptor is never null. Static triangles fail the flags guard in
 // both shaders before touching either binding, so no shader reads it in that state.
    if (skin_buffer_ || triangle_buffer_) {
        set.write_storage_buffer(kStrataSwBindingSkin, skin_buffer_ ? *skin_buffer_ : *triangle_buffer_);
    }
    if (skin_index_buffer_ || triangle_buffer_) {
        set.write_storage_buffer(kStrataSwBindingSkinIndex,
                                 skin_index_buffer_ ? *skin_index_buffer_ : *triangle_buffer_);
    }
    if (skin_palette_buffer_) {
        set.write_storage_buffer(kStrataSwBindingSkinPalettes, *skin_palette_buffer_);
    }
    if (gbuffer_textured_ && texture_fallback_ && texture_sampler_) {
        write_texture_array(set, kStrataSwBindingTextures);
    }
}

void StrataSwPass::write_texture_array(rhi::DescriptorSet& set, u32 binding) const {
    std::vector<rhi::SampledImageBinding> images;
    images.reserve(gbuffer_textures_.size() + 1u);
    images.push_back({texture_fallback_.get(), texture_sampler_.get()});
    for (const auto& texture : gbuffer_textures_) {
        images.push_back({texture.get(), texture_sampler_.get()});
    }
    set.write_combined_image_sampler_array(binding, 0u, images);
}

void StrataSwPass::write_gbuffer_set(u32 slot) {
    if (slot >= slot_count_ || !slots_[slot].gbuffer_set || !gbuffer_layout_) {
        return;
    }
    rhi::DescriptorSet& set = *slots_[slot].gbuffer_set;
    set.write_storage_buffer(kStrataSwGbufferBindingTriangles, *triangle_buffer_);
    set.write_storage_buffer(kStrataSwGbufferBindingDepth, *slots_[slot].depth);
    set.write_storage_buffer(kStrataSwGbufferBindingId, *slots_[slot].id);
    set.write_storage_buffer(kStrataSwGbufferBindingMaterials, *material_buffer_);
 // Same fallback as the compute set: a static-only per-item scene has no skin allocation.
    if (skin_buffer_ || triangle_buffer_) {
        set.write_storage_buffer(kStrataSwGbufferBindingSkin,
                                 skin_buffer_ ? *skin_buffer_ : *triangle_buffer_);
    }
    if (skin_index_buffer_ || triangle_buffer_) {
        set.write_storage_buffer(kStrataSwGbufferBindingSkinIndex,
                                 skin_index_buffer_ ? *skin_index_buffer_ : *triangle_buffer_);
    }
    if (skin_palette_buffer_) {
        set.write_storage_buffer(kStrataSwGbufferBindingSkinPalettes, *skin_palette_buffer_);
    }
    if (gbuffer_textured_ && texture_fallback_ && texture_sampler_) {
        write_texture_array(set, kStrataSwGbufferBindingTextures);
    }
}

void StrataSwPass::write_oit_set(u32 slot) {
 // Either permutation can be live on its own: the weighted one, the exact one, or
 // (unsupported at once, but tolerated) both. The guard therefore accepts a slot when
 // at least one of them is enabled.
    if ((!oit_enabled_ && !oit_exact_order_) || slot >= slot_count_) {
        return;
    }
    if (slots_[slot].oit_set) {
        rhi::DescriptorSet& set = *slots_[slot].oit_set;
        set.write_storage_buffer(kStrataSwOitBindingTriangles, *triangle_buffer_);
        set.write_storage_buffer(kStrataSwOitBindingMaterials, *material_buffer_);
        set.write_storage_buffer(kStrataSwOitBindingAccum, *slots_[slot].oit_accum);
        set.write_storage_buffer(kStrataSwOitBindingTarget, *slots_[slot].oit_target);
    }
 // The textured permutation declares the sampled material array as well, so it needs its own
 // set with all four buffers and the array written. Without descriptor indexing this set does
 // not exist and the base set stays the only OIT binding.
    if (slots_[slot].oit_textured_set && texture_fallback_ && texture_sampler_) {
        rhi::DescriptorSet& set = *slots_[slot].oit_textured_set;
        set.write_storage_buffer(kStrataSwOitBindingTriangles, *triangle_buffer_);
        set.write_storage_buffer(kStrataSwOitBindingMaterials, *material_buffer_);
        set.write_storage_buffer(kStrataSwOitBindingAccum, *slots_[slot].oit_accum);
        set.write_storage_buffer(kStrataSwOitBindingTarget, *slots_[slot].oit_target);
        write_texture_array(set, kStrataSwOitBindingTextures);
    }
 // The exact-ordering permutation's base set: the triangle and material tables, the
 // fragment store, the per-pixel counters and the resolved target.
    if (slots_[slot].oit_exact_set && slots_[slot].oit_exact_fragments &&
        slots_[slot].oit_exact_counters) {
        rhi::DescriptorSet& set = *slots_[slot].oit_exact_set;
        set.write_storage_buffer(kStrataSwOitExactBindingTriangles, *triangle_buffer_);
        set.write_storage_buffer(kStrataSwOitExactBindingMaterials, *material_buffer_);
        set.write_storage_buffer(kStrataSwOitExactBindingFragments, *slots_[slot].oit_exact_fragments);
        set.write_storage_buffer(kStrataSwOitExactBindingCounters, *slots_[slot].oit_exact_counters);
        set.write_storage_buffer(kStrataSwOitExactBindingTarget, *slots_[slot].oit_target);
    }
 // ... and its textured set, which also binds the sampled material array.
    if (slots_[slot].oit_exact_textured_set && slots_[slot].oit_exact_fragments &&
        slots_[slot].oit_exact_counters && texture_fallback_ && texture_sampler_) {
        rhi::DescriptorSet& set = *slots_[slot].oit_exact_textured_set;
        set.write_storage_buffer(kStrataSwOitExactBindingTriangles, *triangle_buffer_);
        set.write_storage_buffer(kStrataSwOitExactBindingMaterials, *material_buffer_);
        set.write_storage_buffer(kStrataSwOitExactBindingFragments, *slots_[slot].oit_exact_fragments);
        set.write_storage_buffer(kStrataSwOitExactBindingCounters, *slots_[slot].oit_exact_counters);
        set.write_storage_buffer(kStrataSwOitExactBindingTarget, *slots_[slot].oit_target);
        write_texture_array(set, kStrataSwOitExactBindingTextures);
    }
}

std::array<u32, 16> StrataSwPass::build_oit_push(u32 triangle_base, u32 triangle_count) const {
    std::array<u32, 16> push{};
    push[0] = width_;
    push[1] = height_;
    push[2] = triangle_base;
    push[3] = triangle_count;
    push[4] = material_count_;
 // Bit 0 backface cull, bit 1 invert the composite's alpha

    push[5] = (oit_backface_cull_ ? 1u : 0u) | (oit_invert_alpha_ ? 2u : 0u);
 // Bound texture slots: slot 0 is the 1x1 fallback, so this is the uploaded count plus one.
 // The untextured module does not read it.
    push[6] = gbuffer_textured_ && !gbuffer_textures_.empty()
                  ? static_cast<u32>(gbuffer_textures_.size()) + 1u
                  : 0u;
    push[8] = std::bit_cast<u32>(oit_depth_start_);
    push[9] = std::bit_cast<u32>(oit_exponent_);
    push[10] = std::bit_cast<u32>(oit_weight_floor_);
    push[12] = std::bit_cast<u32>(oit_background_.x);
    push[13] = std::bit_cast<u32>(oit_background_.y);
    push[14] = std::bit_cast<u32>(oit_background_.z);
    push[15] = std::bit_cast<u32>(oit_background_.w);
    return push;
}

u64 StrataSwPass::oit_bytes() const {
    const u64 pixels = static_cast<u64>(capacity_);
    u64 total = 0u;
    if (oit_enabled_) {
 // Weighted permutation: five fixed-point words per pixel, the two global counters,
 // and one packed RGBA8 word per pixel plus its two counters.
        total += static_cast<u64>(slot_count_) * ((pixels * 5u + 2u) + (pixels + 2u)) * sizeof(u32);
    }
    if (oit_exact_order_) {
 // Exact-ordering permutation: kStrataSwOitExactCapacity records of three words per
 // pixel, one counter per pixel plus the two globals, and the shared target.
        total += static_cast<u64>(slot_count_) *
                 ((pixels * kStrataSwOitExactCapacity * kStrataSwOitExactWords) + (pixels + 2u) +
                  (pixels + 2u)) *
                 sizeof(u32);
    }
    return total;
}

bool StrataSwPass::resize(u32 width, u32 height) {
 // Use the pipeline/device precondition rather than valid(): a previous failed resize clears
 // the slots, and a later resize must be able to recover them.
    if (device_ == nullptr || pipeline_raster_ == nullptr || compute_layout_ == nullptr ||
        preview_layout_ == nullptr || triangle_buffer_ == nullptr) {
        return false;
    }
    if (width == 0u || height == 0u) {
        return false;
    }
    if (width == width_ && height == height_ && slots_[0].depth != nullptr &&
        slots_[0].id != nullptr) {
        return true;
    }
    const u32 previous_width = width_;
    const u32 previous_height = height_;
 // Drop the slot resources first: allocate_slots() writes into slots_[0..slot_count_).
 // The caller must be idle; the old buffers and preview textures are destroyed here.
    slots_ = {};
    width_ = width;
    height_ = height;
    StrataSwPassDesc desc;
    desc.width = width;
    desc.height = height;
    desc.frame_slots = slot_count_;
    if (!allocate_slots(desc)) {
 // Leave the pass invalid rather than half-sized; the host cannot record safely.
        width_ = previous_width;
        height_ = previous_height;
        slots_ = {};
        capacity_ = 0;
        return false;
    }
    return true;
}

void StrataSwPass::destroy() {
    slots_ = {};
    material_buffer_.reset();
    triangle_buffer_.reset();
    skin_buffer_.reset();
    skin_index_buffer_.reset();
    skin_palette_buffer_.reset();
    skin_palettes_.clear();
    skin_view_projection_ = Mat4::identity();
    skin_prev_view_projection_ = Mat4::identity();
    skin_palette_count_ = 0;
    skin_record_count_ = 0;
    per_item_skin_records_ = false;
    skin_palette_bytes_ = 0;
    skin_bytes_ = 0;
    skin_index_bytes_ = 0;
    gbuffer_textures_.clear();
    texture_fallback_.reset();
    texture_sampler_.reset();
    gbuffer_textured_ = false;
    pipeline_gbuffer_.reset();
    pipeline_preview_.reset();
    pipeline_resolve_.reset();
    pipeline_raster_.reset();
    pipeline_clear_.reset();
    pipeline_oit_resolve_.reset();
    pipeline_oit_accum_.reset();
    pipeline_oit_accum_textured_.reset();
    oit_textured_layout_.reset();
    oit_layout_.reset();
    pipeline_oit_exact_resolve_.reset();
    pipeline_oit_exact_accum_.reset();
    pipeline_oit_exact_accum_textured_.reset();
    oit_exact_textured_layout_.reset();
    oit_exact_layout_.reset();
    oit_exact_order_ = false;
    oit_enabled_ = false;
    oit_backface_cull_ = true;
    oit_depth_start_ = 0.05f;
    oit_exponent_ = 2.0f;
    oit_weight_floor_ = 1.0f / 255.0f;
    oit_background_ = {};
    oit_fragments_ = 0u;
    oit_overflows_ = 0u;
    preview_sampler_.reset();
    preview_layout_.reset();
    gbuffer_layout_.reset();
    compute_layout_.reset();
    cluster_ids_.clear();
    triangle_material_ids_.clear();
    used_material_count_ = 0;
    oob_material_fallback_count_ = 0;
    device_ = nullptr;
    slot_count_ = 1;
    width_ = 0;
    height_ = 0;
    triangle_count_ = 0;
    material_count_ = 0;
    capacity_ = 0;
    resolve_mode_ = kStrataSwResolveTriangles;
}

bool StrataSwPass::set_triangles(std::span<const StrataSwTriangle> triangles,
                                 const Mat4& view_projection,
                                 const Mat4* prev_view_projection) {
    if (!valid()) {
        return false;
    }
    const u32 new_triangle_count = static_cast<u32>(triangles.size());
    const bool has_previous_view = prev_view_projection != nullptr;
    const Mat4& previous_view = has_previous_view ? *prev_view_projection : view_projection;
    std::vector<u32> new_cluster_ids(triangles.size());
 // Keep the submitted material ids on the host so the bindless stats can be recomputed whenever
 // either the triangle list or the material table changes.
    std::vector<u32> new_triangle_material_ids(triangles.size());
    std::vector<TriangleRecord> records(std::max<usize>(triangles.size(), 1u));
 // The side table maps submission order to the compact skin table. Only positional triangles
 // own a 432-byte record; static triangles store kStrataSwNoSkinRecord and never read either
 // table. The default layout gives every positional triangle its own slot and keeps one dummy
 // record for a fully static scene, byte-for-byte as before. The per-item opt-in groups equal
 // skin inputs inside one item into a single slot and allocates nothing for a static scene.
    u32 positional_count = 0u;
    std::vector<u32> skin_indices;
    std::vector<SkinTriangleRecord> skin_records;
    if (per_item_skin_records_) {
        skin_indices = strata_sw_build_per_item_skin_index_table(triangles, has_previous_view,
                                                                 &positional_count);
 // A fully static scene pays NO side-table bytes: no triangle can index it, and the
 // descriptor falls back to the always-live triangle buffer. Keep the per-triangle
 // sentinels only when a positional triangle actually needs the lookup.
        if (positional_count == 0u) {
            skin_indices.clear();
        }
        skin_records.resize(positional_count);
    } else {
        skin_indices = strata_sw_build_skin_index_table(triangles, &positional_count);
        skin_records.resize(positional_count != 0u ? std::max<usize>(positional_count, 1u) : 1u);
    }
    const bool skin_needed = positional_count != 0u;
    for (usize index = 0; index < triangles.size(); ++index) {
        const StrataSwTriangle& source = triangles[index];
        TriangleRecord& record = records[index];
 // The previous frame is only meaningful when the caller supplied a previous view. With a
 // null matrix the previous position, palette and WPO all collapse to the current values,
 // so the GPU derives exactly the zero velocity the CPU reference reports when
 // view.has_previous_view is false.
        const bool uses_previous =
            has_previous_view &&
            (source.flags & kStrataSwTrianglePreviousPosition) != 0u;
        const Vec4 p0 = view_projection * Vec4(source.position[0], 1.0f);
        const Vec4 p1 = view_projection * Vec4(source.position[1], 1.0f);
        const Vec4 p2 = view_projection * Vec4(source.position[2], 1.0f);
        const Vec3 previous_position[3] = {
            uses_previous ? source.prev_position[0] : source.position[0],
            uses_previous ? source.prev_position[1] : source.position[1],
            uses_previous ? source.prev_position[2] : source.position[2]};
        const Vec4 q0 = previous_view * Vec4(previous_position[0], 1.0f);
        const Vec4 q1 = previous_view * Vec4(previous_position[1], 1.0f);
        const Vec4 q2 = previous_view * Vec4(previous_position[2], 1.0f);
        record.p0[0] = p0.x;
        record.p0[1] = p0.y;
        record.p0[2] = p0.z;
        record.p0[3] = p0.w;
        record.p1[0] = p1.x;
        record.p1[1] = p1.y;
        record.p1[2] = p1.z;
        record.p1[3] = p1.w;
        record.p2[0] = p2.x;
        record.p2[1] = p2.y;
        record.p2[2] = p2.z;
        record.p2[3] = p2.w;
        record.prev_p0[0] = q0.x;
        record.prev_p0[1] = q0.y;
        record.prev_p0[2] = q0.z;
        record.prev_p0[3] = q0.w;
        record.prev_p1[0] = q1.x;
        record.prev_p1[1] = q1.y;
        record.prev_p1[2] = q1.z;
        record.prev_p1[3] = q1.w;
        record.prev_p2[0] = q2.x;
        record.prev_p2[1] = q2.y;
        record.prev_p2[2] = q2.z;
        record.prev_p2[3] = q2.w;
        const Vec3* normals = source.normal;
        const Vec2* uvs = source.uv;
        const Vec4* tangents = source.tangent;
        f32* normal_out[3] = {record.n0, record.n1, record.n2};
        f32* tangent_out[3] = {record.t0, record.t1, record.t2};
        f32* uv_out[3] = {record.uv0, record.uv1, record.uv2};
        const auto safe_normalize = [](const Vec3& value, const Vec3& fallback) {
            const f32 squared = length_squared(value);
            if (!(squared > 1.0e-20f) || !std::isfinite(squared)) {
                return fallback;
            }
            return value / std::sqrt(squared);
        };
        for (u32 corner = 0; corner < 3u; ++corner) {
            const Vec3 normal = safe_normalize(normals[corner], Vec3{0.0f, 0.0f, 1.0f});
            const Vec3 tangent =
                safe_normalize(tangents[corner].xyz(), Vec3{1.0f, 0.0f, 0.0f});
            normal_out[corner][0] = normal.x;
            normal_out[corner][1] = normal.y;
            normal_out[corner][2] = normal.z;
            normal_out[corner][3] = 0.0f;
            tangent_out[corner][0] = tangent.x;
            tangent_out[corner][1] = tangent.y;
            tangent_out[corner][2] = tangent.z;
            tangent_out[corner][3] = tangents[corner].w;
            uv_out[corner][0] = uvs[corner].x;
            uv_out[corner][1] = uvs[corner].y;
            uv_out[corner][2] = 0.0f;
            uv_out[corner][3] = 0.0f;
        }
        record.cluster_id = source.cluster_id;
        record.color = source.color & 0x00FFFFFFu;
        record.flags = source.flags;
        record.material_id = source.material_id;
        new_triangle_material_ids[index] = source.material_id;
        new_cluster_ids[index] = source.cluster_id;

 // The skin record keeps the current/previous vertex positions, influences and palette
 // indices. The compact side table names this triangle's record; the raster writes the
 // resolved clip positions in its depth dispatch and the fragment resolve reads them from
 // that record. A static triangle never reads either table.
 // In the per-item layout several triangles can name the same slot; their skin inputs and
 // therefore their resolved clip positions are bit-identical by the grouping key, so the
 // repeated write is benign. The explicit bound mirrors the shader guard: a missing entry
 // is static, never an OOB read.
        const u32 skin_slot =
            index < skin_indices.size() ? skin_indices[index] : kStrataSwNoSkinRecord;
        if (skin_slot != kStrataSwNoSkinRecord && skin_slot < skin_records.size()) {
            SkinTriangleRecord& skin = skin_records[skin_slot];
            for (u32 corner = 0; corner < 3u; ++corner) {
                skin.bind_p[corner] = Vec4(source.position[corner], 1.0f);
                skin.prev_bind_p[corner] =
                    Vec4(uses_previous ? source.prev_position[corner] : source.position[corner],
                         1.0f);
                skin.joints[corner] = source.skin_joints[corner];
                skin.weights[corner] = source.skin_weights[corner];
                skin.wpo_corner[corner] = Vec4(source.wpo_corner[corner], 0.0f);
                skin.prev_wpo_corner[corner] = Vec4(
                    uses_previous ? source.wpo_prev_corner[corner] : source.wpo_corner[corner],
                    0.0f);
            }
            skin.wpo = Vec4(source.wpo_offset, 0.0f);
            skin.prev_wpo =
                Vec4(uses_previous ? source.wpo_prev_offset : source.wpo_offset, 0.0f);
            skin.meta[0] = source.skin_palette;
            skin.meta[1] = uses_previous ? source.prev_skin_palette : source.skin_palette;
            skin.meta[2] = source.flags;
            skin.meta[3] = 0u;
            skin.clip_p[0] = Vec4(p0.x, p0.y, p0.z, p0.w);
            skin.clip_p[1] = Vec4(p1.x, p1.y, p1.z, p1.w);
            skin.clip_p[2] = Vec4(p2.x, p2.y, p2.z, p2.w);
            skin.prev_clip_p[0] = Vec4(q0.x, q0.y, q0.z, q0.w);
            skin.prev_clip_p[1] = Vec4(q1.x, q1.y, q1.z, q1.w);
            skin.prev_clip_p[2] = Vec4(q2.x, q2.y, q2.z, q2.w);
        }
    }
 // The default layout has no positional triangle to look up in a static scene, so it uploads
 // one never-read sentinel entry instead of N. The per-item layout leaves both tables empty;
 // the descriptors fall back to the triangle buffer and the shaders never read them.
    if (!skin_needed && !per_item_skin_records_) {
        skin_indices.assign(1u, kStrataSwNoSkinRecord);
    }
    const u64 new_skin_bytes =
        static_cast<u64>(skin_records.size()) * sizeof(SkinTriangleRecord);
    const u64 new_skin_index_bytes =
        static_cast<u64>(skin_indices.size()) * sizeof(u32);
 // create_buffer(data, ...) submits and waits for idle, so the previous buffers are no longer
 // referenced when they are replaced below. Call this outside begin_frame()/end_frame(), as
 // the StrataSwPass contract says. All four buffers and the palette table are built before
 // any member or descriptor is touched; a failure leaves the previous upload fully live.
    auto buffer = device_->create_buffer(records.data(),
                                         static_cast<u64>(records.size()) * sizeof(TriangleRecord),
                                         rhi::BufferUsage::Storage);
 // create_buffer() rejects a zero size, so a static per-item scene skips the two allocations
 // entirely. The descriptor fallback keeps the bindings valid without a dummy record.
    std::unique_ptr<rhi::Buffer> skin;
    std::unique_ptr<rhi::Buffer> skin_index;
    if (new_skin_bytes != 0u) {
        skin = device_->create_buffer(skin_records.data(), new_skin_bytes,
                                      rhi::BufferUsage::Storage);
    }
    if (new_skin_index_bytes != 0u) {
        skin_index = device_->create_buffer(skin_indices.data(), new_skin_index_bytes,
                                            rhi::BufferUsage::Storage);
    }
    auto palette = build_skin_palette_buffer(skin_palettes_, view_projection, previous_view);
    if (!buffer || !palette || (new_skin_bytes != 0u && !skin) ||
        (new_skin_index_bytes != 0u && !skin_index)) {
        return false;
    }
    triangle_buffer_ = std::move(buffer);
    if (new_skin_bytes == 0u) {
        skin_buffer_.reset();
    } else {
        skin_buffer_ = std::move(skin);
    }
    if (new_skin_index_bytes == 0u) {
        skin_index_buffer_.reset();
    } else {
        skin_index_buffer_ = std::move(skin_index);
    }
    skin_palette_buffer_ = std::move(palette);
    skin_view_projection_ = view_projection;
    skin_prev_view_projection_ = previous_view;
    skin_palette_count_ = static_cast<u32>(skin_palettes_.size());
    skin_record_count_ = static_cast<u32>(skin_records.size());
    skin_bytes_ = new_skin_bytes;
    skin_index_bytes_ = new_skin_index_bytes;
    cluster_ids_ = std::move(new_cluster_ids);
    triangle_material_ids_ = std::move(new_triangle_material_ids);
    triangle_count_ = new_triangle_count;
    update_material_stats();
    for (u32 slot = 0; slot < slot_count_; ++slot) {
        write_compute_set(slot);
        write_gbuffer_set(slot);
        write_oit_set(slot);
    }
    return true;
}

bool StrataSwPass::set_skin_palettes(std::span<const StrataSwSkinPalette> palettes) {
 // valid() is not required: this is a table upload like set_materials(), and a pass whose
 // storage is being reallocated keeps its previous table.
    if (device_ == nullptr) {
        return false;
    }
    if (palettes.size() > kStrataSwMaxSkinPalettes) {
        WHALE_LOG_WARN("strata", "skin palette table is full ({} slots); {} requested",
                     kStrataSwMaxSkinPalettes, palettes.size());
        return false;
    }
    auto buffer = build_skin_palette_buffer(palettes, skin_view_projection_,
                                            skin_prev_view_projection_);
    if (!buffer) {
        return false;
    }
    skin_palettes_.assign(palettes.begin(), palettes.end());
    skin_palette_buffer_ = std::move(buffer);
    skin_palette_count_ = static_cast<u32>(skin_palettes_.size());
    const u64 palette_matrices =
        palettes.empty()
            ? static_cast<u64>(2u + kStrataSwMaxSkinBones)
            : 2ull + static_cast<u64>(palettes.size()) * kStrataSwMaxSkinBones;
    skin_palette_bytes_ = palette_matrices * sizeof(Mat4);
    write_skin_descriptors();
    return true;
}

std::unique_ptr<rhi::Buffer>
StrataSwPass::build_skin_palette_buffer(std::span<const StrataSwSkinPalette> palettes,
                                        const Mat4& view_projection,
                                        const Mat4& prev_view_projection) const {
    if (device_ == nullptr) {
        return nullptr;
    }
 // Header: current view-projection and previous view-projection, both consumed by the
 // raster's vertex stage. Then one padded 128-matrix block per accepted palette.
    std::vector<Mat4> matrices(
        2u + static_cast<usize>(palettes.size()) * kStrataSwMaxSkinBones, Mat4::identity());
    matrices[0] = view_projection;
    matrices[1] = prev_view_projection;
    for (usize palette_index = 0; palette_index < palettes.size(); ++palette_index) {
        const StrataSwSkinPalette& source = palettes[palette_index];
        const usize base = 2u + palette_index * kStrataSwMaxSkinBones;
        const usize live = std::min<usize>(source.bone_count, kStrataSwMaxSkinBones);
        for (usize bone = 0; bone < live; ++bone) {
            matrices[base + bone] = source.bones[bone];
        }
    }
 // Keep one identity palette when the table is empty so the descriptor is never null and a
 // skinned triangle's out-of-range index falls back to the bind pose.
    if (matrices.size() == 2u) {
        matrices.resize(2u + kStrataSwMaxSkinBones, Mat4::identity());
    }
    return device_->create_buffer(matrices.data(), matrices.size() * sizeof(Mat4),
                                  rhi::BufferUsage::Storage);
}

void StrataSwPass::write_skin_descriptors() {
    for (u32 slot = 0; slot < slot_count_; ++slot) {
        write_compute_set(slot);
        write_gbuffer_set(slot);
        write_oit_set(slot);
    }
}

bool StrataSwPass::set_materials(std::span<const StrataSwMaterial> materials) {
    if (!valid()) {
        return false;
    }
    std::vector<StrataSwMaterial> records(materials.begin(), materials.end());
    if (records.empty()) {
        records.push_back(StrataSwMaterial{});
    }
    const u32 new_material_count = static_cast<u32>(records.size());
    const u64 bytes = static_cast<u64>(records.size()) * sizeof(StrataSwMaterial);
    auto buffer = device_->create_buffer(records.data(), bytes, rhi::BufferUsage::Storage);
    if (!buffer) {
 // Keep the old buffer/count so a failed upload cannot expose a count that
 // indexes past the bound material table.
        return false;
    }
    material_buffer_ = std::move(buffer);
    material_count_ = new_material_count;
    update_material_stats();
    for (u32 slot = 0; slot < slot_count_; ++slot) {
        write_compute_set(slot);
        write_gbuffer_set(slot);
        write_oit_set(slot);
    }
    return true;
}

void StrataSwPass::update_material_stats() {
 // Bindless-style table lookup: the live table size is the only authority on whether an id is
 // in range. The same resolver is used by the CPU raster oracle (StrataSwRaster.h), so the
 // pass counters and the composite's oob_material_fallbacks describe the same rule.
    std::vector<bool> used(material_count_, false);
    u32 used_count = 0u;
    u32 oob_count = 0u;
    for (const u32 raw : triangle_material_ids_) {
        const u32 resolved = strata_sw_resolve_material_index(raw, material_count_);
        if (resolved == kStrataSwNoMaterial) {
            ++oob_count;
        } else if (!used[resolved]) {
            used[resolved] = true;
            ++used_count;
        }
    }
    used_material_count_ = used_count;
    oob_material_fallback_count_ = oob_count;
}

bool StrataSwPass::set_textures(std::span<const StrataSwTexture> textures,
                                std::vector<u32>* slots) {
    if (!valid() || !gbuffer_textured_ || texture_fallback_ == nullptr) {
        return false;
    }
    if (textures.size() + 1u > kStrataSwGbufferTextureCapacity) {
        WHALE_LOG_WARN("strata", "visibility GBuffer texture table is full ({} slots)",
                     kStrataSwGbufferTextureCapacity);
        return false;
    }
 // Validate every payload before allocating or destroying anything: a rejected replacement
 // must leave the current table and its descriptor sets usable.
    for (const StrataSwTexture& source : textures) {
        if (!source.valid()) {
            WHALE_LOG_WARN("strata", "visibility GBuffer texture {}x{} has no RGBA8 payload",
                         source.width, source.height);
            return false;
        }
    }
    std::vector<std::unique_ptr<rhi::Texture>> created;
    created.reserve(textures.size());
    for (const StrataSwTexture& source : textures) {
        rhi::TextureDesc desc;
        desc.width = source.width;
        desc.height = source.height;
        desc.format = source.format == StrataSwTextureFormat::Rgba8Srgb
                          ? rhi::TextureFormat::Rgba8Srgb
                          : rhi::TextureFormat::Rgba8Unorm;
        desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        desc.name = "strata_sw_gbuffer_texture";
        auto texture = device_->create_texture(desc);
        if (!texture || !device_->upload_texture(*texture, source.rgba.data(),
                                                 source.rgba.size())) {
            return false;
        }
        created.push_back(std::move(texture));
    }
 // The descriptor sets reference every uploaded texture for the pass lifetime; retire the
 // previous frame before swapping the table. Setup-time API, like set_triangles().
    device_->wait_idle();
    gbuffer_textures_.clear();
    for (auto& texture : created) {
        gbuffer_textures_.push_back(std::move(texture));
    }
    const usize first_slot = 1u;
    if (slots != nullptr) {
        slots->clear();
        for (usize index = first_slot; index <= gbuffer_textures_.size(); ++index) {
            slots->push_back(static_cast<u32>(index));
        }
    }
    for (u32 slot = 0; slot < slot_count_; ++slot) {
        write_compute_set(slot);
        write_gbuffer_set(slot);
        write_oit_set(slot);
    }
    return true;
}

rhi::Texture* StrataSwPass::preview_texture_for_slot(u32 slot) const {
    if (slot >= slot_count_ || !slots_[slot].preview) {
        return nullptr;
    }
    return slots_[slot].preview.get();
}

rhi::Texture* StrataSwPass::preview_texture(u64 frame_index) const {
    return preview_texture_for_slot(static_cast<u32>(frame_index % slot_count_));
}

bool StrataSwPass::record(rhi::CommandList& commands, u64 frame_index) {
    if (!valid()) {
        return false;
    }
    const u32 slot = static_cast<u32>(frame_index % slot_count_);
    Slot& target = slots_[slot];
    if (!target.compute_set || !target.preview) {
        return false;
    }
    last_record_slot_ = slot;

 // The graph transitions this texture to General for the declared compute write; outside a
 // graph (unit tests) this is the transition that makes imageStore legal.
    commands.transition(*target.preview, rhi::TextureLayout::General);

    const std::array<u32, 4> extent = {width_, height_, 0u, 0u};
    commands.bind_compute_pipeline(*pipeline_clear_);
    commands.bind_compute_descriptor_set(0, *target.compute_set);
    commands.push_compute_constants(extent.data(), static_cast<u32>(sizeof(extent)));
    commands.dispatch((width_ + 7u) / 8u, (height_ + 7u) / 8u, 1u);
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);

    if (triangle_count_ != 0u) {
        commands.bind_compute_pipeline(*pipeline_raster_);
        commands.bind_compute_descriptor_set(0, *target.compute_set);
 // One workgroup per triangle; chunk the dispatch to the device's X workgroup limit so a
 // scene above ~65k triangles cannot issue an invalid dispatch. The shader adds the base
 // offset from the push constant.
        const u32 max_groups =
            std::max(1u, device_->capabilities().max_compute_workgroup_counts[0]);
        const u32 texture_slots =
            gbuffer_textured_ ? static_cast<u32>(gbuffer_textures_.size()) + 1u : 0u;
        if (material_count_ == 0u && gbuffer_textured_) {
            WHALE_LOG_WARN("strata", "raster dispatch has no material record; alpha masks stay opaque");
        }
        const auto dispatch_mode = [&](u32 mode) {
            for (u32 base = 0; base < triangle_count_; base += max_groups) {
                const u32 count = std::min(max_groups, triangle_count_ - base);
                const std::array<u32, 12> push = {width_,          height_,
                                                  mode,           1u,
                                                  base,           count,
                                                  0u,             0u,
                                                  material_count_, texture_slots,
                                                  skin_palette_count_, 0u};
                commands.push_compute_constants(push.data(),
                                                static_cast<u32>(sizeof(push)));
                commands.dispatch(count, 1u, 1u);
                commands.memory_barrier(rhi::MemoryScope::Compute,
                                        rhi::MemoryScope::Compute);
            }
        };
 // mode 0 = depth, then mode 1 = id against the stored depth. Both are unchanged by the
 // opt-in: the OIT dispatch below only reads the shared triangle/material tables.
        dispatch_mode(0u);
        dispatch_mode(1u);
    }

 // The counted splat side for both OIT permutations. Every submitted triangle
 // reaches the OIT dispatch, so the count is the triangle count, and the gate
 // mirrors it on both the accumulation and the resolve side: the reference's rule from the

 // two sides of the gate test the same thing, and neither runs when it fails.
    oit_splat_triangles_ = triangle_count_;
    oit_dispatches_ = 0u;

    if (oit_enabled_ && triangle_count_ != 0u) {
 // Third (fragment) dispatch: one workgroup per triangle, chunked by the device's X limit
 // exactly like the raster. Fixed-point u32 atomics accumulate the weighted sums; no float
 // atomics are used. The textured permutation is picked only when the device hosts the
 // sampled material array AND textures were uploaded; otherwise the base permutation runs
 // and its bytes are unchanged. An empty triangle list skips accumulation because the
 // previous resolve (or the zeroed allocation) already cleared the slots.
        const bool textured_accum =
            pipeline_oit_accum_textured_ != nullptr && target.oit_textured_set != nullptr &&
            texture_fallback_ != nullptr && !gbuffer_textures_.empty();
        commands.bind_compute_pipeline(textured_accum ? *pipeline_oit_accum_textured_
                                                     : *pipeline_oit_accum_);
        commands.bind_compute_descriptor_set(0,
                                             textured_accum ? *target.oit_textured_set
                                                            : *target.oit_set);
        const u32 max_groups =
            std::max(1u, device_->capabilities().max_compute_workgroup_counts[0]);
        for (u32 base = 0u; base < triangle_count_; base += max_groups) {
            const u32 count = std::min(max_groups, triangle_count_ - base);
            const std::array<u32, 16> push = build_oit_push(base, count);
            commands.push_compute_constants(push.data(), static_cast<u32>(sizeof(push)));
            commands.dispatch(count, 1u, 1u);
            commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
            ++oit_dispatches_;
        }
 // Resolve dispatch: writes one packed RGBA8 word per pixel plus the two counters to the
 // tail, then clears the accumulators for the next frame. Norm > 0 is the only guard, so a
 // lone low-opacity layer with a floored weight still shows its colour.
        commands.bind_compute_pipeline(*pipeline_oit_resolve_);
        commands.bind_compute_descriptor_set(0, *target.oit_set);
        const std::array<u32, 16> resolve_push = build_oit_push(0u, 0u);
        commands.push_compute_constants(resolve_push.data(), static_cast<u32>(sizeof(resolve_push)));
        commands.dispatch((width_ + 7u) / 8u, (height_ + 7u) / 8u, 1u);
        commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::All);
        ++oit_dispatches_;
    }

    if (oit_exact_order_ && triangle_count_ != 0u) {
 // The exact-ordering permutation's own dispatches. The accumulation appends one
 // fragment per covered pixel into the per-pixel lists (chunked exactly like the
 // raster, so a scene above the device's X workgroup limit still dispatches), and the
 // resolve sorts each pixel's list and composites it back-to-front, then clears the
 // counters for the next record. The textured permutation is picked only when the
 // device hosts the sampled material array and textures were uploaded.
        const bool textured_exact =
            pipeline_oit_exact_accum_textured_ != nullptr && target.oit_exact_textured_set != nullptr &&
            texture_fallback_ != nullptr && !gbuffer_textures_.empty();
        commands.bind_compute_pipeline(textured_exact ? *pipeline_oit_exact_accum_textured_
                                                     : *pipeline_oit_exact_accum_);
        commands.bind_compute_descriptor_set(
            0, textured_exact ? *target.oit_exact_textured_set : *target.oit_exact_set);
        const u32 max_groups =
            std::max(1u, device_->capabilities().max_compute_workgroup_counts[0]);
        for (u32 base = 0u; base < triangle_count_; base += max_groups) {
            const u32 count = std::min(max_groups, triangle_count_ - base);
            const std::array<u32, 16> push = build_oit_push(base, count);
            commands.push_compute_constants(push.data(), static_cast<u32>(sizeof(push)));
            commands.dispatch(count, 1u, 1u);
            commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
            ++oit_dispatches_;
        }
 // Resolve dispatch: one workgroup of 64 lanes per 64 pixels, so
 // gl_GlobalInvocationID.xy addresses the pixel directly. The shader clears the
 // per-pixel list and counters after reading them, so no extra clear dispatch is
 // needed for the next record.
        commands.bind_compute_pipeline(*pipeline_oit_exact_resolve_);
        commands.bind_compute_descriptor_set(
            0, textured_exact ? *target.oit_exact_textured_set : *target.oit_exact_set);
        const std::array<u32, 16> resolve_push = build_oit_push(0u, 0u);
        commands.push_compute_constants(resolve_push.data(),
                                        static_cast<u32>(sizeof(resolve_push)));
        commands.dispatch((width_ + 63u) / 64u, height_, 1u);
        commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::All);
        ++oit_dispatches_;
    }

 // Nothing splats: no permutation dispatched, so the readback produces the
 // background the skipped resolve would have written without a device copy.
    oit_skipped_ = oit_enabled_ || oit_exact_order_ ? (oit_dispatches_ == 0u) : false;

    const std::array<u32, 4> resolve_push = {width_, height_, resolve_mode_, 0u};
    commands.bind_compute_pipeline(*pipeline_resolve_);
    commands.bind_compute_descriptor_set(0, *target.compute_set);
    commands.push_compute_constants(resolve_push.data(),
                                    static_cast<u32>(sizeof(resolve_push)));
    commands.dispatch((width_ + 7u) / 8u, (height_ + 7u) / 8u, 1u);
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::All);
    return true;
}

void StrataSwPass::record_gbuffer(rhi::CommandList& commands, u32 output_width,
                                  u32 output_height, u64 frame_index) {
    if (!valid() || pipeline_gbuffer_ == nullptr || output_width == 0u ||
        output_height == 0u) {
        return;
    }
    if (output_width != width_ || output_height != height_) {
 // The visibility buffers were allocated at the pass extent. Rejecting here keeps
 // the shader from indexing past them; the host must recreate/resize the pass.
        WHALE_LOG_ERROR("strata",
                      "visibility GBuffer output {}x{} does not match the pass extent {}x{}",
                      output_width, output_height, width_, height_);
        return;
    }
    const u32 slot = static_cast<u32>(frame_index % slot_count_);
    Slot& target = slots_[slot];
    if (!target.gbuffer_set) {
        return;
    }
    commands.bind_pipeline(*pipeline_gbuffer_);
    commands.bind_descriptor_set(0, *target.gbuffer_set);
    const u32 texture_slots =
        gbuffer_textured_ ? static_cast<u32>(gbuffer_textures_.size()) + 1u : 0u;
    const std::array<u32, 8> push = {output_width, output_height, material_count_, texture_slots,
                                     skin_palette_count_, 0u, 0u, 0u};
    commands.push_constants(push.data(), static_cast<u32>(sizeof(push)));
 // Positive height: the visibility rows are top-down and gl_FragCoord.y addresses them
 // directly. A negative-height viewport here would flip the resolve relative to the key image.
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(output_width),
                          static_cast<f32>(output_height));
    commands.set_scissor(0, 0, output_width, output_height);
    commands.draw(6u);
}

void StrataSwPass::record_preview(rhi::CommandList& commands, u32 output_width,
                                  u32 output_height) {
    if (!valid() || output_width == 0u || output_height == 0u) {
        return;
    }
    const u32 slot = last_record_slot_;
    Slot& target = slots_[slot];
    if (!target.preview_set) {
        return;
    }
    commands.bind_pipeline(*pipeline_preview_);
    commands.bind_descriptor_set(0, *target.preview_set);
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(output_width),
                          static_cast<f32>(output_height));
    commands.set_scissor(0, 0, output_width, output_height);
    commands.draw(6u);
}

bool StrataSwPass::readback(u64 frame_index, StrataSwImage& out) const {
    out = {};
    if (!valid()) {
        return false;
    }
    const u32 slot = static_cast<u32>(frame_index % slot_count_);
    const Slot& source = slots_[slot];
    if (!source.depth || !source.id || !source.stats) {
        return false;
    }
    const u64 buffer_bytes = static_cast<u64>(capacity_) * sizeof(u32);
    auto depth_staging = device_->create_buffer(nullptr, buffer_bytes, rhi::BufferUsage::Staging);
    auto id_staging = device_->create_buffer(nullptr, buffer_bytes, rhi::BufferUsage::Staging);
    auto stats_staging = device_->create_buffer(nullptr, 4u * sizeof(u32), rhi::BufferUsage::Staging);
    if (!depth_staging || !id_staging || !stats_staging) {
        return false;
    }
    const bool recorded = device_->submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(*source.depth, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.buffer_barrier(*source.id, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.buffer_barrier(*source.stats, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*source.depth, *depth_staging, buffer_bytes);
        commands.copy_buffer(*source.id, *id_staging, buffer_bytes);
        commands.copy_buffer(*source.stats, *stats_staging, 4u * sizeof(u32));
        commands.buffer_barrier(*depth_staging, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
        commands.buffer_barrier(*id_staging, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
        commands.buffer_barrier(*stats_staging, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    });
    if (!recorded) {
        return false;
    }
    std::vector<u32> depth(static_cast<usize>(capacity_));
    std::vector<u32> id(static_cast<usize>(capacity_));
    std::array<u32, 4> stats{};
    if (!depth_staging->read(depth.data(), buffer_bytes) ||
        !id_staging->read(id.data(), buffer_bytes) ||
        !stats_staging->read(stats.data(), sizeof(stats))) {
        return false;
    }

    out = strata_sw_clear_image(width_, height_);
    if (!out.valid()) {
        return false;
    }
    for (usize index = 0; index < depth.size(); ++index) {
        const u32 triangle_id = id[index];
        if (triangle_id == 0xFFFFFFFFu) {
            continue;
        }
        out.keys[index] = strata_sw_pack_key(depth[index], triangle_id);
        if (triangle_id - 1u < cluster_ids_.size()) {
            out.cluster[index] = cluster_ids_[triangle_id - 1u] + 1u;
        }
        ++out.stats.covered;
    }
    out.stats.triangles = triangle_count_;
    out.stats.fragments = stats[0];
    out.stats.subpixel = stats[2];
    out.stats.alpha_discarded = stats[3];
    return true;
}

bool StrataSwPass::readback(u64 frame_index, StrataSwOitTarget& out) const {
    out = {};
 // The exact-ordering permutation owns the same target word layout (one packed RGBA8 per
 // pixel plus the two global counters), so either permutation feeds this readback.
    if (!valid() || (!oit_enabled_ && !oit_exact_order_)) {
        return false;
    }
 // The gate's host side: when the counted splat list was empty, record() issued no
 // OIT dispatch and the target never received one. The skipped resolve would have
 // produced exactly this - background colour over an empty accumulator (norm == 0,
 // transmittance == 1) with zero counters - so the result is produced on the host
 // and the device copy is the cost that is not paid.
    if (oit_skipped_) {
 // An empty accumulator: norm == 0 and transmittance == 1, which is the
 // resolve's "background" branch, and alpha is background.w for the same
 // reason (the (1 - T) term vanishes). Packed with the same rounding the
 // oracle and the shader use, so the three agree byte-for-byte.
        const Vec4 color = oit_background_;
        const auto byte = [](f32 value) -> u32 {
            return static_cast<u32>(std::floor(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f));
        };
        const u32 word = byte(color.x) | (byte(color.y) << 8u) | (byte(color.z) << 16u) |
                         (byte(color.w) << 24u);
        out.width = width_;
        out.height = height_;
        out.pixels_rgba8.assign(static_cast<usize>(capacity_), word);
        out.stats.accumulated_fragments = 0u;
        out.stats.overflow_saturates = 0u;
        oit_fragments_ = 0u;
        oit_overflows_ = 0u;
        return true;
    }
    const u32 slot = static_cast<u32>(frame_index % slot_count_);
    const Slot& source = slots_[slot];
    if (!source.oit_target) {
        return false;
    }
    const usize words = static_cast<usize>(capacity_) + 2u;
    const u64 bytes = static_cast<u64>(words) * sizeof(u32);
    auto staging = device_->create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
    if (!staging) {
        return false;
    }
    const bool recorded = device_->submit_immediate([&](rhi::CommandList& commands) {
        commands.buffer_barrier(*source.oit_target, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*source.oit_target, *staging, bytes);
        commands.buffer_barrier(*staging, rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::HostRead);
    });
    if (!recorded) {
        return false;
    }
    std::vector<u32> raw(words);
    if (!staging->read(raw.data(), bytes)) {
        return false;
    }
    out.width = width_;
    out.height = height_;
    out.pixels_rgba8.assign(raw.begin(), raw.begin() + static_cast<isize>(capacity_));
    out.stats.accumulated_fragments = raw[static_cast<usize>(capacity_)];
    out.stats.overflow_saturates = raw[static_cast<usize>(capacity_) + 1u];
    oit_fragments_ = out.stats.accumulated_fragments;
    oit_overflows_ = out.stats.overflow_saturates;
    return true;
}

} // namespace whale::renderer::strata
