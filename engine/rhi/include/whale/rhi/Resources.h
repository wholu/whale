#pragma once

#include "whale/core/Config.h"

#include <memory>
#include <span>

namespace whale::rhi {

class Texture;
class Sampler;

enum class VertexFormat : u8 {
    Float2,
    Float3,
    Float4,
};

struct VertexAttribute {
    u32 location = 0;
    u32 offset = 0;
    VertexFormat format = VertexFormat::Float3;
};

enum class BufferUsage : u8 {
    Vertex,
    // Host-visible vertex buffer for CPU-deformed meshes (cloth, morph targets).
    // Writable through Buffer::write() and usable directly as a vertex buffer.
    DynamicVertex,
    Index,
    Uniform,
    // Device-local storage buffer. Shaders may read and write it; the buffer also
    // carries TRANSFER_DST/SRC so initial data and readback copies are possible.
    Storage,
    // Host-visible storage buffer. Same shader usage as Storage, mapped for
    // write()/read(). Intended for small counters and argument blocks that the
    // CPU updates per frame or reads back after the frame fence retires; large
    // particle state stays in device-local Storage buffers.
    StorageDynamic,
    // Device-local indirect argument buffer. Usable as a storage buffer so a
    // compute pass can fill draw/dispatch arguments, and as an indirect buffer
    // for vkCmdDraw*Indirect / vkCmdDispatchIndirect.
    Indirect,
    // Host-visible transfer source/destination used for readback.
    Staging,
    // Vertex/index data readable by an acceleration-structure build. Requires the device's
    // ray_tracing capability; creation otherwise fails and returns nullptr.
    AccelerationGeometry,
    // Device-local scratch storage for one acceleration-structure build.
    AccelerationScratch,
    // Device-local, device-addressable storage for TLAS instance records and similar
    // ray-tracing inputs.
    AccelerationStorage,
};

enum class TextureFormat : u8 {
    Bgra8Srgb,
    Bgra8Unorm,
    Rgba8Srgb,
    Rgba8Unorm,
    Rgba16Float,
    Rg16Float,
    Rg11b10Float,
    R16Float,
    R32Float,
    Depth32Float,
    // Block-compressed sampled formats produced by the texture cooker.
    Bc7Unorm,
    Bc7Srgb,
    Bc5Unorm,
    Astc4x4Unorm,
    Astc4x4Srgb,
    Astc6x6Unorm,
    Astc6x6Srgb,
};

// Human-readable format name for logs and diagnostics.
[[nodiscard]] const char* texture_format_name(TextureFormat format);

// One mip level for Device::upload_texture(). row_pitch is the number of bytes between rows (or
// block rows for compressed formats); it must be at least the format's tight pitch and a whole
// number of blocks/texels. size must cover row_pitch * block_rows.
struct TextureUploadMip {
    const void* data = nullptr;
    u64 size = 0;
    u32 width = 0;
    u32 height = 0;
    u32 row_pitch = 0;
};

enum class TextureLayout : u8 {
    Undefined,
    ColorAttachment,
    TransferSrc,
    TransferDst,
    ShaderRead,
    Present,
    DepthAttachment,
    // Read/write storage image access (VK_IMAGE_LAYOUT_GENERAL).
    General,
};

enum class TextureUsage : u32 {
    None = 0,
    ColorAttachment = 1u << 0,
    TransferSrc = 1u << 1,
    TransferDst = 1u << 2,
    Sampled = 1u << 3,
    DepthAttachment = 1u << 4,
    CubeCompatible = 1u << 5,
    // Storage image (compute read/write). The format must report
    // VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT on optimal tiling.
    Storage = 1u << 6,
};

[[nodiscard]] constexpr TextureUsage operator|(TextureUsage a, TextureUsage b) {
    return static_cast<TextureUsage>(static_cast<u32>(a) | static_cast<u32>(b));
}

enum class ShaderStage : u32 {
    None = 0,
    Vertex = 1u << 0,
    Fragment = 1u << 1,
    Compute = 1u << 2,
};

[[nodiscard]] constexpr ShaderStage operator|(ShaderStage a, ShaderStage b) {
    return static_cast<ShaderStage>(static_cast<u32>(a) | static_cast<u32>(b));
}

enum class DescriptorType : u8 {
    UniformBuffer,
    CombinedImageSampler,
    StorageBuffer,
    // Read/write storage image. The texture must be in TextureLayout::General
    // when the dispatch executes; the FrameGraph compute pass does that for you.
    StorageImage,
    // Top-level acceleration structure sampled by rayQueryEXT. Only valid on devices that
    // report DeviceCapabilities::ray_query; layout creation fails otherwise.
    AccelerationStructure,
};

struct DescriptorBinding {
    u32 binding = 0;
    DescriptorType type = DescriptorType::UniformBuffer;
    ShaderStage stages = ShaderStage::Vertex | ShaderStage::Fragment;
    // Number of array elements. Values above one are only valid on devices that report
    // DeviceCapabilities::descriptor_indexing; a layout request otherwise fails cleanly.
    u32 count = 1;
    // Descriptor-indexing flags. Partially bound arrays may leave slots unwritten; the shader
    // must not sample an unwritten slot. Update-after-bind lets a slot be rewritten while a set
    // is bound (single-writer, externally synchronised) instead of rebuilding the set.
    bool partially_bound = false;
    bool update_after_bind = false;
};

struct SampledImageBinding {
    const Texture* texture = nullptr;
    const Sampler* sampler = nullptr;
};

// Access kind for an explicit buffer memory barrier. Use these instead of guessing
// stage/access masks when a compute pass produces arguments or storage consumed by
// graphics (or the other way around).
enum class BufferAccess : u8 {
    None,
    ShaderRead,
    ShaderWrite,
    ShaderReadWrite,
    TransferRead,
    TransferWrite,
    IndirectRead,
    VertexRead,
    IndexRead,
    UniformRead,
    HostRead,
    HostWrite,
};

// Coarse execution scope for CommandList::memory_barrier(). Compute and Graphics cover
// the shader stages plus their fixed-function consumers (vertex input, indirect args,
// color/depth attachment output); Transfer covers copy/clear work.
enum class MemoryScope : u8 {
    All,
    Compute,
    Graphics,
    Transfer,
};

struct SamplerDesc {
    bool linear = true;
    bool repeat = true;
    // Explicit mip selection (textureLod) requires a maximum LOD of VK_LOD_CLAMP_NONE.
    bool mip_linear = true;
    u32 anisotropy = 1;
    // Enables hardware depth comparison. Sampled depth arrays use this with LESS_OR_EQUAL.
    bool compare = false;
    bool compare_less_or_equal = true;
};

// Depth/stencil comparison used by pipelines and comparison samplers.
enum class CompareOp : u8 {
    Never,
    Less,
    Equal,
    LessOrEqual,
    Greater,
    NotEqual,
    GreaterOrEqual,
    Always,
};

struct ClearColor {
    f32 red = 0.0f;
    f32 green = 0.0f;
    f32 blue = 0.0f;
    f32 alpha = 1.0f;
};

struct TextureDesc {
    u32 width = 0;
    u32 height = 0;
    TextureFormat format = TextureFormat::Bgra8Srgb;
    TextureUsage usage = TextureUsage::ColorAttachment;
    u32 mip_levels = 1;
    bool is_cubemap = false;
    // Array layers for non-cubemap textures (shadow cascade arrays). The default view is a
    // 2D array covering every layer; per-layer 2D views are created on demand for attachments.
    u32 layers = 1;
    // Forces a 2D array view even when `layers` is 1. A shader that declares an arrayed image
    // (sampler2DArray, OpTypeImage Arrayed = 1) requires it; multi-layer textures already get
    // an array view, so this only covers the single-layer case.
    bool arrayed = false;
    const char* name = "texture";
};

// Image plus view. Created by Device; imported swapchain images are owned by the swapchain.
class Texture {
public:
    Texture();
    ~Texture();

    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;
    Texture(Texture&&) = delete;
    Texture& operator=(Texture&&) = delete;

    [[nodiscard]] u32 width() const;
    [[nodiscard]] u32 height() const;
    [[nodiscard]] TextureFormat format() const;
    [[nodiscard]] TextureLayout layout() const;
    [[nodiscard]] u32 mip_levels() const;
    [[nodiscard]] bool is_cubemap() const;
    // True when the default view is a 2D array view: every multi-layer texture, plus
    // single-layer textures created with TextureDesc::arrayed.
    [[nodiscard]] bool is_arrayed() const;

    // Internal: wraps an image owned by the swapchain. `usage` is the subset of TextureUsage
    // bits the swapchain was actually created with; transfer helpers reject operations whose bit
    // is absent instead of recording an invalid command.
    void set_native_image(void* image, void* view, TextureFormat format, u32 width, u32 height,
                          TextureUsage usage);

    // Native interop for external renderers (ImGui's Vulkan backend). The values are
    // VkImageView / VkImage / VkImageLayout and are only valid while this texture lives.
    // Engine code must never branch on them; they exist so a UI backend can bind the
    // viewport without the RHI exposing its internals everywhere.
    [[nodiscard]] void* native_view() const;
    [[nodiscard]] void* native_image() const;
    [[nodiscard]] u32 native_layout() const;

    struct Impl;

private:
    friend class Device;
    friend class CommandList;
    friend class DescriptorSet;
    std::unique_ptr<Impl> impl_;
};

class Buffer;
class AccelerationStructure;

// Immutable sampler state. Created by Device. Samplers are shared by materials.
class Sampler {
public:
    Sampler();
    ~Sampler();

    Sampler(const Sampler&) = delete;
    Sampler& operator=(const Sampler&) = delete;
    Sampler(Sampler&&) = delete;
    Sampler& operator=(Sampler&&) = delete;

    struct Impl;

private:
    friend class Device;
    friend class DescriptorSet;
    std::unique_ptr<Impl> impl_;
};

// Descriptor set layout describing one set (set 0, set 1, ...).
class DescriptorSetLayout {
public:
    DescriptorSetLayout();
    ~DescriptorSetLayout();

    DescriptorSetLayout(const DescriptorSetLayout&) = delete;
    DescriptorSetLayout& operator=(const DescriptorSetLayout&) = delete;
    DescriptorSetLayout(DescriptorSetLayout&&) = delete;
    DescriptorSetLayout& operator=(DescriptorSetLayout&&) = delete;

    struct Impl;

private:
    friend class Device;
    friend class DescriptorSet;
    std::unique_ptr<Impl> impl_;
};

// One allocated descriptor set. Created by Device from a layout; its storage is owned by the
// device-wide descriptor pool, or by a bindless pool that retires after the frame that used it
// completes (see docs/rhi-v11.md).
class DescriptorSet {
public:
    DescriptorSet();
    ~DescriptorSet();

    DescriptorSet(const DescriptorSet&) = delete;
    DescriptorSet& operator=(const DescriptorSet&) = delete;
    DescriptorSet(DescriptorSet&&) = delete;
    DescriptorSet& operator=(DescriptorSet&&) = delete;

    // Both writers validate the binding number and type against the set layout in debug builds.
    void write_uniform_buffer(u32 binding, const Buffer& buffer, u64 size, u64 offset = 0);
    void write_combined_image_sampler(u32 binding, const Texture& texture, const Sampler& sampler);
    // Writes consecutive array elements starting at first_index into a CombinedImageSampler
    // binding declared with count > 1. The whole range must fit the layout's descriptor count.
    // Null entries are rejected (use a real 1x1 fallback texture instead); unwritten slots are
    // legal only when the binding was created with partially_bound.
    void write_combined_image_sampler_array(u32 binding, u32 first_index,
                                            std::span<const SampledImageBinding> images);
    // Storage buffer binding for compute and (future) vertex/fragment storage access.
    void write_storage_buffer(u32 binding, const Buffer& buffer, u64 size = 0, u64 offset = 0);
    // Binds the full default view as a read/write storage image (layout General).
    void write_storage_image(u32 binding, const Texture& texture);
    // Binds a top-level acceleration structure for rayQueryEXT. The set layout must declare an
    // AccelerationStructure binding; the call is ignored (with an assertion in debug) otherwise.
    void write_acceleration_structure(u32 binding, const AccelerationStructure& structure);

    struct Impl;

private:
    friend class Device;
    friend class CommandList;
    std::unique_ptr<Impl> impl_;
};

struct PipelineDesc {
    std::span<const u8> vertex_spirv;
    std::span<const u8> fragment_spirv;
    std::span<const VertexAttribute> attributes;
    // Optional per-instance attributes bound at vertex buffer binding 1 with
    // input rate INSTANCE. Instanced draws bind their instance data there; a
    // non-empty list requires instance_stride to be non-zero.
    std::span<const VertexAttribute> instance_attributes;
    std::span<const DescriptorSetLayout*> descriptor_layouts;
    u32 vertex_stride = 0;
    u32 instance_stride = 0;
    bool depth_test = false;
    bool depth_write = false;
    bool cull_back_faces = false;
    bool cull_front_faces = false;
    // Offscreen passes set use_swapchain_format=false and select their color format. Passes
    // without a depth attachment (fullscreen post/IBL work) also clear depth_attachment so the
    // pipeline is compatible with its render pass.
    bool use_swapchain_format = true;
    // Color attachment formats in attachment order. `color_attachment_count` selects how many are
    // used (1-4). MRT is supported on offscreen targets and dynamic rendering; the backbuffer path
    // stays single-target. R1 adds attachments 2 and 3 for the GBuffer.
    TextureFormat color_format = TextureFormat::Bgra8Srgb;
    TextureFormat color_format1 = TextureFormat::Rg16Float;
    TextureFormat color_format2 = TextureFormat::Rgba8Unorm;
    TextureFormat color_format3 = TextureFormat::Rg16Float;
    bool depth_attachment = true;
    TextureFormat depth_format = TextureFormat::Depth32Float;
    CompareOp depth_compare = CompareOp::LessOrEqual;
    // Depth-only shadow passes render without a color attachment and with an optional fragment
    // stage for alpha-masked casters.
    bool depth_only = false;
    u32 color_attachment_count = 1;
    bool depth_bias_enable = false;
    f32 depth_bias_constant = 0.0f;
    f32 depth_bias_slope = 0.0f;
    // When the caller flips clip-space Y (or uses a negative viewport height), the winding
    // order in framebuffer space reverses; set this to keep culling correct.
    bool front_face_clockwise = false;
    // Standard source-alpha/one-minus-source-alpha blending. Used by the editor's UI
    // composite and by any translucent fullscreen pass.
    bool alpha_blend = false;
    // Additive blending (source * source_alpha + destination). Used by emissive
    // particle sprites and the instanced light orbs.
    bool additive_blend = false;
    // v2: which color attachments receive the blend above. Defaults to all four
    // so existing decal/DBuffer and UI pipelines are unchanged. A translucent
    // draw inside an MRT pass sets 0x1 so velocity/material targets keep straight
    // writes instead of accumulating a blended alpha over opaque pixels.
    u32 blend_attachments = 0xFu;
    // Push constant bytes visible to the vertex and fragment stages. Zero disables the
    // range. The byte range starts at offset 0; use CommandList::push_constants().
    u32 push_constant_size = 0;
    // Debug-only label handed to the validation layer via VkDebugUtilsObjectNameInfoEXT.
    // A graphics pipeline is the one Vulkan object whose validation messages name neither
    // the pass nor the shader, so an unnamed pipeline turns a one-line fix into a hunt.
    const char* debug_name = nullptr;
};

// Compute pipeline. The descriptor set layouts are indexed by set number (set 0 first).
// Push constants start at offset 0 and are visible to the compute stage.
struct ComputePipelineDesc {
    std::span<const u8> spirv;
    std::span<const DescriptorSetLayout*> descriptor_layouts;
    u32 push_constant_size = 0;
    const char* name = "compute";
};

// GPU buffer. Created by Device; the default constructor produces an empty handle.
class Buffer {
public:
    Buffer();
    ~Buffer();

    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    Buffer(Buffer&&) = delete;
    Buffer& operator=(Buffer&&) = delete;

    [[nodiscard]] u64 size() const;

    // Updates a host-visible buffer (Uniform, Staging, and DynamicVertex buffers). Copies size
    // bytes at the given offset and returns false for device-local buffers or out-of-range
    // writes.
    bool write(const void* data, u64 size, u64 offset = 0);
    // Reads from a host-visible buffer into CPU memory.
    //
    // Exact synchronization contract: this call performs no synchronization. The submission that
    // last wrote the bytes must already have retired on the host timeline:
    //   * Device::wait_idle(), or
    //   * Device::frame_completed(producing_frame) == true, or
    //   * Device::wait_readback(ticket) == ReadbackStatus::Ok for a ticket returned by
    //     Device::capture_texture(), or
    //   * the vkQueueWaitIdle() inside Device::submit_immediate().
    // For a capture, prefer Device::read_buffer(buffer, ticket, ...): it validates that the
    // ticket belongs to this buffer and bounds the wait. A ticket that has not been waited is
    // not sufficient. When the writer was a transfer command recorded by hand, record a
    // buffer_barrier(..., BufferAccess::TransferWrite, BufferAccess::HostRead) after the copy.
    // Reading while the GPU still owns the buffer is a host/device race that no validation layer
    // can see.
    bool read(void* data, u64 size, u64 offset = 0) const;

    struct Impl;

private:
    friend class Device;
    friend class CommandList;
    friend class DescriptorSet;
    std::unique_ptr<Impl> impl_;
};

// Graphics pipeline. Created by Device.
class Pipeline {
public:
    Pipeline();
    ~Pipeline();

    Pipeline(const Pipeline&) = delete;
    Pipeline& operator=(const Pipeline&) = delete;
    Pipeline(Pipeline&&) = delete;
    Pipeline& operator=(Pipeline&&) = delete;

    struct Impl;

private:
    friend class Device;
    friend class CommandList;
    std::unique_ptr<Impl> impl_;
};

// Timestamp query pool. Results are copied into per-frame-slot host-visible buffers at frame
// end; read them through Device::query_pool_results() after the slot fence retires. At least
// two frames of latency are expected, so reading never waits for the GPU.
class QueryPool {
public:
    QueryPool();
    ~QueryPool();

    QueryPool(const QueryPool&) = delete;
    QueryPool& operator=(const QueryPool&) = delete;
    QueryPool(QueryPool&&) = delete;
    QueryPool& operator=(QueryPool&&) = delete;

    [[nodiscard]] u32 count() const;

    // Usable query indices per frame slot. The pool is sliced across the device's frames in
    // flight so concurrent submissions never share query indices; timestamps recorded through
    // this pool must index below this value, not count(). Zero when the pool cannot be sliced.
    [[nodiscard]] u32 slot_capacity() const;

    struct Impl;

private:
    friend class Device;
    friend class CommandList;
    std::unique_ptr<Impl> impl_;
};

// Records draw commands into the current frame's command buffer.
// Obtained from Device::command_list() between begin_frame() and end_frame().
class CommandList {
public:
    CommandList();
    ~CommandList();

    CommandList(const CommandList&) = delete;
    CommandList& operator=(const CommandList&) = delete;
    CommandList(CommandList&&) = delete;
    CommandList& operator=(CommandList&&) = delete;

    void bind_pipeline(const Pipeline& pipeline);
    void bind_vertex_buffer(const Buffer& buffer, u32 binding = 0, u64 offset = 0);
    void bind_index_buffer(const Buffer& buffer, u64 offset = 0);
    void bind_descriptor_set(u32 set, const DescriptorSet& descriptors);
    // Compute variants. A compute pipeline keeps its own bound layout, so graphics and
    // compute state can be interleaved without the descriptor bind asserting.
    void bind_compute_pipeline(const Pipeline& pipeline);
    void bind_compute_descriptor_set(u32 set, const DescriptorSet& descriptors);
    // Uploads push constants to the currently bound graphics pipeline. The byte range must
    // fit the pipeline's push_constant_size.
    void push_constants(const void* data, u32 size, u32 offset = 0);
    // Same for the bound compute pipeline.
    void push_compute_constants(const void* data, u32 size, u32 offset = 0);
    void set_viewport(f32 x, f32 y, f32 width, f32 height);
    void set_scissor(i32 x, i32 y, u32 width, u32 height);
    void draw(u32 vertex_count, u32 first_vertex = 0, u32 instance_count = 1, u32 first_instance = 0);
    void draw_indexed(u32 index_count, u32 instance_count = 1, u32 first_index = 0, i32 vertex_offset = 0,
                      u32 first_instance = 0);
    // Indirect draws read VkDrawIndirectCommand / VkDrawIndexedIndirectCommand records.
    // stride 0 means the tightly packed record size (16 or 20 bytes).
    void draw_indirect(const Buffer& arguments, u64 offset = 0, u32 draw_count = 1, u32 stride = 0);
    void draw_indexed_indirect(const Buffer& arguments, u64 offset = 0, u32 draw_count = 1, u32 stride = 0);
    // GPU-driven draw count. max_draw_count bounds the records read from the count buffer.
    void draw_indirect_count(const Buffer& arguments, u64 arguments_offset, const Buffer& count,
                             u64 count_offset, u32 max_draw_count, u32 stride = 0);
    void draw_indexed_indirect_count(const Buffer& arguments, u64 arguments_offset, const Buffer& count,
                                     u64 count_offset, u32 max_draw_count, u32 stride = 0);
    void dispatch(u32 group_count_x, u32 group_count_y = 1, u32 group_count_z = 1);
    // Arguments are three uint32 workgroup counts (VkDispatchIndirectCommand).
    void dispatch_indirect(const Buffer& arguments, u64 offset = 0);

    // Transition a texture to a layout. The current layout is tracked by the texture.
    void transition(Texture& texture, TextureLayout new_layout);

    // Queue-family ownership transfer for a texture created with VK_SHARING_MODE_EXCLUSIVE.
    // Record release_texture() on the queue that owns the image and acquire_texture() on the
    // queue taking ownership. The two submissions must be ordered by a semaphore (the device's
    // async-compute ring does this), and the image must not be used between the two. The release
    // keeps the current layout; the acquire applies `new_layout` (pass the layout the texture is
    // already in when no transition is wanted). Both are no-ops when the source and destination
    // families match, which is the Overlay case.
    void release_texture(Texture& texture, u32 destination_family);
    void acquire_texture(Texture& texture, u32 source_family, TextureLayout new_layout);

    void clear_color(Texture& texture, const ClearColor& color);
    void copy_texture(Texture& source, Texture& destination);
    // Copies a region from a host-visible staging buffer into a texture
    // subresource. `destination` must already be in TransferDst and `source`
    // must carry BufferUsage::Staging (TRANSFER_SRC) and be readable by the
    // transfer stage. row_pitch is the number of bytes between rows (or block
    // rows for block-compressed formats); it must be at least the tight row
    // size for `width` and a whole number of blocks/texels. A padded pitch is
    // honoured for every supported format.
    void copy_buffer_to_texture(const Buffer& source, Texture& destination, u64 source_offset, u32 mip, u32 x,
                                u32 y, u32 width, u32 height, u32 row_pitch);
    // Copies tightly packed image data into a host-visible staging buffer. The texture must
    // already be in TransferSrc; the destination buffer needs TransferDst usage.
    void copy_texture_to_buffer(Texture& source, const Buffer& destination, u64 offset = 0, u32 mip = 0,
                                u32 layer = 0);
    void copy_buffer(const Buffer& source, const Buffer& destination, u64 size, u64 source_offset = 0,
                     u64 destination_offset = 0);

    // Buffer memory barrier with explicit access kinds. Use ShaderWrite -> TransferRead for
    // storage readback, ShaderWrite -> IndirectRead after a culling compute pass, and
    // ShaderWrite -> ShaderRead between compute producers and fragment consumers.
    void buffer_barrier(const Buffer& buffer, BufferAccess source, BufferAccess destination);
    // Global execution/memory barrier between scopes (all buffers and images).
    void memory_barrier(MemoryScope source, MemoryScope destination);
    // Named hazards used by the renderer. Both include indirect-command, vertex and index
    // reads on the graphics side and shader write visibility on the compute side.
    void compute_to_graphics_barrier();
    void graphics_to_compute_barrier();

    // Writes a GPU timestamp into the pool at the current point in the command stream. No-op
    // when timestamp queries are unavailable on the device.
    void write_timestamp(const QueryPool& pool, u32 index);

    // Rasterize into the current swapchain image. Load preserves the previous contents.
    // The backbuffer depth buffer is cleared when load_existing is false and preserved otherwise.
    void begin_backbuffer_rendering(bool load_existing, const ClearColor& clear, f32 depth_clear = 1.0f);

    // Rasterize into an arbitrary color texture (offscreen HDR targets, cubemap faces during IBL
    // baking). The caller transitions color/depth first. mip/layer select the attachment view.
    void begin_rendering(Texture& color, Texture* depth, bool load_color, const ClearColor& clear,
                         bool load_depth, f32 depth_clear = 1.0f, u32 mip = 0, u32 layer = 0);
    // MRT variant: color0 (HDR) and color1 (velocity) share depth and raster state.
    void begin_rendering_mrt(Texture& color, Texture& color1, Texture* depth, bool load_color,
                             const ClearColor& clear, bool load_depth, f32 depth_clear = 1.0f, u32 mip = 0,
                             u32 layer = 0);
    // General MRT variant for 1-4 color attachments in attachment order (the GBuffer uses four).
    // Every target shares the same load/clear policy because the graph only produces all-clear or
    // all-load passes today.
    void begin_rendering_mrt(std::span<Texture* const> colors, Texture* depth, bool load_color,
                             const ClearColor& clear, bool load_depth, f32 depth_clear = 1.0f, u32 mip = 0,
                             u32 layer = 0);
    // Depth-only rendering into one array layer (shadow cascades). Records the same dynamic
    // rendering / render-pass fallback split as begin_rendering.
    void begin_depth_rendering(Texture& depth, u32 layer, bool load_existing, f32 clear_depth = 1.0f);
    void end_rendering();

    // Native VkCommandBuffer, valid only while the frame is recording. Passed to
    // ImGui_ImplVulkan_RenderDrawData without adding Vulkan includes to engine headers.
    [[nodiscard]] void* native_handle() const;

    // Internal: Device installs the native command buffer and backbuffer targets at frame start.
    void set_native_handle(void* handle);
    // Internal: queue family that executes this command buffer. Used by the ownership-transfer
    // helpers; the graphics list records the graphics family, the async list its own family.
    void set_queue_family(u32 family);
    // Internal: indirect-draw capabilities resolved at device creation. The command list cannot
    // see Device::Impl (the struct is defined below the draw entry points), so the values are
    // copied when the frame or immediate command buffer is installed.
    void set_indirect_capabilities(bool multi_draw_indirect, bool draw_indirect_first_instance,
                                   bool draw_indirect_count, u32 max_draw_indirect_count);
    // Internal: context shared by offscreen rendering (render-pass fallback, extent).
    void set_native_context(void* device_impl, u32 width, u32 height);
    void set_backbuffer_target(void* framebuffer, void* backbuffer_view, void* render_pass_clear,
                               void* render_pass_load, void* cmd_begin_rendering, void* cmd_end_rendering,
                               bool dynamic_rendering, u32 width, u32 height, void* depth_view,
                               Texture* depth_texture);

    struct Impl;

private:
    friend class Device;
    std::unique_ptr<Impl> impl_;
};

} // namespace whale::rhi
