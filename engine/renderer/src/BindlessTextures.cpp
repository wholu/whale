#include "whale/renderer/BindlessTextures.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <span>

namespace whale::renderer {

BindlessSlotTable::BindlessSlotTable(u32 capacity) {
    reset(capacity);
}

void BindlessSlotTable::reset(u32 capacity) {
    slots_.assign(capacity, Entry{});
    free_.clear();
    by_texture_.clear();
    if (capacity <= 1) {
        return;
    }
    free_.reserve(capacity - 1);
    for (u32 slot = capacity - 1; slot >= kFallbackSlot + 1; --slot) {
        free_.push_back(slot);
    }
}

u32 BindlessSlotTable::live_slots() const {
    u32 live = 0;
    for (usize index = kFallbackSlot + 1; index < slots_.size(); ++index) {
        if (slots_[index].references > 0) {
            ++live;
        }
    }
    return live;
}

u32 BindlessSlotTable::acquire(const rhi::Texture* texture) {
    if (texture == nullptr || slots_.size() <= 1) {
        return kInvalidBindlessSlot;
    }
    const auto existing = by_texture_.find(texture);
    if (existing != by_texture_.end()) {
        ++slots_[existing->second].references;
        return existing->second;
    }
    if (free_.empty()) {
        return kInvalidBindlessSlot;
    }
    const u32 slot = free_.back();
    free_.pop_back();
    slots_[slot].texture = texture;
    slots_[slot].references = 1;
    by_texture_.emplace(texture, slot);
    return slot;
}

bool BindlessSlotTable::release(u32 slot) {
    if (slot <= kFallbackSlot || slot >= slots_.size()) {
        return false;
    }
    Entry& entry = slots_[slot];
    if (entry.references == 0) {
        return false;
    }
    --entry.references;
    if (entry.references != 0) {
        return true;
    }
    by_texture_.erase(entry.texture);
    entry.texture = nullptr;
    free_.push_back(slot);
    return true;
}

u32 BindlessSlotTable::slot_for(const rhi::Texture* texture) const {
    if (texture == nullptr) {
        return kInvalidBindlessSlot;
    }
    const auto found = by_texture_.find(texture);
    return found != by_texture_.end() ? found->second : kInvalidBindlessSlot;
}

const rhi::Texture* BindlessSlotTable::texture_at(u32 slot) const {
    if (slot >= slots_.size()) {
        return nullptr;
    }
    return slots_[slot].texture;
}

u32 BindlessSlotTable::reference_count(u32 slot) const {
    if (slot >= slots_.size()) {
        return 0;
    }
    return slots_[slot].references;
}

BindlessTextureTable::~BindlessTextureTable() {
    destroy();
}

bool BindlessTextureTable::create(rhi::Device& device, u32 capacity,
                                  const rhi::Texture& fallback, const rhi::Sampler& sampler) {
    destroy();
    if (!bindless_textures_supported(device.capabilities())) {
        WHALE_LOG_WARN("bindless", "descriptor indexing is unavailable");
        return false;
    }
    if (capacity < 2) {
        WHALE_LOG_ERROR("bindless", "capacity {} cannot hold the fallback plus one texture", capacity);
        return false;
    }
    // Leave room for the reserved fallback slot: the shader array size includes it.
    const u32 limit = device.capabilities().max_bindless_textures;
    capacity = std::min(capacity, limit);
    if (capacity < 2) {
        WHALE_LOG_ERROR("bindless", "device limit {} is too small for a texture array", limit);
        return false;
    }

    const rhi::DescriptorBinding binding{0, rhi::DescriptorType::CombinedImageSampler,
                                         rhi::ShaderStage::Fragment | rhi::ShaderStage::Compute,
                                         capacity, true, true};
    layout_ = device.create_descriptor_set_layout(
        std::span<const rhi::DescriptorBinding>(&binding, 1));
    if (!layout_) {
        WHALE_LOG_ERROR("bindless", "failed to create the texture array layout");
        return false;
    }
    set_ = device.create_descriptor_set(*layout_);
    if (!set_) {
        WHALE_LOG_ERROR("bindless", "failed to allocate the texture array descriptor set");
        destroy();
        return false;
    }

    device_ = &device;
    sampler_ = &sampler;
    slots_.reset(capacity);
    if (!write_slot(BindlessSlotTable::kFallbackSlot, fallback)) {
        destroy();
        return false;
    }
    return true;
}

void BindlessTextureTable::destroy() {
    set_.reset();
    layout_.reset();
    slots_.reset(0);
    device_ = nullptr;
    sampler_ = nullptr;
    bound_slots_ = 0;
    descriptor_writes_ = 0;
}

bool BindlessTextureTable::write_slot(u32 slot, const rhi::Texture& texture) {
    if (set_ == nullptr || sampler_ == nullptr) {
        return false;
    }
    const rhi::SampledImageBinding entry{&texture, sampler_};
    set_->write_combined_image_sampler_array(
        0, slot, std::span<const rhi::SampledImageBinding>(&entry, 1));
    ++descriptor_writes_;
    bound_slots_ = slots_.live_slots() + 1u;
    return true;
}

BindlessMaterialTextures BindlessTextureTable::fallback_indices() const {
    BindlessMaterialTextures result;
    result.capacity = slots_.capacity();
    return result;
}

BindlessMaterialTextures BindlessTextureTable::acquire(const rhi::Texture& base,
                                                       const rhi::Texture& normal,
                                                       const rhi::Texture& orm,
                                                       const rhi::Texture& emissive,
                                                       const rhi::Texture* toon_ramp) {
    if (!valid()) {
        return {};
    }
    const rhi::Texture* textures[5] = {&base, &normal, &orm, &emissive,
                                       toon_ramp != nullptr ? toon_ramp : &base};
    u32 slots[5] = {kInvalidBindlessSlot, kInvalidBindlessSlot, kInvalidBindlessSlot,
                    kInvalidBindlessSlot, kInvalidBindlessSlot};
    usize acquired = 0;
    for (usize index = 0; index < 5; ++index) {
        const u32 slot = slots_.acquire(textures[index]);
        if (slot == kInvalidBindlessSlot) {
            // Roll back every reference taken by this call.
            for (usize undo = acquired; undo > 0; --undo) {
                slots_.release(slots[undo - 1]);
            }
            WHALE_LOG_WARN("bindless",
                         "texture array is full ({} slots); material uses the fallback texture",
                         slots_.capacity());
            return fallback_indices();
        }
        slots[index] = slot;
        ++acquired;
        if (slots_.texture_at(slot) == textures[index] &&
            slots_.reference_count(slot) == 1) {
            // First reference: bind the descriptor slot once.
            (void)write_slot(slot, *textures[index]);
        }
    }

    BindlessMaterialTextures result;
    result.base = slots[0];
    result.normal = slots[1];
    result.orm = slots[2];
    result.emissive = slots[3];
    result.toon_ramp = slots[4];
    result.capacity = slots_.capacity();
    return result;
}

void BindlessTextureTable::release(const BindlessMaterialTextures& indices) {
    if (!indices.valid()) {
        return;
    }
    slots_.release(indices.base);
    slots_.release(indices.normal);
    slots_.release(indices.orm);
    slots_.release(indices.emissive);
    slots_.release(indices.toon_ramp);
    bound_slots_ = slots_.live_slots() + 1u;
}

const rhi::DescriptorSetLayout& BindlessTextureTable::layout() const {
    WHALE_ASSERT(layout_ != nullptr, "Bindless texture table is not valid");
    return *layout_;
}

const rhi::DescriptorSet& BindlessTextureTable::descriptor_set() const {
    WHALE_ASSERT(set_ != nullptr, "Bindless texture table is not valid");
    return *set_;
}

bool bindless_textures_supported(const rhi::DeviceCapabilities& capabilities) {
    return capabilities.descriptor_indexing && capabilities.descriptor_indexing_nonuniform &&
           capabilities.descriptor_indexing_partially_bound &&
           capabilities.descriptor_indexing_update_after_bind &&
           capabilities.max_bindless_textures >= 2;
}

MaterialPath select_material_path(bool requested, const rhi::DeviceCapabilities& capabilities,
                                  bool virtual_texturing, bool paged_shadows, bool gpu_skin,
                                  const char** conflict) {
    if (conflict != nullptr) {
        *conflict = "";
    }
    if (!requested) {
        return MaterialPath::PerMaterialSets;
    }
    if (!bindless_textures_supported(capabilities)) {
        if (conflict != nullptr) {
            *conflict = "VK_EXT_descriptor_indexing features are unavailable";
        }
        return MaterialPath::PerMaterialSets;
    }
    // Virtual texturing and paged shadows have dedicated bindless permutations: VTEX owns
    // set 4 and keeps normal/ORM/emissive in the array, UMBRA replaces set 3. Neither
    // conflicts with the shared material array. The GPU skin cache is the one remaining
    // conflict because the cache read path also owns set 4 and has no bindless vertex module.
    (void)virtual_texturing;
    (void)paged_shadows;
    if (gpu_skin) {
        if (conflict != nullptr) {
            *conflict = "the GPU skin cache owns an extra forward set";
        }
        return MaterialPath::PerMaterialSets;
    }
    return MaterialPath::Bindless;
}

} // namespace whale::renderer
