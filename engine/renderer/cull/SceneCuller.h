#pragma once

// GPU scene cull (lane E4): one compute dispatch that turns a table of draw items into a compacted
// indirect draw list.
//
// Input is a flat item table this class uploads per frame; output is
//   * `args_buffer()`  - VkDrawIndexedIndirectCommand records, one per surviving item, whose
//                        `firstInstance` is the *item index* (see below),
//   * `count_buffer()` - the argument count, for vkCmdDrawIndexedIndirectCount,
//   * `visible_buffer()` - the caller's own id per surviving item, in the same order.
//
// `firstInstance == item index` is the contract with the vertex stage: a draw item's model matrix lives
// in a per-frame table indexed by that value, so one multi-draw call can draw items with different
// transforms without a descriptor or push-constant update per item.
//
// The pass is conservative. An item is dropped only when it is outside every frustum plane or when the
// hierarchical-Z walk proves it hidden; a box the shader cannot project (crossing the eye plane,
// non-finite, off screen) is kept. `record()` therefore never removes something the CPU reference would
// have kept, which is what `cull/SceneCullerCpu.h` checks against.

#include "whale/math/AABB.h"
#include "whale/math/Mat4.h"
#include "whale/renderer/HzbDecision.h"
#include "whale/rhi/Device.h"

#include <array>
#include <memory>
#include <span>
#include <vector>

namespace whale::renderer::cull {

inline constexpr u32 kSceneCullBindingParams = 0;
inline constexpr u32 kSceneCullBindingItems = 1;
inline constexpr u32 kSceneCullBindingHiz = 2;
inline constexpr u32 kSceneCullBindingArgs = 3;
inline constexpr u32 kSceneCullBindingCount = 4;
inline constexpr u32 kSceneCullBindingVisible = 5;
inline constexpr u32 kSceneCullBindingCountBindings = 6;
inline constexpr u32 kSceneCullGroupSize = 64;
inline constexpr u32 kSceneCullMaxMips = 6;
inline constexpr u32 kSceneCullArgsStride = 5u;

// One row of the item table. `id` is opaque to this class and comes back in the visible list.
struct SceneCullItem {
    AABB bounds{};
    u32 index_count = 0;
    u32 first_index = 0;
    u32 vertex_offset = 0;
    u32 flags = 0;
    u32 id = 0;
    u32 material = 0;
};

struct SceneCullMip {
    u32 offset = 0; // in vec2 texels from the start of the pyramid buffer
    u32 width = 0;
    u32 height = 0;
};

// Mip views for the min/max pyramid the shader walks, given the *depth* extent it was built from.
// The chain halves while both axes are above one texel and stops at kSceneCullMaxMips views, which
// matches the fixed `mip_offsets[6]`/`mip_sizes[6]` arrays in the shader. `half_mip0` selects a mip 0
// at half extent (a quarter of the memory), which is what the sample's pyramid builder produces by
// default; the offsets are in vec2 texels, back to back, so they fit the builder's flat buffer layout.
[[nodiscard]] std::vector<SceneCullMip> scene_cull_mip_views(u32 depth_width, u32 depth_height,
                                                           bool half_mip0);

struct SceneCullDesc {
    std::span<const u8> compute_spirv;
    u32 max_items = 0;
    u32 max_viewport_width = 0;
    u32 max_viewport_height = 0;
    u32 frame_slots = 2;
    // Create the model table as a vertex buffer instead of a storage buffer. The sample's forward pass
    // reads models from per-instance vertex attributes (locations 6-9), and one buffer cannot carry both
    // usages in this RHI; a caller that reads models from a shader keeps the storage default.
    bool models_as_vertex = false;
};

class SceneCuller {
public:
    SceneCuller(rhi::Device& device, const SceneCullDesc& desc);
    ~SceneCuller();

    SceneCuller(const SceneCuller&) = delete;
    SceneCuller& operator=(const SceneCuller&) = delete;
    SceneCuller(SceneCuller&&) = delete;
    SceneCuller& operator=(SceneCuller&&) = delete;

    [[nodiscard]] bool valid() const { return valid_; }
    [[nodiscard]] u32 item_capacity() const { return max_items_; }

    // Replaces the item table. Returns false when the list does not fit the capacity (rejecting is
    // better than silently culling a subset of the scene).
    [[nodiscard]] bool set_items(std::span<const SceneCullItem> items);

    // The per-item model table the vertex stage reads by `firstInstance`. Optional, but without it the
    // caller has to keep a second table in step with the item list, which is exactly the bookkeeping
    // `firstInstance == item index` exists to avoid. `count` entries are read, so the list must be at
    // least as long as the item list.
    [[nodiscard]] bool set_models(std::span<const Mat4> models);
    [[nodiscard]] const rhi::Buffer& models_buffer() const { return *models_buffer_; }

    // `pyramid` is the Strata-layout HZB storage buffer (vec2 per texel) built from this frame's depth.
    // `mips` must describe the buffer exactly as it was packed; pass an empty span to disable
    // occlusion (frustum culling still runs).
    [[nodiscard]] bool record(rhi::CommandList& commands, u64 frame_index, const Mat4& view_projection,
                              std::span<const SceneCullMip> mips, u32 viewport_width,
                              u32 viewport_height, u32 padding_texels, const rhi::Buffer* pyramid);

    // Device-free mirror of the flags word `record()` writes to uniforms.counts[3]: bit 0 is HZB use,
    // bit 1 is a non-empty item table. `record()` calls this too, so the value a headless test checks
    // cannot drift from the value the shader sees. With the HZB decision opt-in off this is exactly
    // the old `(levels && pyramid) | items` expression; with it on, a stale pyramid pointer alone can
    // no longer re-enable the walk.
    [[nodiscard]] static inline u32 cull_flags(bool has_mips, bool pyramid_present, bool has_items) noexcept {
        // Bit 1 is unchanged by the opt-in. Bit 0 keeps the old levels/pyramid condition, and when the
        // opt-in is on it also has to pass the process-wide decision: a non-null pyramid left over from
        // a frame that did build one is not permission to walk it.
        const u32 hzb = (has_mips && pyramid_present && hzb_use_allowed()) ? 1u : 0u;
        return hzb | (has_items ? 2u : 0u);
    }

    [[nodiscard]] const rhi::Buffer& args_buffer() const { return *args_buffer_; }
    [[nodiscard]] const rhi::Buffer& count_buffer() const { return *count_buffer_; }
    [[nodiscard]] const rhi::Buffer& visible_buffer() const { return *visible_buffer_; }
    [[nodiscard]] const rhi::Buffer& item_buffer() const { return *items_buffer_; }
    [[nodiscard]] u32 recorded_item_count() const { return item_count_; }

    // Debug/test: reads back the argument count, the argument records and the visible ids. Submits and
    // waits, so it must not be used per frame. Refuses (with count left at zero) when the shader wrote
    // a count above the argument capacity rather than clamping and reporting a truncated cut.
    [[nodiscard]] bool readback(u32& count, std::span<u32> args, std::span<u32> visible);

    // Frustum planes of a view-projection matrix, in the order the shader expects (left, right, bottom,
    // top, near, far), each normalised and pointing inside.
    static void extract_planes(const Mat4& view_projection, std::array<Vec4, 6>& out);

private:
    struct Uniforms {
        Mat4 view_projection;
        std::array<Vec4, 6> planes{};
        Vec4 viewport{};   // width, height, mip count, padding
        std::array<u32, 4> counts{};      // item count, capacity, args capacity, flags
        std::array<std::array<u32, 4>, kSceneCullMaxMips> mip_offsets{};
        std::array<std::array<u32, 4>, kSceneCullMaxMips> mip_sizes{};
    };

    [[nodiscard]] u32 uniform_slot(u64 frame_index) const {
        return static_cast<u32>(frame_index % frame_slots_);
    }
    void collect_retired();

    rhi::Device* device_ = nullptr;
    bool valid_ = false;
    u32 frame_slots_ = 2;
    u32 max_items_ = 0;
    u32 item_count_ = 0;
    u32 max_width_ = 0;
    u32 max_height_ = 0;
    // The shader reads a 64-byte record of four aligned vectors. Keeping the friendly item struct out
    // of the buffer and packing here is what stops a silent stride mismatch: a padded vec3 AABB is 24
    // bytes, not 12, and reading an item at the wrong offset looks exactly like a culling bug.
    struct GpuItem {
        std::array<f32, 4> bounds_min{};
        std::array<f32, 4> bounds_max{};
        std::array<u32, 4> draw{};  // index count, first index, vertex offset, flags
        std::array<u32, 4> extra{}; // id, material, reserved, reserved
    };
    static_assert(sizeof(GpuItem) == 64, "the scene cull item record must match scene_cull.comp");
    std::vector<GpuItem> staging_items_;

    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::vector<std::unique_ptr<rhi::DescriptorSet>> sets_;
    std::vector<std::unique_ptr<rhi::Buffer>> uniform_buffers_;
    std::unique_ptr<rhi::Buffer> items_buffer_;
    std::unique_ptr<rhi::Buffer> models_buffer_;
    std::unique_ptr<rhi::Buffer> args_buffer_;
    std::unique_ptr<rhi::Buffer> count_buffer_;
    std::unique_ptr<rhi::Buffer> visible_buffer_;
    std::unique_ptr<rhi::Buffer> count_zero_;
    std::unique_ptr<rhi::Buffer> count_readback_;
    std::unique_ptr<rhi::Buffer> args_readback_;
    std::unique_ptr<rhi::Buffer> visible_readback_;
    std::unique_ptr<rhi::Buffer> pyramid_dummy_;
    // Retired frame slots: a buffer is freed only once the submission that used it has retired.
    struct Retired {
        u64 serial = 0;
        std::unique_ptr<rhi::Buffer> buffer;
    };
    std::vector<Retired> retired_;
};

} // namespace whale::renderer::cull
