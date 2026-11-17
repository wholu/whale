#include "whale/renderer/VirtualTexture.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>

namespace whale::renderer {
namespace {

constexpr u32 kAtlasMaxDimension = 16384;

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

[[nodiscard]] f32 srgb_to_linear(f32 value) {
    return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
}

} // namespace

VtexAnisoBudget vtex_aniso_budget(u32 requested_taps) {
    VtexAnisoBudget budget;
    budget.taps = std::clamp(requested_taps, 1u, asset::kVtexMaxAnisoTaps);
    budget.enabled = budget.taps > 1;
    budget.max_aniso_log2 = budget.enabled ? std::log2(static_cast<f32>(budget.taps)) : 0.0f;
    return budget;
}

std::unique_ptr<rhi::DescriptorSetLayout> create_vtex_descriptor_set_layout(rhi::Device& device) {
    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    return device.create_descriptor_set_layout(bindings);
}

bool vtex_format_supported(const rhi::Device& device, const asset::VirtualTextureAsset& asset) {
    switch (asset.format) {
    case asset::kVtexFormatBc7:
        return device.texture_format_supported(asset.srgb() ? rhi::TextureFormat::Bc7Srgb
                                                            : rhi::TextureFormat::Bc7Unorm);
    case asset::kVtexFormatAstc4x4:
        return device.texture_format_supported(asset.srgb() ? rhi::TextureFormat::Astc4x4Srgb
                                                            : rhi::TextureFormat::Astc4x4Unorm);
    default:
        return false;
    }
}

VirtualTexture::VirtualTexture() = default;
VirtualTexture::~VirtualTexture() {
    destroy();
}

bool VirtualTexture::create(rhi::Device& device, const asset::VirtualTextureAsset& asset,
                            const VtexRuntimeOptions& options, const std::filesystem::path& shader_dir,
                            std::string* error, const rhi::DescriptorSetLayout* shared_layout) {
    destroy();
    if (!asset.valid()) {
        if (error != nullptr) {
            *error = "virtual texture product is not valid";
        }
        return false;
    }
    device_ = &device;
    ring_frames_ = std::clamp(device.frames_in_flight(), 2u, 3u);
    asset_ = asset;
    options_ = options;
    shader_dir_ = shader_dir;

    asset::VtexResidencyConfig config;
    config.budget_bytes = options.budget_bytes;
    config.atlas_slots = options.atlas_slots;
    config.max_uploads_per_frame = std::max(1u, options.max_uploads_per_frame);
    if (config.budget_bytes < asset::kVtexPageBytes) {
        if (error != nullptr) {
            *error = "virtual texture budget is smaller than one page";
        }
        return false;
    }
    if (!residency_.create(asset_, config, error)) {
        return false;
    }

    // Keep the physical atlas inside the guaranteed texture limit. A 4k
    // product (1,366 pages) needs only 37x37 pages, so this only affects
    // pathological products that ask for every page at once.
    if (residency_.stats().atlas_slots > 0) {
        const u32 max_pages =
            (kAtlasMaxDimension / asset::kVtexPageSize) * (kAtlasMaxDimension / asset::kVtexPageSize);
        if (residency_.stats().atlas_slots > max_pages) {
            WHALE_LOG_WARN("vtex", "atlas slot count {} exceeds {}; clamping", residency_.stats().atlas_slots,
                         max_pages);
            config.atlas_slots = max_pages;
            if (!residency_.create(asset_, config, error)) {
                return false;
            }
        }
    }

    const u32 slots = residency_.stats().atlas_slots;
    const u32 pages_x = residency_.atlas_pages_x();
    const u32 pages_y = residency_.atlas_pages_y();
    if (slots == 0 || pages_x == 0 || pages_y == 0) {
        if (error != nullptr) {
            *error = "virtual texture atlas layout is empty";
        }
        return false;
    }
    atlas_width_ = pages_x * asset::kVtexPageSize;
    atlas_height_ = pages_y * asset::kVtexPageSize;
    if (atlas_width_ > kAtlasMaxDimension || atlas_height_ > kAtlasMaxDimension) {
        if (error != nullptr) {
            *error = "virtual texture atlas exceeds the texture limit";
        }
        return false;
    }

    page_table_width_ = asset_.max_pages_x * 2;
    u32 table_rows = 0;
    for (const asset::VtexMip& mip : asset_.mips) {
        table_rows += mip.pages_y;
    }
    page_table_height_ = std::max(1u, table_rows);
    page_table_bytes_ = page_table_width_ * page_table_height_ * 4;

    rhi::TextureFormat atlas_format = rhi::TextureFormat::Bc7Unorm;
    switch (asset_.format) {
    case asset::kVtexFormatBc7:
        atlas_format = asset_.srgb() ? rhi::TextureFormat::Bc7Srgb : rhi::TextureFormat::Bc7Unorm;
        break;
    case asset::kVtexFormatAstc4x4:
        atlas_format =
            asset_.srgb() ? rhi::TextureFormat::Astc4x4Srgb : rhi::TextureFormat::Astc4x4Unorm;
        break;
    default:
        if (error != nullptr) {
            *error = "virtual texture page codec is not supported";
        }
        return false;
    }
    if (!device.texture_format_supported(atlas_format)) {
        if (error != nullptr) {
            *error = std::string("device does not support the ") + asset::vtex_format_name(asset_.format) +
                     " virtual texture format";
        }
        return false;
    }

    rhi::TextureDesc atlas_desc;
    atlas_desc.width = atlas_width_;
    atlas_desc.height = atlas_height_;
    atlas_desc.format = atlas_format;
    atlas_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    atlas_desc.name = "vtex_atlas";
    atlas_ = device.create_texture(atlas_desc);
    if (!atlas_) {
        if (error != nullptr) {
            *error = "failed to create the virtual texture atlas";
        }
        return false;
    }

    rhi::TextureDesc table_desc;
    table_desc.width = page_table_width_;
    table_desc.height = page_table_height_;
    table_desc.format = rhi::TextureFormat::Rgba8Unorm;
    table_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    table_desc.name = "vtex_page_table";
    page_table_ = device.create_texture(table_desc);
    if (!page_table_) {
        if (error != nullptr) {
            *error = "failed to create the virtual texture page table";
        }
        return false;
    }

    params_ = device.create_buffer(nullptr, sizeof(GpuParams), rhi::BufferUsage::Uniform);
    if (!params_) {
        if (error != nullptr) {
            *error = "failed to create the virtual texture parameter buffer";
        }
        return false;
    }

    rhi::SamplerDesc atlas_sampler_desc;
    atlas_sampler_desc.linear = true;
    atlas_sampler_desc.repeat = false;
    atlas_sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(atlas_sampler_desc);

    rhi::SamplerDesc table_sampler_desc;
    table_sampler_desc.linear = false;
    table_sampler_desc.repeat = false;
    table_sampler_desc.mip_linear = false;
    page_table_sampler_ = device.create_sampler(table_sampler_desc);

    if (!sampler_ || !page_table_sampler_) {
        if (error != nullptr) {
            *error = "failed to create virtual texture samplers";
        }
        return false;
    }

    if (shared_layout != nullptr) {
        vtex_layout_ = shared_layout;
    } else {
        vtex_layout_owned_ = create_vtex_descriptor_set_layout(device);
        vtex_layout_ = vtex_layout_owned_.get();
    }
    if (vtex_layout_ == nullptr) {
        if (error != nullptr) {
            *error = "failed to create the virtual texture descriptor layout";
        }
        return false;
    }
    vtex_set_ = device.create_descriptor_set(*vtex_layout_);
    if (!vtex_set_) {
        if (error != nullptr) {
            *error = "failed to allocate the virtual texture descriptor set";
        }
        return false;
    }
    vtex_set_->write_uniform_buffer(0, *params_, sizeof(GpuParams));
    vtex_set_->write_combined_image_sampler(1, *page_table_, *page_table_sampler_);
    vtex_set_->write_combined_image_sampler(2, *atlas_, *sampler_);

    upload_capacity_ = std::max(1u, options_.max_uploads_per_frame) + 1;
    upload_staging_.reserve(ring_frames_);
    page_table_staging_.reserve(ring_frames_);
    for (u32 index = 0; index < ring_frames_; ++index) {
        auto upload = device.create_buffer(
            nullptr, static_cast<u64>(upload_capacity_) * asset::kVtexPageBytes, rhi::BufferUsage::Staging);
        auto table = device.create_buffer(nullptr, page_table_bytes_, rhi::BufferUsage::Staging);
        if (!upload || !table) {
            if (error != nullptr) {
                *error = "failed to create virtual texture staging buffers";
            }
            return false;
        }
        upload_staging_.push_back(std::move(upload));
        page_table_staging_.push_back(std::move(table));
    }

    if (!create_feedback_pipelines(error)) {
        return false;
    }

    // The packed mip tail is a single page that contains every level that is
    // too small to page independently. Keeping it resident from frame zero
    // means every virtual page has a valid ancestor before feedback starts.
    const u32 tail_index = asset_.page_table_index(asset_.tail_mip, 0, 0);
    if (tail_index != asset::kVtexNoPage) {
        residency_.ingest_feedback(std::span<const u32>(&tail_index, 1), 0);
        if (!residency_.schedule(0, pending_uploads_)) {
            if (error != nullptr) {
                *error = "failed to schedule the virtual texture mip tail";
            }
            return false;
        }
    }

    page_table_dirty_ = true;
    update_params();
    WHALE_LOG_INFO("vtex",
                 "created {}x{} {} product: {} pages, {} virtual entries, tail mip {}, "
                 "atlas {}x{} ({} slots, {:.1f} MB), aniso {} taps",
                 asset_.width, asset_.height, asset::vtex_format_name(asset_.format), asset_.page_count,
                 asset_.virtual_page_count, asset_.tail_mip, atlas_width_, atlas_height_, slots,
                 static_cast<f64>(slots * asset::kVtexPageBytes) / (1024.0 * 1024.0),
                 vtex_aniso_budget(options_.max_aniso_taps).taps);
    return true;
}

bool VirtualTexture::create_feedback_pipelines(std::string* error) {
    const std::vector<u8> feedback_code = read_binary_file(shader_dir_ / "vtex_feedback.comp.spv");
    const std::vector<u8> debug_vertex_code = read_binary_file(shader_dir_ / "fullscreen.vert.spv");
    const std::vector<u8> debug_fragment_code = read_binary_file(shader_dir_ / "vtex_debug.frag.spv");
    if (feedback_code.empty() || debug_vertex_code.empty() || debug_fragment_code.empty()) {
        if (error != nullptr) {
            *error = "virtual texture shaders are missing from " + shader_dir_.string();
        }
        return false;
    }

    static const rhi::DescriptorBinding feedback_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
    };
    feedback_layout_ = device_->create_descriptor_set_layout(feedback_bindings);
    if (!feedback_layout_) {
        if (error != nullptr) {
            *error = "failed to create the virtual texture feedback layout";
        }
        return false;
    }

    rhi::SamplerDesc depth_sampler_desc;
    depth_sampler_desc.linear = false;
    depth_sampler_desc.repeat = false;
    depth_sampler_desc.mip_linear = false;
    feedback_sampler_ = device_->create_sampler(depth_sampler_desc);
    if (!feedback_sampler_) {
        if (error != nullptr) {
            *error = "failed to create the virtual texture feedback sampler";
        }
        return false;
    }

    const rhi::DescriptorSetLayout* feedback_layouts[] = {feedback_layout_.get()};
    rhi::ComputePipelineDesc compute_desc;
    compute_desc.spirv = feedback_code;
    compute_desc.descriptor_layouts = feedback_layouts;
    compute_desc.name = "vtex_feedback";
    feedback_pipeline_ = device_->create_compute_pipeline(compute_desc);
    if (!feedback_pipeline_) {
        if (error != nullptr) {
            *error = "failed to create the virtual texture feedback pipeline";
        }
        return false;
    }

    const rhi::DescriptorSetLayout* debug_layouts[] = {vtex_layout_};
    rhi::PipelineDesc debug_desc;
    debug_desc.vertex_spirv = debug_vertex_code;
    debug_desc.fragment_spirv = debug_fragment_code;
    debug_desc.descriptor_layouts = debug_layouts;
    debug_desc.vertex_stride = 0;
    debug_desc.depth_test = false;
    debug_desc.depth_write = false;
    debug_desc.cull_back_faces = false;
    debug_desc.depth_attachment = false;
    debug_desc.use_swapchain_format = false;
    debug_desc.color_format = rhi::TextureFormat::Rgba16Float;
    debug_pipeline_ = device_->create_pipeline(debug_desc);
    if (!debug_pipeline_) {
        if (error != nullptr) {
            *error = "failed to create the virtual texture debug pipeline";
        }
        return false;
    }

    debug_set_ = device_->create_descriptor_set(*vtex_layout_);
    if (!debug_set_) {
        if (error != nullptr) {
            *error = "failed to allocate the virtual texture debug set";
        }
        return false;
    }
    debug_set_->write_uniform_buffer(0, *params_, sizeof(GpuParams));
    debug_set_->write_combined_image_sampler(1, *page_table_, *page_table_sampler_);
    debug_set_->write_combined_image_sampler(2, *atlas_, *sampler_);
    return true;
}

bool VirtualTexture::recreate_feedback(u32 screen_width, u32 screen_height, std::string* error) {
    const u32 tile = std::max(1u, options_.tile_pixels);
    const u32 width = std::max(1u, (screen_width + tile - 1) / tile);
    const u32 height = std::max(1u, (screen_height + tile - 1) / tile);
    if (feedback_created_ && width == feedback_width_ && height == feedback_height_) {
        return true;
    }

    feedback_texture_.clear();
    feedback_set_.clear();
    feedback_staging_.clear();
    feedback_width_ = width;
    feedback_height_ = height;
    feedback_bytes_ = width * height * 4;

    for (u32 index = 0; index < ring_frames_; ++index) {
        rhi::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.format = rhi::TextureFormat::Rgba8Unorm;
        desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferSrc;
        desc.name = "vtex_feedback";
        auto texture = device_->create_texture(desc);
        if (!texture) {
            if (error != nullptr) {
                *error = "failed to create the virtual texture feedback texture";
            }
            return false;
        }
        rhi::Texture* texture_pointer = texture.get();
        feedback_texture_.push_back(std::move(texture));

        auto staging = device_->create_buffer(nullptr, feedback_bytes_, rhi::BufferUsage::Staging);
        if (!staging) {
            if (error != nullptr) {
                *error = "failed to create the virtual texture feedback readback buffer";
            }
            return false;
        }
        // Sentinel-filled so a read before this slot's first copy can never
        // look like a request for page zero.
        std::vector<u8> poison(feedback_bytes_, 0xFF);
        staging->write(poison.data(), poison.size());
        feedback_staging_.push_back(std::move(staging));

        auto set = device_->create_descriptor_set(*feedback_layout_);
        if (!set) {
            if (error != nullptr) {
                *error = "failed to allocate the virtual texture feedback set";
            }
            return false;
        }
        set->write_storage_image(1, *texture_pointer);
        set->write_uniform_buffer(3, *params_, sizeof(GpuParams));
        feedback_set_.push_back(std::move(set));
    }
    feedback_created_ = true;
    return true;
}

void VirtualTexture::bind_feedback_set(u32 slot, const rhi::Texture& depth, const rhi::Buffer& view_params) {
    if (slot >= feedback_set_.size()) {
        return;
    }
    rhi::DescriptorSet& set = *feedback_set_[slot];
    set.write_combined_image_sampler(0, depth, *feedback_sampler_);
    set.write_uniform_buffer(2, view_params, view_params.size());
    set.write_uniform_buffer(3, *params_, sizeof(GpuParams));
}

void VirtualTexture::destroy() {
    residency_.reset();
    asset_ = asset::VirtualTextureAsset{};
    device_ = nullptr;
    atlas_.reset();
    page_table_.reset();
    params_.reset();
    sampler_.reset();
    page_table_sampler_.reset();
    vtex_layout_ = nullptr;
    vtex_layout_owned_.reset();
    vtex_set_.reset();
    upload_staging_.clear();
    page_table_staging_.clear();
    uploads_.clear();
    pending_uploads_.clear();
    feedback_pipeline_.reset();
    feedback_layout_.reset();
    feedback_sampler_.reset();
    feedback_set_.clear();
    feedback_texture_.clear();
    feedback_staging_.clear();
    feedback_width_ = 0;
    feedback_height_ = 0;
    feedback_bytes_ = 0;
    feedback_created_ = false;
    debug_pipeline_.reset();
    debug_set_.reset();
    last_log_frame_ = 0;
    last_resident_pages_ = 0;
    have_frame_ = false;
}

void VirtualTexture::begin_frame(u64 frame, const rhi::Texture* depth, const rhi::Buffer* view_params) {
    uploads_.clear();
    if (device_ == nullptr) {
        return;
    }
    current_frame_ = frame;

    // Frame N reads the requests recorded on N-ring_frames_; that slot is the one begin_frame()
    // just waited on (frame N and frame N-ring_frames_ share the same RHI slot). With the default
    // two frames in flight this is the documented two-frame readback; a three-frame device reads
    // three frames back, because the N-2 fence has not necessarily retired yet.
    if (have_frame_ && feedback_created_ && feedback_bytes_ > 0 && frame >= ring_frames_) {
        const u32 slot = static_cast<u32>(frame % ring_frames_);
        if (slot < feedback_staging_.size() && feedback_staging_[slot] != nullptr) {
            std::vector<u8> bytes(feedback_bytes_);
            if (feedback_staging_[slot]->read(bytes.data(), bytes.size())) {
                std::vector<u32> requests;
                requests.reserve(bytes.size() / 4);
                for (usize index = 0; index + 3 < bytes.size(); index += 4) {
                    const u32 page = static_cast<u32>(bytes[index]) |
                                     (static_cast<u32>(bytes[index + 1]) << 8u) |
                                     (static_cast<u32>(bytes[index + 2]) << 16u) |
                                     (static_cast<u32>(bytes[index + 3]) << 24u);
                    if (page != asset::kVtexNoPage && page < asset_.virtual_page_count) {
                        requests.push_back(page);
                    }
                }
                if (!requests.empty()) {
                    residency_.ingest_feedback(requests, frame);
                }
            }
        }
    }

    std::vector<asset::VtexUpload> scheduled;
    if (!residency_.schedule(frame, scheduled)) {
        return;
    }
    uploads_ = std::move(pending_uploads_);
    pending_uploads_.clear();
    if (scheduled.size() > upload_capacity_) {
        scheduled.resize(upload_capacity_);
    }
    uploads_.insert(uploads_.end(), scheduled.begin(), scheduled.end());
    if (uploads_.size() > upload_capacity_) {
        uploads_.resize(upload_capacity_);
    }
    if (residency_.pages_dirty()) {
        page_table_dirty_ = true;
    }
    update_params();
    if (feedback_created_ && depth != nullptr && view_params != nullptr) {
        bind_feedback_set(static_cast<u32>(frame % ring_frames_), *depth, *view_params);
    }
    have_frame_ = true;
}

void VirtualTexture::record_uploads(rhi::CommandList& commands, u64 frame) {
    if (device_ == nullptr || atlas_ == nullptr || page_table_ == nullptr) {
        return;
    }
    const u32 slot = static_cast<u32>(frame % ring_frames_);
    if (slot >= upload_staging_.size() || upload_staging_[slot] == nullptr) {
        return;
    }
    const bool upload_table = page_table_dirty_;

    // Stage every page that can be staged and drop the ones that cannot, so the
    // copy loop below never reads a staging region this frame did not write. The
    // two loops used to disagree: a truncated page (or a failed write) skipped its
    // staging copy but was still copied to the atlas, which published whatever the
    // previous frame left in that staging offset.
    if (!uploads_.empty()) {
        // Buffer::write() takes a host pointer; stage page bytes one copy at a
        // time into the mapped region through the public write API.
        usize staged = 0;
        for (usize index = 0; index < uploads_.size(); ++index) {
            const std::span<const u8> bytes = asset_.page_bytes(uploads_[index].page);
            if (bytes.size() != asset::kVtexPageBytes) {
                WHALE_LOG_WARN("vtex", "page {} is truncated; skipping upload", uploads_[index].page);
                continue;
            }
            if (!upload_staging_[slot]->write(bytes.data(), bytes.size(),
                                              static_cast<u64>(staged) * asset::kVtexPageBytes)) {
                WHALE_LOG_WARN("vtex", "failed to stage page {}", uploads_[index].page);
                continue;
            }
            uploads_[staged] = uploads_[index];
            ++staged;
        }
        uploads_.resize(staged);
    }
    const bool upload_pages = !uploads_.empty();
    if (!upload_pages && !upload_table) {
        return;
    }

    if (upload_table) {
        std::vector<u8> bytes;
        upload_page_table(bytes);
        page_table_staging_[slot]->write(bytes.data(), bytes.size());
    }

    commands.transition(*atlas_, rhi::TextureLayout::TransferDst);
    commands.transition(*page_table_, rhi::TextureLayout::TransferDst);
    if (upload_pages) {
        for (usize index = 0; index < uploads_.size(); ++index) {
            const asset::VtexUpload& upload = uploads_[index];
            if (upload.slot == asset::kVtexNoSlot) {
                continue;
            }
            const u32 x = (upload.slot % residency_.atlas_pages_x()) * asset::kVtexPageSize;
            const u32 y = (upload.slot / residency_.atlas_pages_x()) * asset::kVtexPageSize;
            commands.copy_buffer_to_texture(
                *upload_staging_[slot], *atlas_, static_cast<u64>(index) * asset::kVtexPageBytes, 0, x, y,
                asset::kVtexPageSize, asset::kVtexPageSize,
                (asset::kVtexPageSize / asset::kVtexBlockSize) * asset::kVtexBlockBytes);
        }
    }
    if (upload_table) {
        commands.copy_buffer_to_texture(*page_table_staging_[slot], *page_table_, 0, 0, 0, 0,
                                        page_table_width_, page_table_height_, page_table_width_ * 4);
    }
    commands.transition(*atlas_, rhi::TextureLayout::ShaderRead);
    commands.transition(*page_table_, rhi::TextureLayout::ShaderRead);

    if (upload_table) {
        residency_.clear_dirty();
        page_table_dirty_ = false;
    }
}

void VirtualTexture::update_params() {
    if (params_ == nullptr) {
        return;
    }
    GpuParams params{};
    params.atlas_params =
        Vec4(static_cast<f32>(atlas_width_), static_cast<f32>(atlas_height_),
             static_cast<f32>(residency_.atlas_pages_x()), static_cast<f32>(asset_.page_size));
    u32 table_rows = 0;
    for (const asset::VtexMip& mip : asset_.mips) {
        table_rows += mip.pages_y;
    }
    params.table_params = Vec4(static_cast<f32>(asset_.max_pages_x), static_cast<f32>(asset_.mip_count),
                               static_cast<f32>(asset_.tail_mip), static_cast<f32>(table_rows));

    const f32 alpha = static_cast<f32>(asset_.fallback_color[3]) / 255.0f;
    f32 red = static_cast<f32>(asset_.fallback_color[0]) / 255.0f;
    f32 green = static_cast<f32>(asset_.fallback_color[1]) / 255.0f;
    f32 blue = static_cast<f32>(asset_.fallback_color[2]) / 255.0f;
    if (asset_.srgb()) {
        red = srgb_to_linear(red);
        green = srgb_to_linear(green);
        blue = srgb_to_linear(blue);
    }
    params.fallback = Vec4(red, green, blue, alpha);

    const asset::VtexStats& stats = residency_.stats();
    params.stats = Vec4(static_cast<f32>(stats.resident_pages),
                        static_cast<f32>(static_cast<f64>(stats.resident_bytes) / (1024.0 * 1024.0)),
                        static_cast<f32>(stats.hit_rate()),
                        static_cast<f32>(static_cast<f64>(stats.budget_bytes) / (1024.0 * 1024.0)));
    params.feedback_plane_origin =
        Vec4(feedback_plane_.origin, static_cast<f32>(std::max(1u, options_.tile_pixels)));
    params.feedback_plane_u = Vec4(feedback_plane_.axis_u, 0.0f);
    params.feedback_plane_v = Vec4(feedback_plane_.axis_v, 0.0f);
    params.feedback_plane_normal = Vec4(feedback_plane_.normal, 0.0f);
    params.feedback_target =
        Vec4(static_cast<f32>(feedback_width_), static_cast<f32>(feedback_height_),
             static_cast<f32>(feedback_screen_width_), static_cast<f32>(feedback_screen_height_));
    params.feedback_plane_bounds = Vec4(feedback_plane_.uv_min.x, feedback_plane_.uv_min.y,
                                        feedback_plane_.uv_max.x, feedback_plane_.uv_max.y);

    const VtexAnisoBudget aniso = vtex_aniso_budget(options_.max_aniso_taps);
    params.aniso_params =
        Vec4(static_cast<f32>(aniso.taps), aniso.max_aniso_log2, aniso.enabled ? 1.0f : 0.0f, 0.0f);
    params.debug_params = Vec4(static_cast<f32>(options_.debug_view), static_cast<f32>(table_rows),
                               static_cast<f32>(asset_.mip_count), 0.0f);

    u32 row_offset = 0;
    u32 virtual_offset = 0;
    for (u32 mip = 0; mip < asset_.mip_count && mip < 32; ++mip) {
        const asset::VtexMip& level = asset_.mips[mip];
        params.mip_info[mip] = Vec4(static_cast<f32>(level.width), static_cast<f32>(level.height),
                                    static_cast<f32>(level.pages_x), static_cast<f32>(level.pages_y));
        params.mip_meta[mip] = Vec4(static_cast<f32>(row_offset), static_cast<f32>(level.first_page),
                                    static_cast<f32>(virtual_offset), static_cast<f32>(level.page_count));
        row_offset += level.pages_y;
        virtual_offset += level.pages_x * level.pages_y;
    }
    params_->write(&params, sizeof(params));
}

void VirtualTexture::upload_page_table(std::vector<u8>& bytes) const {
    bytes.assign(page_table_bytes_, 0);
    const auto& table = residency_.page_table();
    u32 row = 0;
    u32 virtual_index = 0;
    for (const asset::VtexMip& mip : asset_.mips) {
        for (u32 y = 0; y < mip.pages_y; ++y) {
            for (u32 x = 0; x < mip.pages_x; ++x) {
                const u32 index = virtual_index++;
                const asset::VtexPageTableEntry entry =
                    index < table.size() ? table[index] : asset::VtexPageTableEntry{};
                const usize offset =
                    static_cast<usize>(row) * page_table_width_ * 4 + static_cast<usize>(x) * 8;
                asset::pack_vtex_page_table_entry(entry, bytes.data() + offset);
            }
            ++row;
        }
    }
}

const char* VirtualTexture::add_feedback_pass(FrameGraph& graph, TextureHandle depth,
                                              const VtexFeedbackPlane& plane, u32 screen_width,
                                              u32 screen_height) {
    if (device_ == nullptr || feedback_pipeline_ == nullptr) {
        return nullptr;
    }
    rhi::Texture* depth_texture = graph.texture(depth);
    if (depth_texture == nullptr) {
        return nullptr;
    }
    if (!recreate_feedback(screen_width, screen_height, nullptr)) {
        return nullptr;
    }
    if (feedback_texture_.size() < ring_frames_ || feedback_set_.size() < ring_frames_) {
        return nullptr;
    }
    feedback_plane_ = plane;
    feedback_screen_width_ = screen_width;
    feedback_screen_height_ = screen_height;

    // The graph only needs one representative handle to keep this pass alive;
    // the active slot's image is transitioned manually because it alternates
    // outside the graph.
    const TextureHandle feedback = graph.import_texture(*feedback_texture_[0]);
    if (feedback == FrameGraph::kInvalid) {
        return nullptr;
    }
    const std::array<TextureHandle, 1> reads = {depth};
    const std::array<TextureHandle, 1> writes = {feedback};

    graph.add_compute_pass("vtex.feedback", reads, writes, [this](rhi::CommandList& commands) {
        const u32 slot = static_cast<u32>(current_frame_ % ring_frames_);
        if (slot >= feedback_set_.size()) {
            return;
        }
        commands.transition(*feedback_texture_[slot], rhi::TextureLayout::General);
        commands.bind_compute_pipeline(*feedback_pipeline_);
        commands.bind_compute_descriptor_set(0, *feedback_set_[slot]);
        const u32 group = 8;
        commands.dispatch((feedback_width_ + group - 1) / group, (feedback_height_ + group - 1) / group, 1);

        // Publish the request image to the transfer stage and copy it into
        // the ring buffer read two frames later.
        commands.transition(*feedback_texture_[slot], rhi::TextureLayout::TransferSrc);
        rhi::Buffer& staging = *feedback_staging_[slot];
        commands.buffer_barrier(staging, rhi::BufferAccess::HostRead, rhi::BufferAccess::TransferWrite);
        commands.copy_texture_to_buffer(*feedback_texture_[slot], staging);
        commands.buffer_barrier(staging, rhi::BufferAccess::TransferWrite, rhi::BufferAccess::HostRead);
    });
    // Imported textures are not graph outputs. Keep the producer alive even
    // though the only consumer is the CPU readback ring.
    graph.add_side_effect(feedback);
    return "vtex.feedback";
}

bool VirtualTexture::add_debug_pass(FrameGraph& graph, TextureHandle color) {
    if (device_ == nullptr || debug_pipeline_ == nullptr || debug_set_ == nullptr) {
        return false;
    }
    rhi::Texture* target = graph.texture(color);
    if (target == nullptr) {
        return false;
    }
    const TextureHandle atlas = graph.import_texture(*atlas_);
    const TextureHandle table = graph.import_texture(*page_table_);
    if (atlas == FrameGraph::kInvalid || table == FrameGraph::kInvalid) {
        return false;
    }

    FrameGraph::RasterTargets targets;
    targets.color = color;
    targets.load_color = true;
    targets.depth = FrameGraph::kInvalid;
    graph.add_raster_pass("vtex.debug", targets, [this, target](rhi::CommandList& commands) {
        commands.set_viewport(0.0f, static_cast<f32>(target->height()), static_cast<f32>(target->width()),
                              -static_cast<f32>(target->height()));
        commands.set_scissor(0, 0, target->width(), target->height());
        commands.bind_pipeline(*debug_pipeline_);
        commands.bind_descriptor_set(0, *debug_set_);
        commands.draw(3);
    });
    graph.add_read("vtex.debug", atlas);
    graph.add_read("vtex.debug", table);
    return true;
}

void VirtualTexture::log_stats(u64 frame, bool force) {
    if (device_ == nullptr) {
        return;
    }
    const asset::VtexStats& stats = residency_.stats();
    if (!force && stats.resident_pages == last_resident_pages_ && frame - last_log_frame_ < 60) {
        return;
    }
    last_resident_pages_ = stats.resident_pages;
    last_log_frame_ = frame;
    WHALE_LOG_INFO("vtex",
                 "resident {} / {} pages ({:.2f} MB of {:.1f} MB), direct hit rate {:.1f}% "
                 "({} direct / {} fallback / {} miss), uploads {}, evictions {}",
                 stats.resident_pages, stats.total_pages,
                 static_cast<f64>(stats.resident_bytes) / (1024.0 * 1024.0),
                 static_cast<f64>(stats.budget_bytes) / (1024.0 * 1024.0), stats.direct_hit_rate() * 100.0,
                 stats.direct_hits, stats.fallback_hits, stats.resolved_misses, stats.uploads_last_frame,
                 stats.evictions);
}

} // namespace whale::renderer
