#pragma once

#include "whale/rhi/Device.h"

#include <memory>
#include <unordered_map>
#include <vector>

namespace whale::renderer {

inline constexpr u32 kInvalidBindlessSlot = 0xFFFFFFFFu;
// Reserved slot 0 of every bindless texture array. The shader clamps invalid indices here.
inline constexpr u32 kBindlessFallbackSlot = 0;

// CPU-only slot allocator for a bindless texture array. The table is pure data so the allocation,
// reuse and overflow rules can be tested without a device. Slot 0 is reserved for the fallback
// texture that the shader clamps invalid indices to; acquire() never returns it.
class BindlessSlotTable {
public:
    static constexpr u32 kFallbackSlot = kBindlessFallbackSlot;

    BindlessSlotTable() = default;
    explicit BindlessSlotTable(u32 capacity);

    void reset(u32 capacity);

    [[nodiscard]] u32 capacity() const { return static_cast<u32>(slots_.size()); }
    // Referenced slots excluding the reserved fallback slot.
    [[nodiscard]] u32 live_slots() const;
    [[nodiscard]] u32 free_slots() const { return static_cast<u32>(free_.size()); }

    // Returns the slot for `texture`, allocating one on first use and incrementing the reference
    // count otherwise. Returns kInvalidBindlessSlot when the table is full or the texture is null.
    [[nodiscard]] u32 acquire(const rhi::Texture* texture);
    // Drops one reference. The slot returns to the free list when the count reaches zero.
    bool release(u32 slot);

    [[nodiscard]] u32 slot_for(const rhi::Texture* texture) const;
    [[nodiscard]] const rhi::Texture* texture_at(u32 slot) const;
    [[nodiscard]] u32 reference_count(u32 slot) const;

private:
    struct Entry {
        const rhi::Texture* texture = nullptr;
        u32 references = 0;
    };

    std::vector<Entry> slots_;
    std::vector<u32> free_;
    std::unordered_map<const rhi::Texture*, u32> by_texture_;
};

// Per-material indices written into MaterialUniforms. `capacity` is the live array size so the
// shader can clamp a stale or corrupt index to the reserved fallback slot.
struct BindlessMaterialTextures {
    u32 base = kBindlessFallbackSlot;
    u32 normal = kBindlessFallbackSlot;
    u32 orm = kBindlessFallbackSlot;
    u32 emissive = kBindlessFallbackSlot;
    u32 toon_ramp = kBindlessFallbackSlot;
    u32 capacity = 0;

    [[nodiscard]] bool valid() const { return capacity > 0; }
};

// Owns the one large sampled-image array and its long-lived descriptor set. Material instances
// acquire four (or five, with a toon ramp) slots and write the indices into their own UBO; no
// per-material sampled-image descriptors are created on this path. The table must outlive every
// Material created from it, and destroy() must run before the owning device is destroyed.
class BindlessTextureTable {
public:
    BindlessTextureTable() = default;
    ~BindlessTextureTable();

    BindlessTextureTable(const BindlessTextureTable&) = delete;
    BindlessTextureTable& operator=(const BindlessTextureTable&) = delete;

    // `capacity` must be within DeviceCapabilities::max_bindless_textures. `fallback` is written
    // to slot 0 and must be a valid sampled texture (a 1x1 white texel is the usual choice).
    [[nodiscard]] bool create(rhi::Device& device, u32 capacity, const rhi::Texture& fallback,
                              const rhi::Sampler& sampler);
    void destroy();

    [[nodiscard]] bool valid() const { return set_ != nullptr && layout_ != nullptr; }

    // Acquires one slot per unique texture. Returns an invalid `BindlessMaterialTextures` when a
    // new texture does not fit; already-acquired references from this call are rolled back.
    [[nodiscard]] BindlessMaterialTextures acquire(const rhi::Texture& base,
                                                   const rhi::Texture& normal,
                                                   const rhi::Texture& orm,
                                                   const rhi::Texture& emissive,
                                                   const rhi::Texture* toon_ramp);
    void release(const BindlessMaterialTextures& indices);

    [[nodiscard]] const rhi::DescriptorSetLayout& layout() const;
    [[nodiscard]] const rhi::DescriptorSet& descriptor_set() const;
    [[nodiscard]] u32 capacity() const { return slots_.capacity(); }
    [[nodiscard]] u32 used_slots() const { return slots_.live_slots(); }
    [[nodiscard]] u32 bound_slots() const { return bound_slots_; }
    // Number of individual descriptor array writes performed. Used by the sample to report the
    // descriptor churn the bindless path actually removes.
    [[nodiscard]] u32 descriptor_writes() const { return descriptor_writes_; }

private:
    bool write_slot(u32 slot, const rhi::Texture& texture);
    [[nodiscard]] BindlessMaterialTextures fallback_indices() const;

    rhi::Device* device_ = nullptr;
    const rhi::Sampler* sampler_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::DescriptorSet> set_;
    BindlessSlotTable slots_;
    u32 bound_slots_ = 0;
    u32 descriptor_writes_ = 0;
};

// Whether the device can host the bindless material path at all.
[[nodiscard]] bool bindless_textures_supported(const rhi::DeviceCapabilities& capabilities);

enum class MaterialPath : u8 {
    PerMaterialSets = 0,
    Bindless = 1,
};

// Resolves an opt-in request against the device and cross-feature constraints. Virtual texturing
// and paged shadows have bindless permutations; the GPU skin cache does not. `conflict` is set
// to a short human-readable reason when the request falls back; it stays empty on success.
[[nodiscard]] MaterialPath select_material_path(bool requested,
                                                const rhi::DeviceCapabilities& capabilities,
                                                bool virtual_texturing, bool paged_shadows,
                                                bool gpu_skin, const char** conflict);

} // namespace whale::renderer
