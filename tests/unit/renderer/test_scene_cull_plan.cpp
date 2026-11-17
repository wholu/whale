// test_scene_cull_plan.cpp - `--scene-cull` batching rule, without a device.
//
// The plan decides which draw items join an indirect batch. Getting it wrong is not a slowdown: an item
// batched into the wrong group is drawn with another material's base colour, another pipeline's
// permutation, or another mesh's vertices. These gates pin the three keys (pipeline, side, material), the
// eligibility rules, and the "a batch of one is not a batch" rule that keeps the flag from being slower
// than the code it replaces.

#include "PbrSceneCull.h"
#include "test_framework.h"

#include <vector>

using namespace whale;
using namespace whale::pbr_sample;
namespace cull = whale::renderer::cull;

namespace {

DrawItem make_item(renderer::Mesh* mesh, renderer::Material* material) {
    DrawItem item;
    item.mesh = mesh;
    item.material = material;
    item.bounds = AABB{{-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}};
    return item;
}

} // namespace

TEST_CASE(scene_cull_mip_views_match_the_pyramid_layout) {
    // The shader walks a fixed array of six mip views over one flat vec2-per-texel buffer. The views
    // must match what the builder wrote (half or full mip 0, levels halving, offsets back to back) or
    // the occlusion test reads the wrong level at the wrong place.
    {
        const std::vector<cull::SceneCullMip> mips = cull::scene_cull_mip_views(256u, 144u, false);
        REQUIRE(mips.size() == 6u);
        CHECK(mips[0].width == 256u);
        CHECK(mips[0].height == 144u);
        CHECK(mips[0].offset == 0u);
        CHECK(mips[1].width == 128u);
        CHECK(mips[1].height == 72u);
        CHECK(mips[1].offset == 256u * 144u);
        CHECK(mips[2].offset == mips[1].offset + 128u * 72u);
        // Floor at one texel per axis, and the chain stops at the shader's array size.
        CHECK(mips.back().width >= 1u);
        CHECK(mips.back().height >= 1u);
    }
    {
        // Half mip 0: a quarter of the texels, same level count rules.
        const std::vector<cull::SceneCullMip> mips = cull::scene_cull_mip_views(256u, 144u, true);
        REQUIRE(mips.size() == 6u);
        CHECK(mips[0].width == 128u);
        CHECK(mips[0].height == 72u);
        CHECK(mips[1].width == 64u);
        CHECK(mips[1].offset == 128u * 72u);
    }
    {
        // Odd and degenerate extents still produce single-texel levels instead of a zero-width one.
        const std::vector<cull::SceneCullMip> odd = cull::scene_cull_mip_views(15u, 9u, false);
        REQUIRE(!odd.empty());
        CHECK(odd[0].width == 15u);
        CHECK(odd[0].height == 9u);
        for (usize level = 1; level < odd.size(); ++level) {
            CHECK(odd[level].width >= 1u);
            CHECK(odd[level].height >= 1u);
            CHECK(odd[level].offset == odd[level - 1].offset +
                                          odd[level - 1].width * odd[level - 1].height);
        }
        CHECK(cull::scene_cull_mip_views(0u, 0u, false).empty());
    }
}

TEST_CASE(scene_cull_plan_batches_items_of_one_material) {
    renderer::Mesh mesh;
    renderer::Material material;
    std::vector<DrawItem> items;
    for (u32 index = 0; index < 3u; ++index) {
        items.push_back(make_item(&mesh, &material));
        items.back().model = Mat4::identity();
    }
    const std::vector<const renderer::Mesh*> meshes = {&mesh};
    const std::vector<SceneCullBatchPlan> plan = scene_cull_plan(items, meshes);
    REQUIRE(plan.size() == 1u);
    CHECK(plan[0].items.size() == 3u);
    CHECK(plan[0].items[0] == 0u);
    CHECK(plan[0].items[2] == 2u);
}

TEST_CASE(scene_cull_plan_batches_across_materials) {
    // The batch vertex stage reads each item's material row from the per-item table, so items with
    // different materials share one indirect call as long as the pipeline matches. This is the whole
    // point of the table: grouping by material made the path inert on any scene with unique materials.
    renderer::Mesh mesh;
    renderer::Material first;
    renderer::Material second;
    std::vector<DrawItem> items = {make_item(&mesh, &first), make_item(&mesh, &first),
                                   make_item(&mesh, &second), make_item(&mesh, &second)};
    const std::vector<const renderer::Mesh*> meshes = {&mesh};
    const std::vector<SceneCullBatchPlan> plan = scene_cull_plan(items, meshes);
    REQUIRE(plan.size() == 1u);
    CHECK(plan[0].items.size() == 4u);
}

TEST_CASE(scene_cull_plan_excludes_materials_the_row_cannot_describe) {
    // A batch row carries base colour, emissive, PBR params, uv tiling, texture slots, flags and the
    // cutout threshold. Toon, lobe, face and layered materials read more than that, so they must keep
    // the per-item path instead of being shaded with zeros.
    CHECK(scene_cull_material_batchable(0u));
    CHECK(scene_cull_material_batchable(renderer::MaterialFlagNormalMap |
                                        renderer::MaterialFlagEmissive |
                                        renderer::MaterialFlagOcclusion));
    CHECK(!scene_cull_material_batchable(renderer::MaterialFlagToon));
    CHECK(!scene_cull_material_batchable(renderer::MaterialFlagToonPbrSpecular));
    CHECK(!scene_cull_material_batchable(renderer::MaterialFlagClearcoat));
    CHECK(!scene_cull_material_batchable(renderer::MaterialFlagSheen));
    CHECK(!scene_cull_material_batchable(renderer::MaterialFlagAnisotropy));
    CHECK(!scene_cull_material_batchable(renderer::MaterialFlagTransmission));
    CHECK(!scene_cull_material_batchable(renderer::MaterialFlagSkin));
    CHECK(!scene_cull_material_batchable(renderer::MaterialFlagEye));
    CHECK(!scene_cull_material_batchable(renderer::MaterialFlagHair));
    CHECK(!scene_cull_material_batchable(renderer::MaterialFlagLayeredCoverageMask));
}

TEST_CASE(scene_cull_plan_splits_per_side) {
    renderer::Mesh mesh;
    renderer::Material material;
    std::vector<DrawItem> items = {make_item(&mesh, &material), make_item(&mesh, &material)};
    items[1].double_sided = true;
    const std::vector<const renderer::Mesh*> meshes = {&mesh};
    // Two one-item groups, so nothing is batched at all: the raster state differs.
    const std::vector<SceneCullBatchPlan> plan = scene_cull_plan(items, meshes);
    CHECK(plan.empty());
}

TEST_CASE(scene_cull_plan_drops_single_item_batches) {
    renderer::Mesh mesh;
    renderer::Material material;
    const std::vector<DrawItem> items = {make_item(&mesh, &material)};
    const std::vector<const renderer::Mesh*> meshes = {&mesh};
    CHECK(scene_cull_plan(items, meshes).empty());
}

TEST_CASE(scene_cull_plan_excludes_items_with_their_own_descriptor_state) {
    // Alpha-masked, skinned, skin-cache, virtual-textured and Strata items each bind something per draw,
    // which an indirect batch cannot vary. They must keep the per-item path - silently batching one would
    // draw it with someone else's texture set.
    renderer::Mesh mesh;
    renderer::Material material;
    std::vector<DrawItem> items;
    for (u32 index = 0; index < 6u; ++index) {
        items.push_back(make_item(&mesh, &material));
    }
    items[0].alpha_mask = true;
    items[1].skinned = true;
    items[3].vtex = reinterpret_cast<renderer::VirtualTexture*>(0x1);
    items[4].strata = reinterpret_cast<renderer::strata::StrataCuller*>(0x1);
    items[5].skin_cache = reinterpret_cast<renderer::GpuSkinCache*>(0x1);
    const std::vector<const renderer::Mesh*> meshes = {&mesh};
    const std::vector<SceneCullBatchPlan> plan = scene_cull_plan(items, meshes);
    // Only item 2 is eligible, so nothing survives the two-item rule.
    CHECK(plan.empty());
}

TEST_CASE(scene_cull_plan_excludes_meshes_outside_the_arena) {
    renderer::Mesh arena_mesh;
    renderer::Mesh other_mesh;
    renderer::Material material;
    std::vector<DrawItem> items = {make_item(&arena_mesh, &material), make_item(&arena_mesh, &material),
                                   make_item(&other_mesh, &material)};
    const std::vector<const renderer::Mesh*> meshes = {&arena_mesh};
    const std::vector<SceneCullBatchPlan> plan = scene_cull_plan(items, meshes);
    REQUIRE(plan.size() == 1u);
    CHECK(plan[0].items.size() == 2u);
    // The unrecorded mesh keeps the per-item path instead of reading the arena at a bogus offset.
    for (u32 item_index : plan[0].items) {
        CHECK(item_index != 2u);
    }
}

TEST_CASE(scene_cull_plan_is_ordered_by_first_appearance) {
    // Group order and item order both come from the draw list, so the argument buffer is deterministic:
    // the same scene always produces the same rows in the same slots.
    renderer::Mesh mesh;
    renderer::Material material;
    std::vector<DrawItem> items = {make_item(&mesh, &material), make_item(&mesh, &material),
                                   make_item(&mesh, &material), make_item(&mesh, &material)};
    items[2].double_sided = true;
    items[3].double_sided = true;
    const std::vector<const renderer::Mesh*> meshes = {&mesh};
    const std::vector<SceneCullBatchPlan> plan = scene_cull_plan(items, meshes);
    REQUIRE(plan.size() == 2u);
    CHECK(plan[0].double_sided == false);
    CHECK(plan[1].double_sided == true);
    CHECK(plan[0].items[0] == 0u);
    CHECK(plan[0].items[1] == 1u);
    CHECK(plan[1].items[0] == 2u);
    CHECK(plan[1].items[1] == 3u);
}
