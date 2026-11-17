#pragma once

// GPU half of R11 Strata: uploads a cluster DAG, implements the same top-down
// cut as the CPU reference, frustum-culls the selected clusters, and compacts
// indexed draw arguments. The caller binds the mesh vertex/index buffers and
// calls draw_indexed_indirect_count(args, 0, count, 0, capacity).
//
// One record() call handles one material batch. It resets the counter, runs the
// cull compute pass, and leaves a Compute -> Graphics barrier behind. The
// uniform block is host-written immediately (Buffer::write is a plain memcpy),
// so two record() calls that share a uniform slot must be separated by a
// completed submission (submit + wait, or a readback); recording batch B into
// the same frame slot before batch A's dispatch has executed makes A read B's
// uniforms, and both dispatches share the args/count/visible lists. A culler
// per draw item, or an explicit wait between batches, is the supported shape.

#include "strata/StrataPageStreamer.h"
#include "strata/StrataPageTable.h"
#include "whale/asset/Strata.h"
#include "whale/asset/StrataFormat.h"
#include "whale/math/Mat4.h"
#include "whale/rhi/Device.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <span>
#include <vector>

namespace whale::renderer::strata {

inline constexpr u32 kStrataBindingParams = 0;
inline constexpr u32 kStrataBindingClusters = 1;
inline constexpr u32 kStrataBindingArgs = 2;
inline constexpr u32 kStrataBindingCount = 3;
inline constexpr u32 kStrataBindingVisible = 4;
inline constexpr u32 kStrataBindingHzb = 5;
inline constexpr u32 kStrataBindingRejected = 6;
inline constexpr u32 kStrataBindingRejectedCount = 7;
inline constexpr u32 kStrataBindingPageTable = 8;
inline constexpr u32 kStrataBindingPagePool = 9;
inline constexpr u32 kStrataBindingFallback = 10;
inline constexpr u32 kStrataBindingDrawn = 11;
// Lane C.3b: per-instance argument slots. `InstanceModels` holds one mat4 per instance of this mesh;
// `SlotTable` is written by the cut as uvec2 pairs (cluster index, instance index), so a draw record's
// firstInstance is a slot instead of a cluster. With no instances the shader loops once over
// params.model and neither buffer is read, which keeps the pre-C.3b dispatch byte-identical.
inline constexpr u32 kStrataBindingInstanceModels = 12;
inline constexpr u32 kStrataBindingSlotTable = 13;
// Lane C.6: page requests written by the cut for clusters whose own page is unmapped. The list is
// unordered and may repeat a page; the host deduplicates it through strata_page_requests_merge()
// before handing it to StrataPageTable::update().
inline constexpr u32 kStrataBindingRequestPages = 14;
inline constexpr u32 kStrataBindingRequestCount = 15;
inline constexpr u32 kStrataBindingCountBindings = 16;
// Page geometry vertex-stage bindings (set 7 of the page draw pipeline).
inline constexpr u32 kStrataGeometryBindingPool = 0;
inline constexpr u32 kStrataGeometryBindingPageTable = 1;
inline constexpr u32 kStrataGeometryBindingClusters = 2;
inline constexpr u32 kStrataGeometryBindingVisible = 3;
inline constexpr u32 kStrataGeometryBindingClusterOffsets = 4;
// Lane C.3b draw path: the vertex stage resolves firstInstance through the slot table and takes the
// model matrix from the instance list when the push constant's z flag is set. Both buffers exist on
// every culler, so the bindings are always valid and the off state just never reads them.
inline constexpr u32 kStrataGeometryBindingSlotTable = 5;
inline constexpr u32 kStrataGeometryBindingInstanceModels = 6;
inline constexpr u32 kStrataGeometryBindingCount = 7;
inline constexpr u32 kStrataGroupSize = 64;
// Default ring depth, matching the RHI's default two frames in flight. The uniform block is
// host-written per record(), so it must live in a per-frame slot: a single buffer would be
// overwritten while a previous frame's command buffer is still reading it. The active depth comes
// from StrataCullerDesc::frame_slots (the sample passes Device::frames_in_flight()).
inline constexpr u32 kStrataFramesInFlight = 2;
inline constexpr u32 kStrataMaxFramesInFlight = 3;

// std140 layout shared with shaders/glsl/strata_cull.comp.
struct StrataCullUniforms {
    alignas(16) Mat4 view_projection;
    alignas(16) Mat4 model;
    alignas(16) Vec4 eye_near;
    alignas(16) Vec4 forward_tan;
    // viewport height, error threshold px, sampled-depth width, sampled-depth height. The last
    // two are the full-resolution extent even when mip 0 is half size, so the shader projects
    // the rect into the same pixel space as the CPU reference.
    alignas(16) Vec4 view_params;
    // material index, cluster count, capacity, flags (bit 0 = half-resolution mip 0).
    alignas(16) u32 material_index = 0;
    u32 cluster_count = 0;
    u32 capacity = 0;
    u32 material_flags = 0;
    // HZB pyramid built from the previous frame: mip 0 level count, mip 0 width, mip 0 height,
    // enabled.
    alignas(16) u32 hzb_levels = 0;
    u32 hzb_width = 0;
    u32 hzb_height = 0;
    u32 hzb_enabled = 0;
    // Page streaming: enabled, virtual page count, clusters per page, words per
    // page slot (page_stride / 4). Disabled keeps the flat cluster path.
    alignas(16) u32 pages_enabled = 0;
    u32 page_count = 0;
    u32 clusters_per_page = 0;
    u32 page_slot_words = 0;
    // Cluster index range this dispatch covers: first, count. A draw item's clusters form one
    // contiguous run because the builder emits a run per submesh, so record() can dispatch only
    // that run instead of the whole table. count == 0 means "the whole table" and reproduces the
    // pre-range dispatch exactly. z is the visibility slack as a float bit pattern (1.0 for a
    // static item). This is vec4 14 (byte 224) and must stay here: strata_cull.comp declares
    // uvec4 range directly after pages, so the shader's block ends at it.
    alignas(16) u32 cluster_range_first = 0;
    u32 cluster_range_count = 0;
    u32 bounds_expand_bits = 0x3F800000u; // float 1.0
    u32 cluster_range_reserved1 = 0;
    // Quantized geometry pages: enabled, geometry slot stride in words, maximum
    // index count of one cluster (the page draw's indexCount), reserved. Host-side
    // bookkeeping for the page tier: the geometry argument shader takes its index
    // count via push constant (StrataCuller.cpp) and does not read these fields,
    // so they sit past the cull block.
    alignas(16) u32 geometry_enabled = 0;
    u32 geometry_slot_words = 0;
    u32 geometry_index_count = 0;
    u32 geometry_reserved = 0;
};

// The cull shader's block ends at `range`; geometry_* is consumed by the host and
// the page tier instead, so it must stay outside the cull layout. Keeping it last
// means the cull block is the first fifteen vec4 (240 bytes) and the shader offsets
// cannot drift.
static_assert(offsetof(StrataCullUniforms, cluster_range_first) == 224,
              "cluster range must sit at shader offset 224 (vec4 14)");

static_assert(sizeof(StrataCullUniforms) == 256, "StrataCullUniforms must match the shader block");
// The cull shader takes one push-constant vec4: mode (0 = main, 1 = current-frame repair).
inline constexpr u32 kStrataCullPushBytes = 16;

struct StrataCullerDesc {
    // Cluster table from the .kstrata product (or an in-memory build).
    std::span<const asset::StrataCluster> clusters;
    // Optional shared cluster buffer. Instances that resolve to the same cluster table (the usual case
    // for a scene that places one mesh many times) otherwise each upload a private full copy, so the
    // GPU footprint is `draw_items x table_size`. When this buffer already holds at least
    // `clusters.size()` records the culler binds it instead of creating its own copy; the caller keeps
    // ownership, so it must outlive the culler. Left null, behaviour is unchanged.
    const rhi::Buffer* shared_clusters = nullptr;
    // SPIR-V of shaders/glsl/strata_cull.comp.
    std::span<const u8> compute_spirv;
    // Argument capacity. 0 selects clusters.size().
    u32 capacity = 0;
    // Instances that share this mesh (lane C.3b). 0 keeps one draw per cluster, exactly as before;
    // a larger value allocates the model and slot buffers and lets set_instances() drive the cut.
    u32 max_instances = 0;
    // Host-written uniform ring depth. 0 selects kStrataFramesInFlight.
    u32 frame_slots = kStrataFramesInFlight;
    // Optional per-frame HZB pyramids owned by StrataHzbPass. Slot s is built by frame s and read
    // by frame s+1: the culler binds slot (slot + N - 1) % N so frame N tests the pyramid frame
    // N-1 built. The HZB ring itself stays two deep (previous/current) for every N; only the
    // host-written uniform ring follows the RHI depth.
    std::array<const rhi::Buffer*, kStrataMaxFramesInFlight> hzb_buffers{};
    // Optional page directory. When non-empty the culler builds a residency
    // table and streams page payloads through a staging ring. `page_budget_bytes`
    // is the physical pool budget (0 selects all pages resident); root pages
    // are pinned and the rest are chosen by camera distance and the current cut.
    std::span<const asset::StrataPage> pages;
    // Optional v2 quantized geometry tier. When non-empty the culler builds the
    // geometry pool, publishes the page draw argument record and exposes the
    // vertex-stage descriptor set for shaders/glsl/strata_geometry.vert.
    std::span<const asset::StrataGeometryPage> geometry_pages;
    std::span<const u8> geometry_data;
    std::span<const u32> geometry_cluster_offsets;
    // SPIR-V of shaders/glsl/strata_geometry_args.comp. Required with geometry.
    std::span<const u8> geometry_args_spirv;
    // Optional shared set-7 layout. The sample creates it once so the page draw
    // pipeline and every culler agree on the descriptor set definition. When
    // null the culler creates and owns an equivalent layout.
    const rhi::DescriptorSetLayout* geometry_layout = nullptr;
    u64 page_budget_bytes = 0;
    // Page payload copies per frame. 0 selects the pool slot count.
    u32 page_uploads_per_frame = 8;
    // Lane C.6: let the cut raise page requests for clusters it had to resolve through the fallback
    // map. Off keeps the shader from ever writing the request buffer, so the pre-C.6 dispatch and the
    // residency update (empty requested list) stay byte-identical.
    bool page_requests = false;
};

class StrataCuller {
public:
    StrataCuller(rhi::Device& device, const StrataCullerDesc& desc);
    ~StrataCuller();

    StrataCuller(const StrataCuller&) = delete;
    StrataCuller& operator=(const StrataCuller&) = delete;
    StrataCuller(StrataCuller&&) = delete;
    StrataCuller& operator=(StrataCuller&&) = delete;

    [[nodiscard]] bool valid() const { return valid_; }
    [[nodiscard]] u32 cluster_count() const { return static_cast<u32>(clusters_.size()); }
    [[nodiscard]] u32 capacity() const { return capacity_; }
    // Argument records the cut can emit: one per cluster, or one per (cluster, instance) pair when the
    // culler holds instances. With no instances this equals capacity(), so callers that pass it as the
    // indirect draw's maxDrawCount keep their pre-C.3b value.
    [[nodiscard]] u32 pair_capacity() const { return pair_capacity_; }
    [[nodiscard]] u32 dispatch_group_count() const {
        return (cluster_count() + kStrataGroupSize - 1u) / kStrataGroupSize;
    }

    // Culls one material batch. `view` carries the view matrices and threshold;
    // `model` places the mesh instance in world space. The uniform block is written to the
    // slot for the device's current frame. Rejected clusters are frozen into the repair list.
    // Declares the instances that share this mesh, in slot order. Requires desc.max_instances > 0 and
    // models.size() <= max_instances; an empty list returns to the single-instance path. The list is
    // snapshotted, so the caller may reuse its storage right after the call.
    [[nodiscard]] bool set_instances(std::span<const Mat4> models);
    [[nodiscard]] u32 max_instances() const { return max_instances_; }
    [[nodiscard]] u32 instance_count() const { return instance_count_; }
    // Reads the (cluster, instance) slot table the last cut wrote. `count` is the number of records the
    // caller requested to inspect; entries past the draw count are undefined, so compare against the
    // visible count from readback().
    [[nodiscard]] bool readback_slots(u32& count, std::span<u32> slots) const;

    [[nodiscard]] bool record(rhi::CommandList& commands, const asset::StrataView& view, u32 material_index,
                              const Mat4& model = Mat4::identity());

    // Same as record() with an explicit frame slot. Tests use it to record two consecutive
    // frames in one process and prove the uniform rings are independent.
    [[nodiscard]] bool record_for_frame(rhi::CommandList& commands, const asset::StrataView& view,
                                        u32 material_index, const Mat4& model, u64 frame_index);

    // Re-tests only the clusters record() rejected against the pyramid frame `frame_index`
    // built, then fills the second indirect argument list. Must be recorded after the
    // current-frame HZB build and before the repair draw. Leaves Compute -> Graphics behind.
    [[nodiscard]] bool record_repair(rhi::CommandList& commands, u64 frame_index);

    // Debug/test readback. Submits and waits, so call between frames.
    [[nodiscard]] bool readback(u32& count, std::span<u32> visible, std::span<u32> args) const;
    // Reads the repair counters and lists: pre-repair rejected count, repaired count, the
    // repaired cluster indices and the frozen rejected list.
    [[nodiscard]] bool readback_repair(u32& rejected_count, u32& repaired_count, std::span<u32> repaired,
                                       std::span<u32> rejected) const;
    // Reads the host-written uniform block of one frame slot.
    [[nodiscard]] bool read_uniforms(u32 slot, StrataCullUniforms& uniforms) const;

    // Selects the previous-frame HZB for the next record(). `levels`, `width` and `height`
    // describe mip 0 of the pyramid that was built for the previous frame; `pixel_width` /
    // `pixel_height` are the sampled-depth extent (0 selects width/height). `half_mip0` must
    // match the builder. The caller must gate this on StrataHzbPass::ready_for_cull(). Disabled
    // is the default and reproduces the pre-HZB cut exactly.
    // Visibility slack for an item whose bounds no longer describe its posed geometry. A skinned
    // item is culled with bind-pose bounds, so a pose that swings a limb out subtends more than the
    // rest pose. scale > 1 widens the sphere and the HZB box by that factor, which keeps an
    // animated cluster from being cut while it is still on screen; the LOD error is untouched, so
    // the cut selects the same level. 1.0 (the default) reproduces the static path exactly.
    void set_bounds_expand(f32 scale) {
        bounds_expand_ = scale > 0.0f && std::isfinite(scale) ? scale : 1.0f;
    }
    [[nodiscard]] f32 bounds_expand() const { return bounds_expand_; }

    void set_hzb(bool enabled, u32 levels, u32 width, u32 height, bool half_mip0 = false, u32 pixel_width = 0,
                 u32 pixel_height = 0) {
        hzb_enabled_ = enabled;
        hzb_levels_ = levels;
        hzb_width_ = width;
        hzb_height_ = height;
        hzb_half_mip0_ = half_mip0;
        hzb_pixel_width_ = pixel_width != 0u ? pixel_width : width;
        hzb_pixel_height_ = pixel_height != 0u ? pixel_height : height;
    }
    // Replaces the cached HZB ring after StrataHzbPass::resize(). New descriptor sets are
    // created and the old ones are retired until the submission that last used them has
    // completed, so no in-flight command buffer can observe a rewritten binding. `buffers`
    // must contain one non-null entry per frame slot, in slot order. Returns false for an
    // invalid span; if the descriptor ring cannot be allocated (pool exhaustion) it falls back
    // to an in-place rebind so the culler never points at buffers the pass is about to retire.
    [[nodiscard]] bool set_hzb_buffers(std::span<const rhi::Buffer* const> buffers);
    // Frees retired descriptor rings whose last use has completed; record() drains this too.
    void collect_retired();
    [[nodiscard]] const rhi::Buffer* hzb_buffer_for_slot(u32 slot) const {
        return slot < frame_slots_ ? hzb_buffers_[slot] : nullptr;
    }
    [[nodiscard]] bool hzb_enabled() const { return hzb_enabled_; }
    [[nodiscard]] u32 frame_slots() const { return frame_slots_; }
    [[nodiscard]] u32 uniform_slot(u64 frame_index) const {
        return static_cast<u32>(frame_index % frame_slots_);
    }

    // Page residency is armed when the descriptor carried a page directory and
    // the budget could pin every root page.
    [[nodiscard]] bool pages_enabled() const { return pages_enabled_; }
    // True only when a page directory plus a matching geometry tier were both
    // accepted. The sample must keep the flat .kmesh draw otherwise.
    [[nodiscard]] bool geometry_pages_enabled() const { return geometry_pages_enabled_; }
    // True when the accepted geometry tier carries the page skin stream (a
    // valid skinned product flags every page). Selection requires this before a
    // skinned item may take the page path; a product cooked before the skin
    // extension stays flat.
    [[nodiscard]] bool geometry_skin_enabled() const {
        for (const asset::StrataGeometryPage& page : geometry_pages_) {
            if ((page.flags & asset::kStrataGeometryFlagSkinned) != 0u) {
                return true;
            }
        }
        return false;
    }
    [[nodiscard]] u32 geometry_stride() const { return geometry_stride_; }
    [[nodiscard]] const rhi::DescriptorSetLayout& geometry_descriptor_layout() const {
        return *geometry_layout_ptr_;
    }
    // The page draw reads the visible list, the slot table and the instance models, all written by
    // this frame's cull, so the set follows the frame slot exactly like the cull descriptor sets.
    [[nodiscard]] const rhi::DescriptorSet& geometry_descriptor_set(u64 frame_index) const {
        return *geometry_sets_[uniform_slot(frame_index)];
    }
    // One 20-byte VkDrawIndirectCommand: {indexCount, instanceCount, 0, 0, 0}.
    [[nodiscard]] const rhi::Buffer& geometry_args_buffer() const { return *geometry_args_buffer_; }
    [[nodiscard]] StrataPageTable* page_table() { return page_table_.get(); }
    [[nodiscard]] const StrataPageTable* page_table() const { return page_table_.get(); }
    [[nodiscard]] StrataPageStreamer* page_streamer() { return page_streamer_.get(); }
    [[nodiscard]] const StrataPageStreamer* page_streamer() const { return page_streamer_.get(); }
    [[nodiscard]] const StrataPageStats& page_stats() const;
    // Reads the GPU page table (virtual page -> slot + 1). Submits and waits.
    [[nodiscard]] bool read_page_table(std::span<u32> table) const;
    // Lane C.6. `readback_page_requests()` submits and waits, returns the *merged* list: sanitised,
    // deduplicated and severity-ordered, ready for StrataPageTable::update(). When `out_severities`
    // is non-empty it is filled index-aligned with `out` (each page's worst LOD gap) so the caller
    // can pass both to the residency update. The result is also kept as the pending list (and the
    // pending severities), so the next record_for_frame() can feed it to the residency update
    // without the caller having to pass it back - see set_page_requests() to override that.
    [[nodiscard]] u32 readback_page_requests(std::span<u32> out, std::span<u32> out_severities = {});
    // Overrides the list the next residency update uses. Empty clears it, which restores the pre-C.6
    // behaviour (residency driven by the eye position alone).
    void set_page_requests(std::span<const u32> pages);
    [[nodiscard]] bool page_requests_enabled() const { return page_requests_; }
    [[nodiscard]] u32 pending_page_request_count() const {
        return static_cast<u32>(pending_page_requests_.size());
    }

    [[nodiscard]] const rhi::Buffer& args_buffer() const { return *args_buffer_; }
    [[nodiscard]] const rhi::Buffer& count_buffer() const { return *count_buffer_; }
    [[nodiscard]] const rhi::Buffer& visible_buffer() const { return *visible_buffer_; }
    // Second indirect draw: survivors of the current-frame repair pass only.
    [[nodiscard]] const rhi::Buffer& repair_args_buffer() const { return *repair_args_buffer_; }
    [[nodiscard]] const rhi::Buffer& repair_count_buffer() const { return *repair_count_buffer_; }
    [[nodiscard]] const rhi::Buffer& repair_visible_buffer() const { return *repair_visible_buffer_; }
    [[nodiscard]] const rhi::DescriptorSetLayout& descriptor_layout() const { return *layout_; }
    [[nodiscard]] static std::span<const rhi::DescriptorBinding> bindings();

private:
    rhi::Device* device_ = nullptr;
    std::vector<asset::StrataCluster> clusters_;
    u32 capacity_ = 0;
    u32 frame_slots_ = kStrataFramesInFlight;
    bool valid_ = false;

    // The buffer every descriptor write goes through. It is either `cluster_buffer_` or, when the
    // caller supplied `shared_clusters`, that buffer. Kept separate from the owner so a shared table
    // costs no per-instance allocation.
    const rhi::Buffer* cluster_view_ = nullptr;
    std::unique_ptr<rhi::Buffer> cluster_buffer_;
    std::unique_ptr<rhi::Buffer> args_buffer_;
    std::unique_ptr<rhi::Buffer> count_buffer_;
    std::unique_ptr<rhi::Buffer> visible_buffer_;
    // Current-frame repair: main-pass rejected indices, their counter, and the second indirect
    // argument list the repair dispatch fills.
    std::unique_ptr<rhi::Buffer> rejected_buffer_;
    std::unique_ptr<rhi::Buffer> rejected_count_buffer_;
    std::unique_ptr<rhi::Buffer> repair_args_buffer_;
    std::unique_ptr<rhi::Buffer> repair_count_buffer_;
    std::unique_ptr<rhi::Buffer> repair_visible_buffer_;
    std::array<std::unique_ptr<rhi::Buffer>, kStrataMaxFramesInFlight> uniform_buffers_;
    // Per-instance dispatch rings. Both are host-written every record() (the model list may change per
    // frame) and read by the cut, so they follow the uniform ring instead of living in one buffer.
    std::array<std::unique_ptr<rhi::Buffer>, kStrataMaxFramesInFlight> instance_models_;
    std::array<std::unique_ptr<rhi::Buffer>, kStrataMaxFramesInFlight> slot_tables_;
    std::unique_ptr<rhi::Buffer> slot_readback_;
    std::vector<Mat4> instance_staging_;
    u32 max_instances_ = 0;
    u32 instance_count_ = 0;
    u32 pair_capacity_ = 0;
    std::unique_ptr<rhi::Buffer> count_zero_;
    std::unique_ptr<rhi::Buffer> count_readback_;
    std::unique_ptr<rhi::Buffer> visible_readback_;
    std::unique_ptr<rhi::Buffer> args_readback_;
    std::unique_ptr<rhi::Buffer> rejected_count_readback_;
    std::unique_ptr<rhi::Buffer> repair_count_readback_;
    std::unique_ptr<rhi::Buffer> repair_visible_readback_;
    std::unique_ptr<rhi::Buffer> rejected_readback_;
    std::unique_ptr<rhi::Buffer> dummy_hzb_;
    // Page residency. The streamer owns the pool/page-table/fallback buffers;
    // the drawn bitset suppresses duplicate ancestor fallbacks.
    std::vector<asset::StrataPage> pages_;
    std::vector<asset::StrataGeometryPage> geometry_pages_;
    std::vector<u8> geometry_data_;
    std::vector<u32> geometry_cluster_offsets_;
    bool page_requests_ = false;
    std::vector<u32> pending_page_requests_;
    std::vector<u32> pending_page_priorities_;
    std::unique_ptr<rhi::Buffer> request_buffer_;
    std::unique_ptr<rhi::Buffer> request_count_buffer_;
    std::unique_ptr<rhi::Buffer> request_count_zero_;
    std::unique_ptr<rhi::Buffer> request_readback_;
    std::unique_ptr<rhi::Buffer> request_dummy_;
    std::unique_ptr<rhi::Buffer> request_count_readback_;
    std::unique_ptr<StrataPageTable> page_table_;
    std::unique_ptr<StrataPageStreamer> page_streamer_;
    std::unique_ptr<rhi::Buffer> dummy_page_table_;
    std::unique_ptr<rhi::Buffer> dummy_page_pool_;
    std::unique_ptr<rhi::Buffer> dummy_fallback_;
    std::unique_ptr<rhi::Buffer> drawn_;
    std::unique_ptr<rhi::Buffer> drawn_zero_;
    u64 drawn_bytes_ = 0;
    bool pages_enabled_ = false;
    // Visibility slack for items whose bounds do not track their pose. 1.0 keeps the static path.
    f32 bounds_expand_ = 1.0f;
    // Geometry page tier: published argument record, vertex-stage descriptor
    // set, and the finalize compute pass that turns the visible count into the
    // single instanced draw record.
    bool geometry_pages_enabled_ = false;
    u32 geometry_stride_ = 0;
    std::unique_ptr<rhi::Buffer> geometry_args_buffer_;
    std::unique_ptr<rhi::DescriptorSetLayout> geometry_layout_;
    const rhi::DescriptorSetLayout* geometry_layout_ptr_ = nullptr;
    std::array<std::unique_ptr<rhi::DescriptorSet>, kStrataMaxFramesInFlight> geometry_sets_;
    std::unique_ptr<rhi::DescriptorSetLayout> geometry_args_layout_;
    std::unique_ptr<rhi::DescriptorSet> geometry_args_set_;
    // v2: same args shader bound to the current-frame repair lists.
    std::unique_ptr<rhi::DescriptorSet> geometry_args_repair_set_;
    std::unique_ptr<rhi::Pipeline> geometry_args_pipeline_;
    std::array<const rhi::Buffer*, kStrataMaxFramesInFlight> hzb_buffers_{};
    u32 hzb_levels_ = 0;
    u32 hzb_width_ = 0;
    u32 hzb_height_ = 0;
    u32 hzb_pixel_width_ = 0;
    u32 hzb_pixel_height_ = 0;
    bool hzb_half_mip0_ = false;
    bool hzb_enabled_ = false;
    // Repair only consumes a rejected list produced by the same frame's main record().
    u64 last_cull_frame_ = ~0ull;

    using DescriptorRing =
        std::array<std::array<std::unique_ptr<rhi::DescriptorSet>, 2>, kStrataMaxFramesInFlight>;
    struct RetiredDescriptors {
        u64 after_frame = 0;
        DescriptorRing sets;
    };

    void configure_descriptor_set(rhi::DescriptorSet& set, u32 slot, u32 mode, const rhi::Buffer& hzb);

    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    // [frame slot][0 = main pass, 1 = repair pass]. Each set binds its own arguments, count,
    // visible list and HZB slot; both share the frame's uniform block.
    DescriptorRing descriptors_;
    std::vector<RetiredDescriptors> retired_descriptors_;
    // Last frame whose main/repair dispatch could have read the HZB ring; ~0 means never used.
    u64 last_hzb_use_frame_ = ~0ull;
    std::unique_ptr<rhi::Pipeline> pipeline_;
};

} // namespace whale::renderer::strata
