// Morph-affected material fallback state machine,

// Exercises the standalone state machine with a minimal
// two-section mesh: section 0's material declares morph usage, section 1's does
// not. The draw-path opt-in seam in MosaicDraw.cpp is intentionally not
// exercised here (bucket_index is file-local); these cases pin the state
// machine contract that seam consults.

#include "test_framework.h"
#include "whale/visage/Morph.h"

#include <span>
#include <string>
#include <vector>

using namespace whale;

namespace {

constexpr const char* kSection0Material = "mat_skin";  // morph-usable
constexpr const char* kSection1Material = "mat_rigid"; // no morph usage
constexpr const char* kDefaultMaterial = "mat_default";

// Two-section mesh over four vertices:
// section 0: vertices [0,2) -> mat_skin (morph-usable)
// section 1: vertices [2,4) -> mat_rigid (no morph usage)
anim::MorphSet make_morphs() {
    anim::MorphSet morphs;
    morphs.vertex_count = 4;

    anim::MorphTarget section0;
    section0.name = "section0_morph";
    section0.name_hash = anim::hash_name(section0.name);
    section0.vertex_offset = 0;
    section0.deltas.assign(2, anim::MorphDelta{});

    anim::MorphTarget section1;
    section1.name = "section1_morph";
    section1.name_hash = anim::hash_name(section1.name);
    section1.vertex_offset = 2;
    section1.deltas.assign(2, anim::MorphDelta{});

    morphs.targets.push_back(std::move(section0));
    morphs.targets.push_back(std::move(section1));
    return morphs;
}

anim::MorphMaterialSection make_section(u32 offset, u32 count, std::string material, u32 slot) {
    anim::MorphMaterialSection section;
    section.range = {offset, count};
    section.material = std::move(material);
    section.material_slot = slot;
    return section;
}

std::vector<anim::MorphMaterialSection> make_sections() {
    return {make_section(0, 2, kSection0Material, 0), make_section(2, 2, kSection1Material, 1)};
}

struct Probe {
    u32 calls = 0;
};

bool morph_usage_probe(std::string_view material, void* context) {
    Probe* probe = static_cast<Probe*>(context);
    ++probe->calls;
    return material == kSection0Material;
}

anim::MorphMaterialFallback make_state(Probe& probe) {
    anim::MorphMaterialFallback state;
    state.configure(anim::MorphMaterialFallbackConfig{kDefaultMaterial}, &morph_usage_probe, &probe);
    return state;
}

} // namespace

TEST_CASE(morph_reaches_submesh_range_overlap) {
    const anim::MorphSet morphs = make_morphs();
    CHECK(anim::morph_reaches_submesh(morphs.targets[0], {0, 2}));
    CHECK(anim::morph_reaches_submesh(morphs.targets[0], {1, 2})); // partial overlap
    CHECK(!anim::morph_reaches_submesh(morphs.targets[0], {2, 2})); // disjoint
    CHECK(!anim::morph_reaches_submesh(morphs.targets[0], {0, 0})); // empty submesh
    CHECK(anim::morph_reaches_submesh(morphs.targets[1], {2, 2}));
    CHECK(!anim::morph_reaches_submesh(morphs.targets[1], {0, 2}));
}

TEST_CASE(morph_material_fallback_section0_morph_keeps_authored_materials) {
    const anim::MorphSet morphs = make_morphs();
    const std::vector<anim::MorphMaterialSection> sections = make_sections();
    Probe probe;
    anim::MorphMaterialFallback state = make_state(probe);

    const u32 active[] = {0}; // morph reaches section 0 only
    state.begin_update(active, morphs, sections);

    CHECK(state.resolve(kSection0Material) == kSection0Material);
    CHECK(state.resolve(kSection1Material) == kSection1Material); // not reached -> untouched
    CHECK(probe.calls == 1);                                      // only the reached material checked
    CHECK(state.stats().checked_materials == 1);
    CHECK(state.stats().fallback_materials == 0);
}

TEST_CASE(morph_material_fallback_section1_morph_falls_back_to_default) {
    const anim::MorphSet morphs = make_morphs();
    const std::vector<anim::MorphMaterialSection> sections = make_sections();
    Probe probe;
    anim::MorphMaterialFallback state = make_state(probe);

    const u32 active[] = {1}; // morph reaches section 1 (no morph usage)
    state.begin_update(active, morphs, sections);

    CHECK(state.resolve(kSection0Material) == kSection0Material); // not reached
    CHECK(state.resolve(kSection1Material) == kDefaultMaterial);
    CHECK(probe.calls == 1);
    CHECK(state.stats().checked_materials == 1);
    CHECK(state.stats().fallback_materials == 1);
}

TEST_CASE(morph_material_fallback_remapped_section_falls_back) {
    const anim::MorphSet morphs = make_morphs();
 // the reference LODMaterialMap-style indirection: a section's authored material comes
 // from a slot table, so the slot index is not the material index. Section 1
 // draws slot 2 -> mat_rigid even though slot 1 is unused.
    const char* slot_materials[] = {kSection0Material, "unused_slot", kSection1Material};
    const std::vector<anim::MorphMaterialSection> sections = {
        make_section(0, 2, slot_materials[0], 0), make_section(2, 2, slot_materials[2], 2)};
    Probe probe;
    anim::MorphMaterialFallback state = make_state(probe);

    const u32 active[] = {1};
    state.begin_update(active, morphs, sections);

    CHECK(state.resolve(kSection1Material) == kDefaultMaterial);
    CHECK(state.resolve(kSection0Material) == kSection0Material);
    CHECK(probe.calls == 1);
    CHECK(state.stats().fallback_materials == 1);
}

TEST_CASE(morph_material_fallback_no_recheck_after_all_checked) {
    const anim::MorphSet morphs = make_morphs();
    const std::vector<anim::MorphMaterialSection> sections = make_sections();
    Probe probe;
    anim::MorphMaterialFallback state = make_state(probe);

    const u32 active[] = {0, 1}; // reaches both sections
    state.begin_update(active, morphs, sections);
    state.update(); // checks both pending materials
    CHECK(probe.calls == 2);
    CHECK(state.stats().checked_materials == 2);
    CHECK(state.stats().fallback_materials == 1); // section 1 only
    CHECK(state.complete());

 // Later frame with the same active morphs: every reached material is already
 // decided, so begin_update queues nothing and update() returns immediately.
    state.begin_update(active, morphs, sections);
    CHECK(state.stats().pending_sections == 0);
    CHECK(state.complete());
    state.update();
    CHECK(probe.calls == 2); // no re-check
    CHECK(state.resolve(kSection0Material) == kSection0Material);
    CHECK(state.resolve(kSection1Material) == kDefaultMaterial);
    CHECK(probe.calls == 2);
}

TEST_CASE(morph_material_fallback_no_active_morphs_does_no_work) {
    const anim::MorphSet morphs = make_morphs();
    const std::vector<anim::MorphMaterialSection> sections = make_sections();
    Probe probe;
    anim::MorphMaterialFallback state = make_state(probe);

    state.begin_update(std::span<const u32>{}, morphs, sections);
    CHECK(state.complete());
    CHECK(state.stats().pending_sections == 0);
    CHECK(state.resolve(kSection0Material) == kSection0Material);
    CHECK(state.resolve(kSection1Material) == kSection1Material);
    CHECK(probe.calls == 0);
    CHECK(state.stats().checked_materials == 0);
    CHECK(state.stats().fallback_materials == 0);
}
