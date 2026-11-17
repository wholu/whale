#pragma once

// GPU half of the Strata HZB path: builds the min/max depth pyramid from the current frame's
// scene depth so the *next* frame's cluster cut can test against it. One storage buffer is kept
// per RHI frame slot. Frame N culls against slot (N + R - 1) % R (the pyramid frame N-1 built)
// and then writes slot N % R, where R is Device::frames_in_flight().
//
// The pass is independent of the mesh culler so every draw item shares one pyramid. It owns its
// compute pipeline, point sampler and descriptor sets; `buffer_for_slot()` exposes the buffers
// to StrataCullerDesc.

#include "whale/math/Mat4.h"
#include "whale/renderer/HzbDecision.h"
#include "whale/rhi/Device.h"
#include "strata/StrataDynamicOccluders.h"
#include "strata/StrataHzb.h"

#include <array>
#include <filesystem>
#include <memory>
#include <vector>

namespace whale::renderer::strata {

// Maximum RHI frames in flight; the active count comes from Device::frames_in_flight().
inline constexpr u32 kStrataHzbMaxFrameSlots = 3;

class StrataHzbPass {
public:
    StrataHzbPass();
    ~StrataHzbPass();
    StrataHzbPass(const StrataHzbPass&) = delete;
    StrataHzbPass& operator=(const StrataHzbPass&) = delete;

    // `max_width`/`max_height` size both slot buffers for the largest scene extent expected.
    // `options.half_mip0` selects the half-extent mip 0 (runtime default); the pyramid shape
    // (level count, offsets, memory) and the build dispatch chain follow from it.
    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& build_shader, u32 max_width,
                              u32 max_height, const StrataHzbBuildOptions& options = {});
    // Reallocates every slot for a new full scene extent, resetting the previous/current history.
    // The first frame after the change culls without occlusion; the next frame's build re-enables
    // it at the new extent. Old buffers and descriptor sets move to a retired list and are freed
    // once the submission that last used them has completed, so resize never stalls the queue.
    // Callers must rebind every StrataCuller to buffer_for_slot() after a successful resize.
    [[nodiscard]] bool resize(u32 width, u32 height);
    void destroy();

    [[nodiscard]] bool valid() const { return device_ != nullptr && pipeline_ != nullptr; }
    [[nodiscard]] u32 level_count() const { return levels_; }
    [[nodiscard]] u32 slot_count() const { return slot_count_; }
    [[nodiscard]] u32 max_width() const { return max_width_; }
    [[nodiscard]] u32 max_height() const { return max_height_; }
    // Incremented by every successful create()/resize(); consumers use it to detect stale bindings.
    [[nodiscard]] u64 generation() const { return generation_; }
    [[nodiscard]] usize pending_retirements() const { return retired_.size(); }
    [[nodiscard]] bool half_mip0() const { return options_.half_mip0; }
    // Mip 0 extent for a full scene extent, following strata_hzb_mip0_extent().
    [[nodiscard]] u32 mip0_width(u32 full_width) const {
        return strata_hzb_mip0_extent(full_width, options_.half_mip0);
    }
    [[nodiscard]] u32 mip0_height(u32 full_height) const {
        return strata_hzb_mip0_extent(full_height, options_.half_mip0);
    }
    [[nodiscard]] u64 memory_bytes() const {
        u64 bytes = 0;
        for (u32 slot = 0; slot < slot_count_; ++slot) {
            if (buffers_[slot] != nullptr) {
                bytes += buffers_[slot]->size();
            }
        }
        return bytes;
    }
    [[nodiscard]] const rhi::Buffer* buffer_for_slot(u32 slot) const {
        return slot < slot_count_ ? buffers_[slot].get() : nullptr;
    }
    [[nodiscard]] const rhi::Buffer* buffer_for_cull(u64 frame_index) const {
        return buffer_for_slot(
            static_cast<u32>((frame_index + slot_count_ - 1u) % slot_count_));
    }
    // Slot frame N builds. The current-frame repair pass re-tests against this pyramid.
    [[nodiscard]] const rhi::Buffer* buffer_for_frame(u64 frame_index) const {
        return buffer_for_slot(static_cast<u32>(frame_index % slot_count_));
    }

    // Records the pyramid build for `depth` (sampled depth, full resolution). Returns false when
    // the pass is disabled, the extent is zero or the buffers are too small; the caller must
    // then keep the culler's HZB path disabled for the following frame.
    [[nodiscard]] bool record(rhi::CommandList& commands, const rhi::Texture& depth, u32 width, u32 height,
                              u64 frame_index, const StrataHzbViewStamp& stamp);

    // Build/ready gate shared with the culler and SSR. With the HZB decision opt-in off this is
    // unconditionally true, so the GPU path and the recorded bytes are identical to the old path;
    // with it on, an empty decision stops both the build and the use of a previously built pyramid.
    [[nodiscard]] static inline bool build_permitted() noexcept { return hzb_use_allowed(); }

    // Dynamic-occluder mask (lane C.5a). The rects are mip 0 tile ranges covering this frame's moving
    // items; the build stamps those tiles as incomplete so the *next* frame's cut cannot reject a
    // cluster behind an occluder that has already moved on. Pass an empty list (the default) to clear
    // the mask, which restores the unmasked pyramid byte for byte. The mask lands in the slot the next
    // record() builds into, so call it before record() with the same frame index.
    void set_dynamic_rects(u64 frame_index, std::span<const StrataDynamicRect> rects);
    [[nodiscard]] u32 dynamic_rect_count(u64 frame_index) const {
        const usize slot = static_cast<usize>(frame_index % slot_count_);
        return slot < slot_count_ ? dynamic_rects_[slot] : 0u;
    }

    // Frees retired slot buffers/descriptor sets whose last use has completed. record() calls
    // this every frame, so steady-state playback never accumulates old generations. Public so a
    // caller that stops recording (HZB toggled off) can still drain the list.
    void collect_retired();

    // True when the pyramid built for frame N-1 exists with the same extent and a compatible
    // pose. A camera cut, resize, FOV/near change or a missing first frame returns false.
    [[nodiscard]] bool ready_for_cull(u64 frame_index, u32 width, u32 height,
                                      const StrataHzbViewStamp& current) const;

private:
    using BufferRing = std::array<std::unique_ptr<rhi::Buffer>, kStrataHzbMaxFrameSlots>;
    using SetRing = std::array<std::unique_ptr<rhi::DescriptorSet>, kStrataHzbMaxFrameSlots>;

    struct Slot {
        bool built = false;
        u32 width = 0;
        u32 height = 0;
        StrataHzbViewStamp stamp;
    };

    struct RetiredSlots {
        u64 after_frame = 0;
        BufferRing buffers;
        SetRing sets;
        BufferRing masks;
    };

    // Allocates a complete new generation into temporaries, then commits it and retires the old
    // one. Returns false without changing the current generation when allocation fails.
    [[nodiscard]] bool allocate_slots(u32 width, u32 height);
    void retire_current_slots();

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::Sampler> sampler_;
    BufferRing buffers_;
    SetRing sets_;
    // One mask buffer per slot: the host writes it every frame and the build reads it, so sharing one
    // buffer across frames in flight would race with a submission still in progress.
    BufferRing masks_;
    std::array<u32, kStrataHzbMaxFrameSlots> dynamic_rects_{};
    std::vector<u32> mask_staging_;
    std::array<Slot, kStrataHzbMaxFrameSlots> slots_;
    std::vector<RetiredSlots> retired_;
    StrataHzbBuildOptions options_{};
    u32 slot_count_ = 2;
    u32 max_width_ = 0;
    u32 max_height_ = 0;
    u32 levels_ = 0;
    u64 capacity_texels_ = 0;
    u64 generation_ = 0;
    // Last frame that recorded into the current generation; ~0 means never used.
    u64 last_recorded_frame_ = ~0ull;
};

} // namespace whale::renderer::strata
