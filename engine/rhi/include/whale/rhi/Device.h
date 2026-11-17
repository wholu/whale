#pragma once

#include "whale/core/Config.h"
#include "whale/rhi/BackendRegistry.h"
#include "whale/rhi/RayTracing.h"
#include "whale/rhi/Resources.h"

#include <functional>
#include <memory>
#include <span>

namespace whale::rhi {

class ImplicitWriteTracker;

// Highest Vulkan API version the RHI may use for the instance and the device. Vulkan has no
// runtime switch that lowers a physical device's reported version, so a cap is enforced by
// withholding every feature struct, extension and core command introduced after it. A 1.3
// driver can therefore be exercised as a 1.1 device without pretending the driver changed:
// DeviceCapabilities::api_version reports the selected version and
// physical_device_api_version reports what the driver advertises.
enum class ApiVersion : u8 {
    // Follow the physical device. The default; on a 1.3+ driver this is the 1.3 path.
    Latest = 0,
    Vulkan11,
    Vulkan12,
    Vulkan13,
};

struct DeviceDesc {
    void* window_handle = nullptr; // SDL_Window*
    u32 width = 0;
    u32 height = 0;
    bool enable_validation = true;
    bool force_render_pass = false; // test the non-dynamic-rendering fallback
    // Submission ring depth, clamped to [2, 3]. Two is the long-standing default: the CPU can
    // record frame N while frame N-1 executes. Three adds one more queued frame, widening the
    // window in which a readback has already retired at the cost of one more set of command
    // buffers, fences, semaphores and every caller-owned per-frame ring. The async-compute ring
    // and Device::frames_in_flight() follow this value exactly.
    u32 frames_in_flight = 2;
    // Requests the asynchronous-compute ring (see AsyncComputeSupport). Off by default: the
    // frame model is unchanged and every workload records on the graphics queue.
    bool enable_async_compute = false;
    // Caps the Vulkan API version used by the RHI (see ApiVersion). The instance advertises the
    // capped version and the device enables only feature structs defined by it. Defaults to
    // Latest, which preserves the existing 1.2/1.3 path.
    ApiVersion max_api_version = ApiVersion::Latest;
    // Forces the per-record fallback for multi-draw indirect even when the device advertises
    // multiDrawIndirect. Used to keep the fallback path covered on hardware that supports the
    // feature; the capability report then matches the path that is actually recorded.
    bool force_multi_draw_loop = false;
    const char* application_name = "whale";
    // The seam: which backend must answer (None = the registry picks the
    // lowest id that supports the feature level), and the feature level the
    // renderer relies on.
    BackendId preferred_backend = BackendId::None;
    u32 feature_level = kMaxFeatureLevel;
};

// How Device::create() resolved the asynchronous-compute request.
enum class AsyncComputeMode : u8 {
    // No ring was created; the device is the single-queue-timeline device it always was.
    Disabled = 0,
    // A queue family with VK_QUEUE_COMPUTE_BIT and without VK_QUEUE_GRAPHICS_BIT. Work on this
    // ring can execute concurrently with the graphics submission.
    Dedicated,
    // No compute-only family: the ring uses a second queue of the graphics family, or the
    // graphics queue itself when that family exposes one queue. Command recording, semaphores and
    // the workload split are identical, but the driver serialises the work, so there is no
    // overlap. This keeps the feature testable on devices without a dedicated family.
    Overlay,
};

struct AsyncComputeSupport {
    AsyncComputeMode mode = AsyncComputeMode::Disabled;
    // A compute-only queue family exists on the physical device.
    bool available = false;
    // The device was created with the ring; compute_command_list()/submit_compute() are usable.
    bool enabled = false;
    // enabled && mode == Dedicated. Only this configuration can overlap with graphics.
    bool overlaps = false;
    u32 queue_family = 0;
    // Empty when the request was satisfied; a short reason otherwise.
    const char* reason = "";
};

// Narrow interop surface required by ImGui's Vulkan backend. Every pointer is a native
// Vulkan handle (VkInstance, VkPhysicalDevice, VkDevice, VkQueue, VkDescriptorPool,
// VkRenderPass) and stays owned by the device. Do not retain any of them past destroy().
struct NativeDeviceHandles {
    void* instance = nullptr;
    void* physical_device = nullptr;
    void* device = nullptr;
    void* graphics_queue = nullptr;
    u32 graphics_queue_family = 0;
    // Device API version reported to the UI backend: the historical 1.2 ceiling on the default
    // path, or the requested cap when DeviceDesc::max_api_version is not Latest.
    u32 api_version = 0;
    u32 swapchain_image_count = 0;
    u32 min_image_count = 0;
    bool dynamic_rendering = false;
};

// Coarse physical-device class. Mirrors VkPhysicalDeviceType so callers can pick a
// capability profile without including Vulkan headers.
enum class DeviceClass : u8 { Other = 0, Integrated, Discrete, Virtual, Cpu };

// Capabilities relevant to the R0/R1 renderer path. Compute and timestamp queries are core
// Vulkan features but are reported explicitly so callers can degrade instead of guessing.
// The mobile/VR fields are additive: the desktop path never reads them, and a device that
// does not advertise a feature leaves it false.
struct DeviceCapabilities {
    // Vulkan API version the device was opened against and the version the physical device
    // advertises, both packed like VK_MAKE_API_VERSION (major << 22 | minor << 12 | patch).
    // api_version never exceeds DeviceDesc::max_api_version.
    u32 api_version = 0;
    u32 physical_device_api_version = 0;
    bool compute = false;
    bool timestamps = false;
    bool indirect_draw = true;
    bool indirect_draw_count = false;
    // multiDrawIndirect: one vkCmdDraw*Indirect may carry more than one argument record.
    // drawIndirectFirstInstance: argument records may start at a non-zero instance.
    // max_draw_indirect_count is the device limit for the drawCount argument (1 when the
    // feature is off). draw_indexed_indirect(count > 1) records a single multi-draw when
    // multi_draw_indirect is true and loops over the records otherwise.
    bool multi_draw_indirect = false;
    bool draw_indirect_first_instance = false;
    u32 max_draw_indirect_count = 1;
    bool indirect_dispatch = true;
    bool storage_image = false;
    // Optional core feature: vertex-stage storage buffer writes. Enabled when the
    // device reports it; the skin-cache vertex-fetch test needs it for readback.
    bool vertex_storage_writes = false;
    f32 timestamp_period_ns = 0.0f;
    u32 max_compute_workgroup_counts[3] = {0, 0, 0};
    u32 max_compute_workgroup_invocations = 0;
    u32 max_compute_shared_memory = 0;
    // Image limits used by paged shadow atlases and future virtual texturing. A depth array
    // page pool must fit in max_image_array_layers; page dimensions must fit the 2D limit.
    u32 max_image_array_layers = 0;
    u32 max_texture_dimension_2d = 0;

    DeviceClass device_class = DeviceClass::Other;
    // Multiview is advertised by the device and enabled at device creation. The VR
    // path is still a stub, so nothing records multiview draws yet.
    bool multiview = false;
    u32 max_multiview_view_count = 0;
    // Mobile texture compression. ASTC is the usual mobile target; BC7 is the
    // desktop fallback that the current .ktex cooker already emits.
    bool astc = false;
    bool bc = false;

    // Ray tracing. `ray_tracing` covers BLAS/TLAS creation and builds through
    // Device::build_acceleration_structure(); `ray_query` covers rayQueryEXT in compute
    // shaders. Both require VK_KHR_acceleration_structure plus a device address. Intel UHD
    // reports false for both, so every RT call is a clean no-op there.
    bool ray_tracing = false;
    bool ray_query = false;
    u32 acceleration_structure_scratch_alignment = 0;
    u32 max_acceleration_instances = 0;

    // Vulkan 1.2 descriptor indexing. `descriptor_indexing` requires runtime descriptor arrays,
    // partially bound bindings, update-after-bind sampled images and non-uniform sampled-image
    // array indexing. Bindless material textures are only created when this is true; otherwise
    // the renderer keeps one descriptor set per material.
    bool descriptor_indexing = false;
    bool descriptor_indexing_partially_bound = false;
    bool descriptor_indexing_update_after_bind = false;
    bool descriptor_indexing_nonuniform = false;
    // Usable sampled-image slots for one descriptor array, from the update-after-bind limits.
    u32 max_bindless_textures = 0;
};

// Lifetime counters for the dedicated update-after-bind descriptor pools. Every bindless set
// layout family gets a pool sized for the largest layout seen so far; a superseded pool is
// retired until the frame that may still reference it has completed, then kept as a spare for
// reuse or destroyed. `live_pools` is the number of VkDescriptorPool objects currently alive.
struct BindlessPoolStats {
    u32 live_pools = 0;
    u32 active_pools = 0;
    u32 spare_pools = 0;
    u32 retired_pools = 0;
    u32 live_sets = 0;
    u64 pools_created = 0;
    u64 pools_reused = 0;
    u64 pools_destroyed = 0;
};

// Completion token for one Device::capture_texture() copy.
//
// The capture is recorded on the producing frame's command buffer and retires with that frame's
// submission, not when end_frame() returns. capture_texture() fills this ticket; pass it to
// wait_readback() (bounded wait) or readback_status() (non-blocking poll) instead of calling
// Device::wait_idle(). The ticket names the submission by frame index, so it stays valid after
// the per-frame slot has been reused by a later frame.
//
// The fields are public only so the ticket is an allocation-free value type. Treat them as
// opaque; capture_texture() and wait_readback() are the only writers.
struct ReadbackTicket {
    u64 frame_index = 0;  // Device::frame_index() while the producing frame was recording
    u64 device_token = 0; // identity of the Device that filled the ticket
    u64 buffer_token = 0; // identity of the staging Buffer the copy targeted
    u32 slot = 0;         // submission-ring slot used by the producing frame
    u32 slot_count = 0;   // ring depth active when the ticket was filled
    bool valid = false;   // false until a capture succeeds
};

// Result of a readback poll or wait. Values other than Ok are explicit failures; callers must
// not map the staging buffer on any of them.
enum class ReadbackStatus : u8 {
    Ok = 0,
    // readback_status(): the producing submission is still in flight.
    Pending,
    // wait_readback(): the bounded wait expired before the fence signalled. The ticket stays
    // valid, so the caller may wait again, poll, or schedule other work.
    Timeout,
    // capture_texture() was called but end_frame() has not submitted that frame yet.
    NotSubmitted,
    // The ticket is uninitialised, was filled by a different Device, belongs to a different
    // ring depth, or the Device has been destroyed.
    InvalidTicket,
    // VK_ERROR_DEVICE_LOST was observed. No further fence wait is attempted.
    DeviceLost,
    // An unexpected VkResult other than VK_SUCCESS/VK_TIMEOUT/VK_NOT_READY/DEVICE_LOST.
    Error,
};

// Stable name for logs and test diagnostics.
[[nodiscard]] const char* readback_status_name(ReadbackStatus status);

// Default and maximum bound for wait_readback()/read_buffer(). There is deliberately no
// "wait forever" value: a stuck GPU must become a Timeout, never a hang.
inline constexpr u64 kReadbackDefaultTimeoutNs = 1'000'000'000ull; // 1 s
inline constexpr u64 kReadbackMaxTimeoutNs = 5'000'000'000ull;     // 5 s

// Vulkan device, swapchain, and the two-frame submission loop.
//
// Frame model:
//   begin_frame() -> optionally record application work -> end_frame()
// M1 records only a clear, but the interface is the one the renderer will use.
class Device {
public:
    Device();
    ~Device();

    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;
    Device(Device&&) = delete;
    Device& operator=(Device&&) = delete;

    [[nodiscard]] bool create(const DeviceDesc& desc);
    void destroy();

    // Requests a swapchain rebuild; the next begin_frame() applies it.
    void resize(u32 width, u32 height);

    // Returns false when the frame is skipped (minimized, out of date, acquire failure).
    [[nodiscard]] bool begin_frame();
    void end_frame();

    void wait_idle();

    // Number of frame slots the submission loop keeps in flight (DeviceDesc::frames_in_flight,
    // clamped to [2, 3]). Callers that keep per-frame GPU state, such as the skin cache or the
    // cloth solver, must size their rings from this value.
    [[nodiscard]] u32 frames_in_flight() const;

    // Non-blocking completion query for the deferred-readback pattern.
    //
    // True when the submission that produced `frame_index` (the value returned by
    // frame_index() while that frame was recorded) has retired. begin_frame()
    // waits on the fence of the slot it is about to reuse, so every frame older
    // than that fence is complete; wait_idle() and a swapchain rebuild mark all
    // submitted frames complete. No vkWaitForFences or vkQueueWaitIdle is issued
    // here, so a caller can poll a staging buffer before mapping it without ever
    // stalling the CPU on the GPU.
    [[nodiscard]] bool frame_completed(u64 frame_index) const;

    // Records and submits one off-frame command list, then waits for the queue. Used for
    // startup work such as baking IBL cubemaps before the first frame. Not re-entrant with
    // begin_frame()/end_frame().
    bool submit_immediate(const std::function<void(CommandList&)>& record);

    // ---------------------------------------------------------------------------------------
    // Asynchronous compute ring
    // ---------------------------------------------------------------------------------------
    //
    // Contract:
    //   begin_frame()                     opens the graphics command buffer and (when enabled)
    //                                     the per-slot compute command buffer state
    //   compute_command_list()            records compute work on the async family
    //   submit_compute()                  ends + submits that command buffer, signals the
    //                                     compute-completion semaphore
    //   end_frame()                       submits graphics, waiting on the compute-completion
    //                                     semaphore before every graphics and transfer stage that
    //                                     can consume compute output (ALL_GRAPHICS, TRANSFER,
    //                                     DRAW_INDIRECT and COMPUTE_SHADER)
    //
    // The ring is per-frame-slot (Device::frames_in_flight()), so two or three compute command
    // buffers can be in flight. When the ring is enabled a compute submission is made every frame, even when
    // nothing was recorded (an empty command buffer): the compute-done/graphics-done semaphore pair
    // is then signalled and consumed exactly once per frame, and the graphics submission always
    // waits on it at those stages. Resource ownership between the two families
    // is explicit: record CommandList::release_texture() on the family that currently owns the
    // texture and CommandList::acquire_texture() on the family taking it over. The semaphores
    // below order the two submissions, so the acquire always follows the release.
    [[nodiscard]] AsyncComputeSupport async_compute_support() const;
    [[nodiscard]] u32 graphics_queue_family() const;
    // Async queue family; equal to graphics_queue_family() in Overlay mode.
    [[nodiscard]] u32 compute_queue_family() const;

    // Compute command list for the current frame. Only valid between begin_frame() and
    // end_frame() and only when async_compute_support().enabled is true; the first call in a
    // frame starts recording. Returns the graphics list (unrecordable for async work) when the
    // ring is disabled, so a caller that ignores the support query fails loudly at dispatch
    // rather than silently dropping work.
    [[nodiscard]] CommandList& compute_command_list();
    // Ends and submits the current frame's compute command buffer. Returns false when the ring is
    // disabled, the frame is closed, or nothing was recorded. end_frame() submits any recording
    // that was not submitted explicitly, so an early return is never lost work.
    bool submit_compute();
    // True once the current frame's compute submission exists. begin_frame() clears it; end_frame()
    // always creates the submission when the ring is enabled.
    [[nodiscard]] bool compute_submitted() const;
    // Non-blocking completion query for the compute submission of `frame_index`. Independent of
    // frame_completed(): it reads the compute queue's own fence.
    [[nodiscard]] bool compute_frame_completed(u64 frame_index) const;

    [[nodiscard]] std::unique_ptr<Buffer> create_buffer(const void* data, u64 size,
                                                        BufferUsage usage = BufferUsage::Vertex);
    [[nodiscard]] std::unique_ptr<Texture> create_texture(const TextureDesc& desc);
    [[nodiscard]] std::unique_ptr<Pipeline> create_pipeline(const PipelineDesc& desc);
    [[nodiscard]] std::unique_ptr<Pipeline> create_compute_pipeline(const ComputePipelineDesc& desc);
    [[nodiscard]] std::unique_ptr<Sampler> create_sampler(const SamplerDesc& desc);
    // Ray-tracing resources. Returns nullptr when DeviceCapabilities::ray_tracing is false or
    // the descriptor is invalid. A created structure still has to be built before use.
    [[nodiscard]] std::unique_ptr<AccelerationStructure>
    create_acceleration_structure(const AccelerationStructureDesc& desc);
    // Records the build on an immediate command list and waits. For a TLAS, `instances` replaces
    // the instance table (its size must not exceed AccelerationStructureDesc::max_instances).
    // For a BLAS the instance list is ignored. A failed build leaves `built()` false and is
    // reported through the return value; the structure stays reusable for a later attempt.
    [[nodiscard]] bool build_acceleration_structure(
        AccelerationStructure& structure, std::span<const AccelerationInstance> instances = {});
    // Convenience summary used by the renderer. Consistent with capabilities().
    [[nodiscard]] RayTracingSupport ray_tracing_support() const;
    [[nodiscard]] std::unique_ptr<DescriptorSetLayout>
    create_descriptor_set_layout(std::span<const DescriptorBinding> bindings);
    [[nodiscard]] std::unique_ptr<DescriptorSet> create_descriptor_set(const DescriptorSetLayout& layout);

    // Timestamp profiling. Pools may be reset and written every frame; results are copied into a
    // per-slot staging buffer at end_frame() and become readable once that slot's fence retires.
    [[nodiscard]] std::unique_ptr<QueryPool> create_query_pool(u32 count);
    // Copies the most recent completed results into `results`. Returns false when no completed
    // frame is available or timestamp queries are unsupported.
    [[nodiscard]] bool query_pool_results(const QueryPool& pool, std::span<u64> results) const;
    // Identifies the frame that produced the currently readable results.
    [[nodiscard]] u64 query_pool_result_frame(const QueryPool& pool) const;
    // Nanoseconds per timestamp tick; 0 when timestamps are unavailable.
    [[nodiscard]] f32 timestamp_period_ns() const;
    [[nodiscard]] bool timestamps_enabled() const;

    // Uploads tightly packed pixels into an existing sampled texture. The row pitch is derived
    // from the texture format (4 bytes for RGBA8, 8 for RGBA16F, 2 for R16F, 16 per block for
    // compressed formats), so the pointer must hold exactly the tightly packed image. The upload
    // uses a staging buffer, transitions the image to ShaderRead, and waits for the copy to
    // finish. Mipmaps are not generated yet: textures have one level and are sampled linearly.
    bool upload_texture(Texture& texture, const void* pixels, u64 size);

    // Uploads a complete mip chain. Each level is copied at its own row_pitch: a padded pitch is
    // expressed through VkBufferImageCopy::bufferRowLength in texels, and the mip's size must
    // cover row_pitch * block_rows. The image must have been created with matching mip_levels
    // and TextureUsage::TransferDst. Returns false with a log message for an unsupported format,
    // an invalid pitch or size, or a device error.
    bool upload_texture(Texture& texture, std::span<const TextureUploadMip> mips);

    // Queries the physical device for sampled-image plus transfer-destination
    // support on optimal tiling. Block-compressed formats that the device does
    // not implement (notably ASTC on some desktop GPUs) return false.
    [[nodiscard]] bool texture_format_supported(TextureFormat format) const;

    // Records a copy of an acquired color texture into a host-visible staging buffer on the
    // current frame's command list. Call between begin_frame() and end_frame(). Restores the
    // texture's layout.
    //
    // Frame-gated completion: when `ticket` is non-null and the call succeeds, it is filled with
    // the producing frame's completion token. The bytes are readable after
    // wait_readback(*ticket) returns Ok (or readback_status(*ticket) reports Ok), without
    // end_frame() + wait_idle(). The old wait_idle() path still works: wait_idle() and a
    // swapchain rebuild retire every ticket. A ticket is invalidated only by Device::destroy()
    // (or by using it with another Device). Keep the staging buffer alive until the ticket is
    // Ok and the read has been performed.
    bool capture_texture(Texture& texture, Buffer& staging, u32 layer = 0,
                         ReadbackTicket* ticket = nullptr);

    // Non-blocking completion query for a capture ticket. Returns Ok once the submission that
    // produced the copy has retired, Pending while it is in flight, NotSubmitted before
    // end_frame() submitted that frame, and InvalidTicket/DeviceLost for the error cases.
    // Never calls vkWaitForFences.
    [[nodiscard]] ReadbackStatus readback_status(const ReadbackTicket& ticket) const;

    // Waits only for the submission that produced the capture, using that frame slot's existing
    // graphics fence. Never calls vkDeviceWaitIdle() and never waits for a later frame.
    //
    // Contract:
    //   * `timeout_ns` is clamped to kReadbackMaxTimeoutNs; there is no unbounded mode.
    //   * Waiting twice is allowed. Once the producing frame is complete (including after slot
    //     reuse), later waits return Ok immediately.
    //   * Timeout leaves the ticket valid for a later poll/wait.
    //   * VK_ERROR_DEVICE_LOST latches the lost state and returns DeviceLost from then on.
    [[nodiscard]] ReadbackStatus
    wait_readback(const ReadbackTicket& ticket,
                  u64 timeout_ns = kReadbackDefaultTimeoutNs) const;

    // Checked readback: validates that `ticket` belongs to this Device and to `buffer`, waits
    // for it (bounded), and only then calls buffer.read(). Returns false and reads nothing when
    // the ticket is invalid, timed out, or belongs to another buffer. This is the preferred
    // alternative to a raw Buffer::read() after capture_texture().
    [[nodiscard]] bool read_buffer(const Buffer& buffer, const ReadbackTicket& ticket, void* data,
                                   u64 size, u64 offset = 0,
                                   u64 timeout_ns = kReadbackDefaultTimeoutNs) const;

    [[nodiscard]] CommandList& command_list();

    // Valid between begin_frame() and end_frame(). Points at the acquired swapchain image.
    [[nodiscard]] Texture& backbuffer();
    // Depth attachment matching the current swapchain image (D32_SFLOAT).
    [[nodiscard]] Texture& depth_buffer();
    [[nodiscard]] TextureFormat swapchain_format() const;
    // TextureUsage bits the swapchain images were actually created with. TRANSFER_SRC and
    // TRANSFER_DST are only present when VkSurfaceCapabilitiesKHR::supportedUsageFlags reported
    // them; the FrameGraph imports the backbuffer with this set so clear/copy/capture can be
    // rejected instead of recording a transfer the image does not support.
    [[nodiscard]] TextureUsage swapchain_usage() const;

    [[nodiscard]] u32 width() const;
    [[nodiscard]] u32 height() const;
    [[nodiscard]] u64 frame_index() const;
    [[nodiscard]] bool validation_enabled() const;
    // Host-side implicit-GPU-write diagnostics. Bound to DeviceDesc::enable_validation: enabled
    // only when validation is on, a complete no-op otherwise. Safe to call before create() and
    // after destroy(); the returned object outlives an individual frame.
    [[nodiscard]] ImplicitWriteTracker& implicit_write_tracker();
    [[nodiscard]] const ImplicitWriteTracker& implicit_write_tracker() const;
    [[nodiscard]] bool dynamic_rendering_enabled() const;
    [[nodiscard]] DeviceCapabilities capabilities() const;
    // Vulkan API version selected at create(), packed like VK_MAKE_API_VERSION. This is the
    // physical device version clamped by DeviceDesc::max_api_version.
    [[nodiscard]] u32 api_version() const;
    // Bindless descriptor pool lifetime counters. Safe to call at any time after create().
    [[nodiscard]] BindlessPoolStats bindless_pool_stats() const;

    // Native handles for the UI backend. Only valid after create() and before destroy().
    [[nodiscard]] NativeDeviceHandles native_handles() const;

    // Render pass matching an offscreen ColorAttachment|Sampled target with the given
    // format. Returns nullptr in dynamic-rendering mode; ImGui accepts a null render pass
    // there. The returned VkRenderPass is cached by the device.
    [[nodiscard]] void* offscreen_render_pass(TextureFormat color_format, bool has_depth, bool load_color,
                                              bool load_depth) const;

    struct Impl;

private:
    // The backend object, owned through the registry: create() asks the selected
    // backend for one and destroy() hands it back. Raw because the concrete type
    // lives in the backend, never in this header.
    Impl* impl_ = nullptr;
    const BackendEntry* active_backend_ = nullptr;
};

} // namespace whale::rhi
