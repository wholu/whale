#include "whale/renderer/LocalFogSplatPass.h"

#include "whale/core/Log.h"
#include "whale/rhi/Device.h"

#include <array>

namespace whale::renderer {
namespace {

const rhi::DescriptorBinding kBindings[]{
    {0u, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {1u, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {2u, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    {3u, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
};

constexpr u32 kParamsFloats = 24u;

} // namespace

LocalFogSplatPass::~LocalFogSplatPass() {
    destroy();
}

bool LocalFogSplatPass::create(rhi::Device& device, std::span<const u8> spirv) {
    return create(device, spirv, false);
}

bool LocalFogSplatPass::create(rhi::Device& device, std::span<const u8> spirv, bool high_capacity) {
    destroy();
    device_ = &device;
    high_capacity_ = high_capacity;


    // to 256 view volumes; through local_fog's opt-in capacity constants.
    // lfv_splat.comp indexes records[]/tile_data[] through runtime-sized arrays whose stride and
    // count come from the params buffer, so no shader constant needs changing. The legacy branch
    // keeps the original 16-record / 4608-word expressions and allocations byte-for-byte.
    const u32 record_capacity =
        high_capacity_ ? local_fog::kHighCapacityMaxVolumes : local_fog::kMaxVolumes;
    const usize tile_word_capacity = high_capacity_ ? local_fog::TileListBuffer::kStorageWordCount
                                                    : local_fog::TileListBuffer::kLegacyWordCount;

    layout_ = device.create_descriptor_set_layout(kBindings);
    if (layout_ == nullptr) {
        destroy();
        return false;
    }
    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    rhi::ComputePipelineDesc desc;
    desc.spirv = spirv;
    desc.descriptor_layouts = layouts;
    desc.name = "lfv.splat";
    pipeline_ = device.create_compute_pipeline(desc);

    records_ = device.create_buffer(nullptr, static_cast<u64>(record_capacity) * sizeof(local_fog::Record),
                                    rhi::BufferUsage::StorageDynamic);
    tiles_ = device.create_buffer(nullptr, static_cast<u64>(tile_word_capacity) * sizeof(u32),
                                  rhi::BufferUsage::StorageDynamic);
    params_ = device.create_buffer(nullptr, kParamsFloats * sizeof(f32), rhi::BufferUsage::StorageDynamic);
    descriptors_ = device.create_descriptor_set(*layout_);
    if (pipeline_ == nullptr || records_ == nullptr || tiles_ == nullptr || params_ == nullptr ||
        descriptors_ == nullptr) {
        destroy();
        return false;
    }
    // size == 0 binds the whole buffer: v1 keeps its exact 1792/96/18432-byte ranges, while high
    // capacity follows the enlarged buffers automatically. No hardcoded 16/4608 in the bind path.
    descriptors_->write_storage_buffer(0, *records_);
    descriptors_->write_storage_buffer(1, *params_);
    descriptors_->write_storage_buffer(2, *tiles_);
    return true;
}

void LocalFogSplatPass::destroy() {
    descriptors_.reset();
    params_.reset();
    tiles_.reset();
    records_.reset();
    pipeline_.reset();
    layout_.reset();
    device_ = nullptr;
    high_capacity_ = false;
}

TextureHandle LocalFogSplatPass::add_pass(FrameGraph& graph, const local_fog::View& view, Vec3 origin,
                                          Vec3 direction, Vec3 sun_color, Vec3 light_direction, f32 ambient,
                                          f32 max_distance, f32 global_start, f32 calibrated_gain) {
    if (!valid() || view.empty()) {
        return FrameGraph::kInvalid;
    }

    // Reject a view that cannot fit the backing storage instead of letting Buffer::write fail
    // (or the shader read past the tile list). The legacy pass therefore never silently accepts
    // a high-capacity view; the high-capacity pass accepts both layouts.
    const usize record_capacity = high_capacity_ ? static_cast<usize>(local_fog::kHighCapacityMaxVolumes)
                                                 : static_cast<usize>(local_fog::kMaxVolumes);
    const usize tile_word_capacity = high_capacity_ ? local_fog::TileListBuffer::kStorageWordCount
                                                    : local_fog::TileListBuffer::kLegacyWordCount;
    const u64 view_tile_words =
        static_cast<u64>(view.tiles_x) * view.tiles_y * (1u + view.max_per_tile);
    if (view.record_count > record_capacity || view_tile_words > tile_word_capacity) {
        WHALE_LOG_ERROR("lfv", "splat view exceeds pass capacity ({} records / {} tile words)",
                        record_capacity, tile_word_capacity);
        return FrameGraph::kInvalid;
    }

    rhi::TextureDesc target_desc;
    target_desc.width = graph.scene_width();
    target_desc.height = graph.scene_height();
    target_desc.format = rhi::TextureFormat::Rgba16Float;
    target_desc.usage =
        rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferSrc;
    target_desc.name = "lfv.splat";
    const TextureHandle target = graph.create_texture(target_desc);
    rhi::Texture* target_texture = graph.texture(target);
    if (target_texture == nullptr) {
        WHALE_LOG_ERROR("lfv", "splat target texture is null");
        return FrameGraph::kInvalid;
    }

    // v1 still uploads exactly kLegacyWordCount (4608) words; high mode uploads the full storage
    // array so a 33-word-per-tile list is never truncated. Both sizes are derived, not hardcoded.
    const u64 tile_words_to_upload = static_cast<u64>(tile_word_capacity);
    if (!records_->write(view.records.data(),
                         static_cast<u64>(view.record_count) * sizeof(local_fog::Record)) ||
        !tiles_->write(view.tiles.data(), tile_words_to_upload * sizeof(u32))) {
        WHALE_LOG_ERROR("lfv", "splat buffer upload failed");
        return FrameGraph::kInvalid;
    }

    std::array<f32, kParamsFloats> params{};
    params[0] = origin.x;
    params[1] = origin.y;
    params[2] = origin.z;
    params[4] = direction.x;
    params[5] = direction.y;
    params[6] = direction.z;
    params[8] = sun_color.x;
    params[9] = sun_color.y;
    params[10] = sun_color.z;
    params[12] = max_distance;
    params[13] = global_start;
    params[14] = ambient;
    params[15] = calibrated_gain; // misc.w; 1.0 keeps the uncalibrated output identical
    params[16] = static_cast<f32>(view.tiles_x);
    params[17] = static_cast<f32>(view.tiles_y);
    params[18] = static_cast<f32>(view.tile_pixel_size);
    params[19] = static_cast<f32>(view.max_per_tile);
    params[20] = light_direction.x;
    params[21] = light_direction.y;
    params[22] = light_direction.z;
    if (!params_->write(params.data(), sizeof(params))) {
        WHALE_LOG_ERROR("lfv", "splat params upload failed");
        return FrameGraph::kInvalid;
    }

    const u32 width = target_desc.width;
    const u32 height = target_desc.height;
    graph.add_compute_pass("lfv.splat", {}, std::span<const TextureHandle>(&target, 1u),
                           [this, target_texture, width, height](rhi::CommandList& commands) {
                               descriptors_->write_storage_image(3, *target_texture);
                               commands.bind_compute_pipeline(*pipeline_);
                               commands.bind_compute_descriptor_set(0, *descriptors_);
                               commands.dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
                           });
    return target;
}

} // namespace whale::renderer
