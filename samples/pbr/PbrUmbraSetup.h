#pragma once

// The paged shadow atlas setup, out of `main.cpp`.
//
// Two producers share one depth array on purpose: the Umbra cascade pages and the Lux local-light pages
// (one page per spot, six per point). Sharing the array is what keeps the frame inside one
// attachment-array limit; two arrays would each have to fit on their own and the lighting pass would
// need two bindings for the same thing.
//
// Everything here can refuse: the device may not support a depth page array, the atlas may fail to
// allocate, the receiver layout may fail. Each refusal turns its own path off and leaves the other
// alone - `--umbra` falling back to CSM must not take the local-light pages with it, and the reverse.

#include "PbrOptions.h"

#include "whale/rhi/Device.h"
#include "lux/LocalShadowAtlas.h"
#include "umbra/PagedShadowMap.h"

#include <memory>

namespace whale::pbr_sample {

// One frame slot's receiver resources: the params buffer, the page table and the set that binds both
// plus the shared atlas. A struct instead of three members on the sample's frame, so creation,
// binding and teardown of the trio cannot drift apart.
struct UmbraReceiverSlot {
    std::unique_ptr<rhi::Buffer> params;
    std::unique_ptr<rhi::Buffer> page_table;
    std::unique_ptr<rhi::DescriptorSet> set;
};

struct UmbraSetup {
    renderer::umbra::UmbraConfig umbra_config;
    renderer::lux::LocalShadowConfig local_shadow_config;

    // Why the atlas is off, for the fallback log. Points at a string literal or a member buffer.
    const char* umbra_reason = "";
    bool umbra_active = false;

    bool lux_shadows_requested = false;
    // Requested pool size, reduced to 0 when it cannot be satisfied.
    u32 local_shadow_pages = 0;
    bool lux_shadows_active = false;

    // The shared depth array plus its two consumers. `need_page_atlas` is kept because a caller that
    // wants to size something from the atlas asks whether it was going to exist, not whether it did.
    bool need_page_atlas = false;
    std::unique_ptr<rhi::Texture> atlas;
    renderer::umbra::PagedShadowMap paged_shadow;
    renderer::lux::LocalShadowAtlas local_shadow_atlas;
    std::unique_ptr<rhi::DescriptorSetLayout> receiver_layout;

    void build(rhi::Device& device, const Options& options, bool lux_enabled);
};

// Creates `slot`'s buffers and set and binds the atlas plus both shadow samplers. The cloud-shadow
// bindings stay with the caller: they belong to the cloud-shadow module, not to the atlas.
[[nodiscard]] bool create_umbra_receiver_slot(rhi::Device& device, const UmbraSetup& setup,
                                              UmbraReceiverSlot& slot, rhi::Sampler& shadow_sampler,
                                              rhi::Sampler& raw_shadow_sampler);

} // namespace whale::pbr_sample
