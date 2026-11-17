#pragma once

// The recording surface: the command-list and resource implementations plus every
// CommandList member. Split out of samples/pbr-style monolith VulkanDevice.cpp by the
// module-layout split lane; the behavior is unchanged.
//
// Internal header: not installed, included by the RHI translation units only.

#include "whale/core/Config.h"
#include "whale/core/Log.h"
#include "whale/profiling/Counters.h"
#include "VulkanFormats.h"
#include "whale/rhi/Device.h"
#include "whale/rhi/Resources.h"

#include <vulkan/vulkan.h>

#include <array>
#include <memory>
#include <vector>

namespace whale::rhi {

using vulkan_detail::aspect_for_format;

// The frame ring constants are shared with the device translation unit.
inline constexpr u32 kMinFramesInFlight = 2;
inline constexpr u32 kMaxFramesInFlight = 3;

// Forward declarations: the members below only hold pointers or weak references.
struct DeviceLifetimeToken;
struct FrameClock;
struct BindlessPoolState;

struct Pipeline::Impl {
    VkDevice device = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    u32 push_constant_size = 0;
};

struct DescriptorSet::Impl {
    VkDevice device = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDeviceSize uniform_alignment = 1;
    VkDeviceSize storage_alignment = 1;
    std::vector<DescriptorBinding> bindings;
    // Set only for update-after-bind sets, which are backed by a bindless pool. The shared
    // state keeps the live-set counter valid even if the set outlives the Device.
    std::shared_ptr<BindlessPoolState> bindless_pool;
    // Shared frame index used to stamp pool release; survives Device teardown.
    std::shared_ptr<FrameClock> frame_clock;
    // Device teardown invalidates the handle; freeing into a destroyed VkDevice is a crash.
    std::weak_ptr<DeviceLifetimeToken> owner_lifetime;
};

struct Buffer::Impl {
    VkDevice device = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    u64 size = 0;
    u64 allocation_size = 0;
    VkBufferUsageFlags usage = 0;
    void* mapped = nullptr;
    bool host_visible = false;
    // Stable identity for ReadbackTicket validation. Assigned by Device::create_buffer().
    u64 token = 0;
};

struct Texture::Impl {
    struct ViewEntry {
        u32 mip = 0;
        u32 layer = 0;
        VkImageView view = VK_NULL_HANDLE;
    };
    struct FramebufferEntry {
        VkRenderPass render_pass = VK_NULL_HANDLE;
        // Color attachments after the primary one (which is owned by this texture). The GBuffer
        // needs up to three extra views.
        VkImageView extra_views[3]{};
        u32 extra_view_count = 0;
        VkImageView depth_view = VK_NULL_HANDLE;
        u32 mip = 0;
        u32 layer = 0;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
    };

    VkDevice device = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    u64 allocation_size = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageUsageFlags usage = 0;
    u32 mip_levels = 1;
    u32 layers = 1;
    bool cubemap = false;
    bool arrayed = false;
    bool owned = false;
    std::vector<ViewEntry> views;
    std::vector<FramebufferEntry> framebuffers;

    [[nodiscard]] VkImageView view_for(u32 mip, u32 layer) {
        if (!cubemap && layers == 1 && mip == 0 && layer == 0) {
            return view;
        }
        for (const ViewEntry& entry : views) {
            if (entry.mip == mip && entry.layer == layer) {
                return entry.view;
            }
        }
        VkImageViewCreateInfo view_info{};
        view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view_info.image = image;
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = format;
        view_info.subresourceRange = {aspect_for_format(format), mip, 1, layer, 1};
        VkImageView created = VK_NULL_HANDLE;
        VK_CHECK(vkCreateImageView(device, &view_info, nullptr, &created));
        views.push_back({mip, layer, created});
        return created;
    }

    [[nodiscard]] VkFramebuffer framebuffer_for(VkRenderPass render_pass,
                                                std::span<const VkImageView> extra_color_views,
                                                VkImageView depth_view, u32 mip, u32 layer) {
        for (const FramebufferEntry& entry : framebuffers) {
            if (entry.render_pass != render_pass || entry.depth_view != depth_view ||
                entry.mip != mip || entry.layer != layer ||
                entry.extra_view_count != extra_color_views.size()) {
                continue;
            }
            bool same = true;
            for (u32 index = 0; index < entry.extra_view_count; ++index) {
                if (entry.extra_views[index] != extra_color_views[index]) {
                    same = false;
                    break;
                }
            }
            if (same) {
                return entry.framebuffer;
            }
        }
        const VkImageView color_view = view_for(mip, layer);
        // Match the render-pass attachment order: colors in order, then optional depth.
        VkImageView attachments[4 + 1] = {color_view, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE,
                                         VK_NULL_HANDLE};
        u32 attachment_count = 1;
        for (const VkImageView extra : extra_color_views) {
            if (attachment_count >= 4) {
                break;
            }
            attachments[attachment_count++] = extra;
        }
        if (depth_view != VK_NULL_HANDLE) {
            attachments[attachment_count++] = depth_view;
        }
        VkFramebufferCreateInfo framebuffer_info{};
        framebuffer_info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        framebuffer_info.renderPass = render_pass;
        framebuffer_info.attachmentCount = attachment_count;
        framebuffer_info.pAttachments = attachments;
        framebuffer_info.width = std::max(1u, extent.width >> mip);
        framebuffer_info.height = std::max(1u, extent.height >> mip);
        framebuffer_info.layers = 1;
        VkFramebuffer created = VK_NULL_HANDLE;
        VK_CHECK(vkCreateFramebuffer(device, &framebuffer_info, nullptr, &created));
        FramebufferEntry entry;
        entry.render_pass = render_pass;
        entry.extra_view_count = static_cast<u32>(extra_color_views.size());
        for (u32 index = 0; index < entry.extra_view_count && index < 3; ++index) {
            entry.extra_views[index] = extra_color_views[index];
        }
        entry.depth_view = depth_view;
        entry.mip = mip;
        entry.layer = layer;
        entry.framebuffer = created;
        framebuffers.push_back(entry);
        return created;
    }

    // Framebuffer for a depth-only render pass (shadow cascades): one depth attachment and no
    // color attachment.
    [[nodiscard]] VkFramebuffer depth_framebuffer_for(VkRenderPass render_pass, u32 layer) {
        for (const FramebufferEntry& entry : framebuffers) {
            if (entry.render_pass == render_pass && entry.depth_view == VK_NULL_HANDLE && entry.mip == 0 &&
                entry.layer == layer) {
                return entry.framebuffer;
            }
        }
        const VkImageView depth_view = view_for(0, layer);
        VkFramebufferCreateInfo framebuffer_info{};
        framebuffer_info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        framebuffer_info.renderPass = render_pass;
        framebuffer_info.attachmentCount = 1;
        framebuffer_info.pAttachments = &depth_view;
        framebuffer_info.width = std::max(1u, extent.width);
        framebuffer_info.height = std::max(1u, extent.height);
        framebuffer_info.layers = 1;
        VkFramebuffer created = VK_NULL_HANDLE;
        VK_CHECK(vkCreateFramebuffer(device, &framebuffer_info, nullptr, &created));
        FramebufferEntry entry;
        entry.render_pass = render_pass;
        entry.depth_view = VK_NULL_HANDLE;
        entry.mip = 0;
        entry.layer = layer;
        entry.framebuffer = created;
        framebuffers.push_back(entry);
        return created;
    }

    void destroy_views() {
        for (const FramebufferEntry& entry : framebuffers) {
            if (entry.framebuffer != VK_NULL_HANDLE) {
                vkDestroyFramebuffer(device, entry.framebuffer, nullptr);
            }
        }
        framebuffers.clear();
        for (const ViewEntry& entry : views) {
            if (entry.view != VK_NULL_HANDLE) {
                vkDestroyImageView(device, entry.view, nullptr);
            }
        }
        views.clear();
    }
};

struct QueryPool::Impl {
    Device::Impl* owner = nullptr;
    std::weak_ptr<DeviceLifetimeToken> owner_lifetime;
    VkDevice device = VK_NULL_HANDLE;
    VkQueryPool pool = VK_NULL_HANDLE;
    u32 count = 0;
    // The pool is shared by every frame slot, and submissions to one queue may execute
    // concurrently, so each slot owns a disjoint slice of query indices: slot s uses
    // [s * slot_stride, s * slot_stride + slot_stride). A slot's fence orders its own slice
    // against its next use; disjoint slices keep concurrent slots from touching each other's
    // queries. Zero means the pool is too small to slice and cannot be used.
    u32 slot_stride = 0;
    std::array<VkBuffer, kMaxFramesInFlight> buffers{};
    std::array<VkDeviceMemory, kMaxFramesInFlight> memories{};
    std::array<void*, kMaxFramesInFlight> mapped{};
    std::array<bool, kMaxFramesInFlight> submitted{};
    std::array<u64, kMaxFramesInFlight> submitted_frame{};
    bool has_results = false;
    u32 result_slot = 0;
    u64 result_frame = 0;
    u32 used = 0;
};

struct CommandList::Impl {
    VkCommandBuffer handle = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkImageView backbuffer_view = VK_NULL_HANDLE;
    VkImageView depth_view = VK_NULL_HANDLE;
    Texture* depth_texture = nullptr;
    VkRenderPass render_pass_clear = VK_NULL_HANDLE;
    VkRenderPass render_pass_load = VK_NULL_HANDLE;
    VkPipelineLayout bound_layout = VK_NULL_HANDLE;
    VkPipelineLayout bound_compute_layout = VK_NULL_HANDLE;
    VkShaderStageFlags bound_push_stages = 0;
    u32 bound_push_size = 0;
    VkShaderStageFlags bound_compute_push_stages = 0;
    u32 bound_compute_push_size = 0;
    PFN_vkCmdBeginRendering cmd_begin_rendering = nullptr;
    PFN_vkCmdEndRendering cmd_end_rendering = nullptr;
    bool dynamic_rendering = false;
    // Indirect-draw gates. A 1.1-capped device has neither drawIndirectCount nor
    // multiDrawIndirect; recording those commands would violate the core version.
    bool multi_draw_indirect = false;
    bool draw_indirect_first_instance = false;
    bool draw_indirect_count = false;
    u32 max_draw_indirect_count = 1;
    // Queue family that executes this command buffer. Used only by the ownership-transfer helpers.
    u32 queue_family = 0;
    VkExtent2D extent{};
    void* device_impl = nullptr;
};


// --- Device::Impl (moved in by the module-layout split lane) ---
//
// The pimpl of `Device`: every Device member defined outside
// VulkanDevice.cpp needs this definition, so it moved here with the three
// helper types it owns (DeviceLifetimeToken, FrameClock, BindlessPoolState).
// Its members stay in VulkanDevice.cpp; only the type moved.

struct Sampler::Impl {
    VkDevice device = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
};

struct DescriptorSetLayout::Impl {
    VkDevice device = VK_NULL_HANDLE;
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    std::vector<DescriptorBinding> bindings;
    bool update_after_bind = false;
    // Pool that was sized for this layout family. create_descriptor_set uses it so a layout is
    // never allocated from a pool that predates its descriptor counts.
    std::shared_ptr<BindlessPoolState> bindless_pool;
    std::array<u64, 5> bindless_counts{};
};

struct DeviceLifetimeToken {
    bool alive = true;
};

// Frame index shared with descriptor sets. A set updates its pool's last-release frame when it
// is destroyed, which lets the pool wait for exactly the frame that could still reference it.
struct FrameClock {
    u64 frame = 0;
};

struct BindlessPoolState {
    VkDescriptorPool pool = VK_NULL_HANDLE;
    // Per-type descriptor counts the pool was created with (already multiplied by the set
    // capacity). A request fits when every type fits.
    std::array<u32, 5> capacity{};
    // Sets allocated from this pool that have not been destroyed yet. A pool may only be
    // retired for reuse or destruction after this reaches zero and the frame that last used it
    // has completed.
    u32 live_sets = 0;
    // Frame index at which the pool stopped being the active generation. Reclaim waits for this
    // frame and for last_release_frame, whichever is later.
    u64 retire_frame = 0;
    // Frame in which the last set from this pool was destroyed. Reclaim waits for the later of
    // retire_frame and this value, so a set freed after retirement cannot race the frame that
    // recorded it.
    u64 last_release_frame = 0;
    bool retired = false;
    // A pool that never handed out a set has no GPU reference and is immediately reusable.
    bool ever_allocated = false;
};

struct Device::Impl {
    VkInstance instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT debug_messenger = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;

    VkPhysicalDevice physical_device = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue graphics_queue = VK_NULL_HANDLE;
    VkQueue present_queue = VK_NULL_HANDLE;
    u32 graphics_family = 0;
    u32 present_family = 0;

    // Asynchronous compute ring. `async_family` is the compute-only family when one exists,
    // otherwise the graphics family (Overlay). The ring is only created when the caller requests
    // it in DeviceDesc; `async_mode` records how the request was resolved.
    VkQueue compute_queue = VK_NULL_HANDLE;
    u32 async_family = 0;
    u32 graphics_queue_count = 1;
    u32 async_family_candidate = std::numeric_limits<u32>::max();
    AsyncComputeMode async_mode = AsyncComputeMode::Disabled;
    bool async_requested = false;
    std::array<VkCommandPool, kMaxFramesInFlight> compute_pools{};
    std::array<VkCommandBuffer, kMaxFramesInFlight> compute_buffers{};
    std::array<VkFence, kMaxFramesInFlight> compute_fences{};
    // compute -> graphics: signalled by the compute submission, waited by the graphics submission
    // before the fragment and compute stages.
    std::array<VkSemaphore, kMaxFramesInFlight> compute_done{};
    // graphics -> compute: signalled by every graphics submission, waited by the compute
    // submission of the next frame so the previous frame has finished sampling shared data.
    std::array<VkSemaphore, kMaxFramesInFlight> graphics_done{};
    std::array<bool, kMaxFramesInFlight> slot_has_graphics{};
    std::array<bool, kMaxFramesInFlight> compute_slot_submitted{};
    std::unique_ptr<CommandList> compute_list;
    bool compute_open = false;            // command buffer begun for this frame
    bool compute_frame_submitted = false; // this frame recorded + submitted async work
    void destroy_compute_ring();
    bool begin_compute_ring();

    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swapchain_format = VK_FORMAT_UNDEFINED;
    // TextureUsage bits actually requested on the swapchain images (ColorAttachment always,
    // transfer bits only when the surface advertised them).
    TextureUsage swapchain_usage = TextureUsage::ColorAttachment;
    VkExtent2D extent{};
    std::vector<VkImage> images;
    std::vector<VkImageView> image_views;
    std::vector<VkFramebuffer> framebuffers;
    std::vector<VkSemaphore> render_finished;
    std::vector<std::unique_ptr<Texture>> backbuffer_textures;
    std::vector<std::unique_ptr<Texture>> depth_textures;
    VkRenderPass render_pass = VK_NULL_HANDLE; // load variant, used by pipelines
    VkRenderPass render_pass_clear = VK_NULL_HANDLE;
    VkFormat render_pass_format = VK_FORMAT_UNDEFINED;

    VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;

    bool dynamic_rendering = false;
    bool dynamic_rendering_extension = false;
    bool force_render_pass = false;
    PFN_vkCmdBeginRendering cmd_begin_rendering = nullptr;
    PFN_vkCmdEndRendering cmd_end_rendering = nullptr;

    std::array<VkCommandPool, kMaxFramesInFlight> command_pools{};
    std::array<VkCommandBuffer, kMaxFramesInFlight> command_buffers{};
    std::array<VkSemaphore, kMaxFramesInFlight> image_available{};
    std::array<VkFence, kMaxFramesInFlight> in_flight{};

    // Active ring depth: DeviceDesc::frames_in_flight clamped to [kMinFramesInFlight,
    // kMaxFramesInFlight]. Every per-slot array above is allocated for the active prefix only.
    u32 frame_slot_count = kMinFramesInFlight;
    u32 current_frame = 0;
    u32 image_index = 0;
    u64 frame_counter = 0;
    // Deferred-readback bookkeeping. `submitted_frame` is the frame index of the
    // last submission that used the slot; `completed_frame` is the newest frame
    // known to have retired. The queue is in-order, so fence retirement for one
    // slot also retires every earlier frame.
    std::array<u64, kMaxFramesInFlight> submitted_frame{};
    std::array<bool, kMaxFramesInFlight> submitted{};
    u64 completed_frame = 0;
    bool has_completed_frame = false;
    // Separate monotonic watermark for frames that were actually submitted. `completed_frame`
    // keeps its historical 0 sentinel for frame_completed(); a readback ticket for frame 0 must
    // not look complete merely because wait_idle() ran before the first frame.
    u64 completed_submission_frame = 0;
    bool has_completed_submission = false;
    // Set when a fence/query observes VK_ERROR_DEVICE_LOST. Readback waits then fail fast instead
    // of issuing further Vulkan calls that would hang or crash.
    bool device_lost = false;
    // Identity of this Device::Impl and the next Buffer identity (see g_next_object_token).
    u64 device_token = 0;
    u64 next_buffer_token = 1;
    bool frame_open = false;
    bool swapchain_dirty = false;
    u32 requested_width = 0;
    u32 requested_height = 0;

    bool validation = false;
    bool sampler_anisotropy = false;
    bool compute = false;
    bool indirect_draw_count = false;
    bool storage_image = false;
    // Optional core feature. Enabled when the device supports it so vertex-stage
    // readback tests can write a storage buffer; the shipping paths never require it.
    bool vertex_storage_writes = false;
    DeviceClass device_class = DeviceClass::Other;
    bool multiview = false;
    u32 max_multiview_views = 0;
    bool astc = false;
    bool bc = false;
    // Ray tracing: VK_KHR_acceleration_structure (+ deferred host operations) for builds and
    // VK_KHR_ray_query for GLSL rayQueryEXT. Both stay false on Intel UHD, which makes every
    // RT entry point a no-op.
    bool ray_tracing = false;
    bool ray_query = false;
    u32 as_scratch_alignment = 0;
    u32 max_as_instances = 0;
    PFN_vkCreateAccelerationStructureKHR create_as = nullptr;
    PFN_vkDestroyAccelerationStructureKHR destroy_as = nullptr;
    PFN_vkGetAccelerationStructureBuildSizesKHR get_as_build_sizes = nullptr;
    PFN_vkCmdBuildAccelerationStructuresKHR cmd_build_as = nullptr;
    PFN_vkGetAccelerationStructureDeviceAddressKHR get_as_address = nullptr;
    PFN_vkGetBufferDeviceAddress get_buffer_address = nullptr;
    VkDeviceSize min_uniform_buffer_offset_alignment = 1;
    VkDeviceSize min_storage_buffer_offset_alignment = 1;
    u32 max_compute_workgroup_counts[3] = {0, 0, 0};
    u32 max_compute_workgroup_invocations = 0;
    u32 max_compute_shared_memory = 0;
    u32 max_image_array_layers = 0;
    u32 max_texture_dimension_2d = 0;
    // Physical-device API version and the version selected for this device. The selected value
    // is the physical version clamped by DeviceDesc::max_api_version; every core feature struct
    // and core command is gated on it, not on the loader version.
    u32 physical_api_version = VK_API_VERSION_1_0;
    u32 api_version = VK_API_VERSION_1_0;
    // Packed DeviceDesc::max_api_version; 0 means Latest.
    u32 requested_api_version = 0;

    // Vulkan 1.0 indirect-draw features. multiDrawIndirect allows drawCount > 1 in one command;
    // drawIndirectFirstInstance allows a non-zero firstInstance in an argument record.
    bool multi_draw_indirect = false;
    bool draw_indirect_first_instance = false;
    u32 max_draw_indirect_count = 1;
    bool force_multi_draw_loop = false;

    // Vulkan 1.2 descriptor indexing (bindless material textures). The feature set is queried
    // once and enabled only when every bit the renderer uses is present.
    bool descriptor_indexing = false;
    bool descriptor_indexing_partially_bound = false;
    bool descriptor_indexing_update_after_bind = false;
    bool descriptor_indexing_nonuniform = false;
    u32 max_bindless_textures = 0;
    // VkPhysicalDeviceLimits::maxSamplerAnisotropy. A sampler whose maxAnisotropy exceeds it
    // fails vkCreateSampler, which VK_CHECK turns into a fatal log and a null sampler, so the
    // sampler path clamps to this instead of trusting the caller's request.
    f32 max_sampler_anisotropy = 1.0f;
    // Bindless update-after-bind pools. A pool is sized for the layout family that requested
    // it; the smallest fitting pool is selected. Superseded pools are retired until the frame
    // that may still reference them completes, then reused as spares or destroyed.
    std::vector<std::shared_ptr<BindlessPoolState>> bindless_pools;
    std::shared_ptr<BindlessPoolState> bindless_active_pool;
    // Shared with descriptor sets so a set can stamp its pool's release frame.
    std::shared_ptr<FrameClock> frame_clock;
    u64 bindless_pools_created = 0;
    u64 bindless_pools_reused = 0;
    u64 bindless_pools_destroyed = 0;
    bool bindless_pool_fits(const BindlessPoolState& pool, const std::array<u64, 5>& counts) const;
    bool bindless_pool_reclaimable(const BindlessPoolState& pool) const;
    void retire_bindless_pool(const std::shared_ptr<BindlessPoolState>& pool);
    std::shared_ptr<BindlessPoolState>
    acquire_bindless_pool(const std::array<u64, 5>& counts);
    void collect_bindless_pools();
    void destroy_bindless_pool(const std::shared_ptr<BindlessPoolState>& pool);
    void destroy_all_bindless_pools();

    bool timestamps = false;
    f32 timestamp_period_ns = 0.0f;
    std::shared_ptr<DeviceLifetimeToken> lifetime = std::make_shared<DeviceLifetimeToken>();
    std::vector<QueryPool::Impl*> query_pools;
    void destroy_query_pool(QueryPool::Impl* pool);
    std::unique_ptr<CommandList> command_list;

    struct OffscreenRenderPass {
        VkFormat color_format = VK_FORMAT_UNDEFINED;
        VkFormat color_format1 = VK_FORMAT_UNDEFINED;
        VkFormat color_format2 = VK_FORMAT_UNDEFINED;
        VkFormat color_format3 = VK_FORMAT_UNDEFINED;
        bool has_depth = false;
        bool load_color = false;
        bool load_depth = false;
        VkRenderPass render_pass = VK_NULL_HANDLE;
    };
    std::vector<OffscreenRenderPass> offscreen_render_passes;
    [[nodiscard]] VkRenderPass get_offscreen_render_pass(
        VkFormat color_format, VkFormat color_format1 = VK_FORMAT_UNDEFINED,
        VkFormat color_format2 = VK_FORMAT_UNDEFINED, VkFormat color_format3 = VK_FORMAT_UNDEFINED,
        bool has_depth = true, bool load_color = false, bool load_depth = false);

    struct DepthOnlyRenderPass {
        VkFormat format = VK_FORMAT_UNDEFINED;
        bool load_existing = false;
        VkRenderPass render_pass = VK_NULL_HANDLE;
    };
    std::vector<DepthOnlyRenderPass> depth_only_render_passes;
    [[nodiscard]] VkRenderPass get_depth_only_render_pass(VkFormat format, bool load_existing);

    bool create_instance(const DeviceDesc& desc);
    bool create_surface(void* window_handle);
    bool pick_physical_device();
    bool create_device();
    bool create_swapchain();
    bool create_commands_and_sync();
    void destroy_swapchain();
    bool recreate_swapchain();
    [[nodiscard]] u32 find_memory_type(u32 type_filter, VkMemoryPropertyFlags properties) const;
    [[nodiscard]] VkRenderPass create_render_pass(VkFormat format, bool load_existing) const;
    [[nodiscard]] std::unique_ptr<Texture> create_texture_internal(const TextureDesc& desc);
};

struct AccelerationStructure::Impl {
    VkDevice device = VK_NULL_HANDLE;
    PFN_vkDestroyAccelerationStructureKHR destroy = nullptr;
    VkAccelerationStructureKHR structure = VK_NULL_HANDLE;
    VkBuffer storage = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    u64 allocation_size = 0;
    AccelerationStructureKind kind = AccelerationStructureKind::BottomLevel;
    u32 capacity = 0;
    u64 memory_size = 0;
    u64 scratch_size = 0;
    bool built = false;
    VkAccelerationStructureBuildGeometryInfoKHR build_info{};
    std::vector<VkAccelerationStructureGeometryKHR> geometries;
    std::vector<u32> primitive_counts;
    std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
    VkBuffer instance_buffer = VK_NULL_HANDLE;
    VkDeviceMemory instance_memory = VK_NULL_HANDLE;
    void* instance_mapped = nullptr;
    u64 instance_bytes = 0;
    VkDeviceSize instance_allocation_size = 0;
};

constexpr u32 kBindlessPoolSets = 8;
constexpr u32 kMaxBindlessPools = 8;
constexpr u32 kMaxBindlessSpares = 2;


} // namespace whale::rhi
