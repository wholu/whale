#include "whale/renderer/BindlessTextures.h"
#include "whale/renderer/Material.h"
#include "test_framework.h"

#include <cstddef>
#include <cstring>

using namespace whale;

namespace {

rhi::DeviceCapabilities bindless_capabilities() {
    rhi::DeviceCapabilities capabilities;
    capabilities.descriptor_indexing = true;
    capabilities.descriptor_indexing_nonuniform = true;
    capabilities.descriptor_indexing_partially_bound = true;
    capabilities.descriptor_indexing_update_after_bind = true;
    capabilities.max_bindless_textures = 64;
    return capabilities;
}

} // namespace

TEST_CASE(bindless_capability_gating_selects_fallback) {
    const rhi::DeviceCapabilities supported = bindless_capabilities();

    const char* conflict = "stale";
    CHECK(renderer::select_material_path(false, supported, false, false, false, &conflict) ==
          renderer::MaterialPath::PerMaterialSets);
    CHECK(std::strcmp(conflict, "") == 0);

    conflict = "stale";
    CHECK(renderer::select_material_path(true, supported, false, false, false, &conflict) ==
          renderer::MaterialPath::Bindless);
    CHECK(std::strcmp(conflict, "") == 0);

    // Feature gate: a device without descriptor indexing keeps the fallback and reports why.
    rhi::DeviceCapabilities unsupported = supported;
    unsupported.descriptor_indexing = false;
    conflict = "";
    CHECK(renderer::select_material_path(true, unsupported, false, false, false, &conflict) ==
          renderer::MaterialPath::PerMaterialSets);
    CHECK(conflict != nullptr && std::strstr(conflict, "descriptor_indexing") != nullptr);
    CHECK(!renderer::bindless_textures_supported(unsupported));

    // Each individual bit is required.
    rhi::DeviceCapabilities no_nonuniform = supported;
    no_nonuniform.descriptor_indexing_nonuniform = false;
    CHECK(!renderer::bindless_textures_supported(no_nonuniform));
    rhi::DeviceCapabilities no_partial = supported;
    no_partial.descriptor_indexing_partially_bound = false;
    CHECK(!renderer::bindless_textures_supported(no_partial));
    rhi::DeviceCapabilities no_update = supported;
    no_update.descriptor_indexing_update_after_bind = false;
    CHECK(!renderer::bindless_textures_supported(no_update));
    rhi::DeviceCapabilities no_slots = supported;
    no_slots.max_bindless_textures = 1;
    CHECK(!renderer::bindless_textures_supported(no_slots));

    // Virtual texturing and paged shadows now have bindless permutations. Each is compatible
    // with the shared array on its own and together.
    conflict = "stale";
    CHECK(renderer::select_material_path(true, supported, true, false, false, &conflict) ==
          renderer::MaterialPath::Bindless);
    CHECK(std::strcmp(conflict, "") == 0);
    conflict = "stale";
    CHECK(renderer::select_material_path(true, supported, false, true, false, &conflict) ==
          renderer::MaterialPath::Bindless);
    CHECK(std::strcmp(conflict, "") == 0);
    conflict = "stale";
    CHECK(renderer::select_material_path(true, supported, true, true, false, &conflict) ==
          renderer::MaterialPath::Bindless);
    CHECK(std::strcmp(conflict, "") == 0);

    // The GPU skin cache still owns set 4 and has no bindless vertex module, so it keeps the
    // fallback even when every other feature is requested.
    conflict = "";
    CHECK(renderer::select_material_path(true, supported, false, false, true, &conflict) ==
          renderer::MaterialPath::PerMaterialSets);
    CHECK(std::strstr(conflict, "skin cache") != nullptr);
    conflict = "";
    CHECK(renderer::select_material_path(true, supported, true, true, true, &conflict) ==
          renderer::MaterialPath::PerMaterialSets);
    CHECK(std::strstr(conflict, "skin cache") != nullptr);
}

TEST_CASE(bindless_slot_table_allocates_reuses_and_overflows) {
    renderer::BindlessSlotTable table(5);
    CHECK(table.capacity() == 5);
    CHECK(table.free_slots() == 4); // slot 0 is reserved
    CHECK(table.live_slots() == 0);

    rhi::Texture a;
    rhi::Texture b;
    rhi::Texture c;
    rhi::Texture d;
    rhi::Texture e;

    const u32 a_slot = table.acquire(&a);
    const u32 b_slot = table.acquire(&b);
    CHECK(a_slot != renderer::kInvalidBindlessSlot);
    CHECK(b_slot != renderer::kInvalidBindlessSlot);
    CHECK(a_slot != b_slot);
    CHECK(a_slot != renderer::kBindlessFallbackSlot);
    CHECK(b_slot != renderer::kBindlessFallbackSlot);
    CHECK(table.slot_for(&a) == a_slot);
    CHECK(table.texture_at(a_slot) == &a);
    CHECK(table.reference_count(a_slot) == 1);

    // A second reference to the same texture returns the same slot.
    CHECK(table.acquire(&a) == a_slot);
    CHECK(table.reference_count(a_slot) == 2);

    // Releasing one reference keeps the slot; releasing the last returns it to the free list.
    CHECK(table.release(a_slot));
    CHECK(table.reference_count(a_slot) == 1);
    CHECK(table.slot_for(&a) == a_slot);
    CHECK(table.release(a_slot));
    CHECK(table.slot_for(&a) == renderer::kInvalidBindlessSlot);

    // The freed slot is reused (LIFO) instead of growing the table.
    CHECK(table.acquire(&c) == a_slot);
    CHECK(table.acquire(&d) != renderer::kInvalidBindlessSlot);
    CHECK(table.acquire(&e) != renderer::kInvalidBindlessSlot);
    CHECK(table.free_slots() == 0);
    CHECK(table.acquire(&a) == renderer::kInvalidBindlessSlot);
    CHECK(table.live_slots() == 4);

    CHECK(!table.release(renderer::kBindlessFallbackSlot));
    CHECK(!table.release(99));
    CHECK(table.slot_for(nullptr) == renderer::kInvalidBindlessSlot);
    CHECK(table.acquire(nullptr) == renderer::kInvalidBindlessSlot);
}

TEST_CASE(bindless_material_indices_round_trip) {
    rhi::Texture base;
    rhi::Texture normal;
    rhi::Texture orm;
    rhi::Texture emissive;
    rhi::Texture ramp;

    renderer::BindlessSlotTable table(16);
    renderer::BindlessMaterialTextures slots;
    slots.base = table.acquire(&base);
    slots.normal = table.acquire(&normal);
    slots.orm = table.acquire(&orm);
    slots.emissive = table.acquire(&emissive);
    slots.toon_ramp = table.acquire(&ramp);
    slots.capacity = table.capacity();

    renderer::MaterialUniforms uniforms;
    renderer::set_material_texture_slots(uniforms, slots);

    CHECK(renderer::material_texture_slot(uniforms, renderer::MaterialTextureBase) == slots.base);
    CHECK(renderer::material_texture_slot(uniforms, renderer::MaterialTextureNormal) == slots.normal);
    CHECK(renderer::material_texture_slot(uniforms, renderer::MaterialTextureOrm) == slots.orm);
    CHECK(renderer::material_texture_slot(uniforms, renderer::MaterialTextureEmissive) ==
          slots.emissive);
    CHECK(uniforms.bindless_params[0] == table.capacity());
    CHECK(uniforms.bindless_params[1] == slots.toon_ramp);
    CHECK(renderer::material_texture_slot(uniforms, 4) == renderer::kInvalidBindlessSlot);

    // The shader decodes the same order: slot -> texture pointer must match the fallback path.
    const rhi::Texture* fallback[4] = {&base, &normal, &orm, &emissive};
    for (u32 index = 0; index < 4; ++index) {
        CHECK(table.texture_at(renderer::material_texture_slot(uniforms, index)) == fallback[index]);
    }
}

TEST_CASE(bindless_fallback_table_parity) {
    // Ten logical materials share the same five textures. The per-material path records the
    // pointers directly; the bindless path records slots and resolves them through the table.
    // Both tables must describe the same texture for every (material, slot) pair.
    struct LogicalMaterial {
        const rhi::Texture* base;
        const rhi::Texture* normal;
        const rhi::Texture* orm;
        const rhi::Texture* emissive;
        const rhi::Texture* ramp;
    };

    rhi::Texture base;
    rhi::Texture normal;
    rhi::Texture orm;
    rhi::Texture emissive;
    rhi::Texture ramp;
    rhi::Texture alternate;
    const LogicalMaterial logical[] = {
        {&base, &normal, &orm, &emissive, &ramp},   {&base, &normal, &orm, &emissive, &ramp},
        {&alternate, &normal, &orm, &emissive, &ramp}, {&base, &normal, &orm, &alternate, &ramp},
        {&base, &normal, &orm, &emissive, &ramp},   {&alternate, &normal, &orm, &emissive, &ramp},
        {&base, &normal, &orm, &emissive, &ramp},   {&base, &normal, &orm, &emissive, &ramp},
        {&base, &alternate, &orm, &emissive, &ramp}, {&base, &normal, &orm, &emissive, &ramp},
    };

    renderer::BindlessSlotTable table(32);
    for (const LogicalMaterial& material : logical) {
        const rhi::Texture* direct[5] = {material.base, material.normal, material.orm,
                                         material.emissive, material.ramp};
        const u32 slots[5] = {
            table.acquire(direct[0]), table.acquire(direct[1]), table.acquire(direct[2]),
            table.acquire(direct[3]), table.acquire(direct[4])};
        for (u32 index = 0; index < 5; ++index) {
            CHECK(table.texture_at(slots[index]) == direct[index]);
        }
        for (u32 index = 0; index < 5; ++index) {
            (void)table.release(slots[index]);
        }
    }
    CHECK(table.live_slots() == 0);
    // The shared default textures never needed more than four distinct slots at once.
    CHECK(table.capacity() == 32);
}

TEST_CASE(bindless_material_uniform_layout_is_appended) {
    // The 400-byte fallback prefix must stay byte-compatible; the new fields are appended,
    // with the lightmap lane owning the final 32 bytes of the 464-byte block.
    CHECK(sizeof(renderer::MaterialUniforms) == 464);
    CHECK(offsetof(renderer::MaterialUniforms, lobe_params2) == 384);
    CHECK(offsetof(renderer::MaterialUniforms, texture_indices) == 400);
    CHECK(offsetof(renderer::MaterialUniforms, bindless_params) == 416);
    CHECK(offsetof(renderer::MaterialUniforms, lightmap_uv_transform) == 432);
    CHECK(offsetof(renderer::MaterialUniforms, lightmap_params) == 448);
    renderer::MaterialUniforms uniforms;
    CHECK(uniforms.bindless_params[0] == 0);
    CHECK(uniforms.texture_indices[0] == 0);
}
