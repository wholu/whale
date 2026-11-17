// CPU contract tests for the light-function lane: atlas bake/dedup, the 80-byte record and its
// basis, spot/point projection, fade and evaluation, plus the canonical-order record build that
// the Lux sample and pass rely on. No device is required.

#include "whale/renderer/LightFunction.h"
#include "lux/Lux.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace whale;
using namespace whale::renderer;
using namespace whale::renderer::light_function;

namespace {

constexpr f32 kTolerance = 1.0e-4f;

Image make_image(u32 width, u32 height, const std::vector<u8>& texels) {
    Image image;
    image.width = width;
    image.height = height;
    image.texels = texels;
    return image;
}

// A 124x124 ramp whose value is round(x * 2). The profile span is 124 authored texels, so the
// first/last authored column is exactly 0 and 246 in the atlas cell.
Image make_ramp() {
    std::vector<u8> texels(static_cast<usize>(kAtlasProfileSpan) * kAtlasProfileSpan, 0u);
    for (u32 y = 0; y < kAtlasProfileSpan; ++y) {
        for (u32 x = 0; x < kAtlasProfileSpan; ++x) {
            texels[static_cast<usize>(y) * kAtlasProfileSpan + x] =
                static_cast<u8>(std::min(x * 2u, 255u));
        }
    }
    return make_image(kAtlasProfileSpan, kAtlasProfileSpan, texels);
}

} // namespace

TEST_CASE(light_function_image_validity) {
    const Image empty;
    CHECK(!empty.valid());
    CHECK(!make_image(2, 2, {1u, 2u, 3u}).valid());
    CHECK(make_image(2, 2, {1u, 2u, 3u, 4u}).valid());

    AtlasImage atlas;
    CHECK(!atlas.valid());
    atlas.texels.assign(static_cast<usize>(kAtlasWidth) * kAtlasHeight * 4u, 0u);
    CHECK(atlas.valid());
}

TEST_CASE(light_function_bake_replicates_border_and_encodes_gamma) {
    const Image ramp = make_ramp();
    std::vector<u8> cell(static_cast<usize>(kAtlasCellSize) * kAtlasCellSize * 4u, 0u);
    REQUIRE(bake_cell(ramp, cell));

    const auto texel = [&](u32 x, u32 y) {
        return cell[(static_cast<usize>(y) * kAtlasCellSize + x) * 4u];
    };

    // Authored texels occupy 2..125; the first/last authored column reach 0 and 246.
    CHECK(texel(2, 2) == 0u);
    CHECK(texel(kAtlasInset + kAtlasProfileSpan - 1u, 2) ==
          static_cast<u8>(std::lround(std::sqrt(246.0f / 255.0f) * 255.0f)));

    // The two-texel border replicates the nearest authored edge.
    CHECK(texel(0, 2) == texel(2, 2));
    CHECK(texel(1, 2) == texel(2, 2));
    CHECK(texel(kAtlasCellSize - 1u, 2) == texel(kAtlasInset + kAtlasProfileSpan - 1u, 2));
    CHECK(texel(kAtlasCellSize - 2u, 2) == texel(kAtlasInset + kAtlasProfileSpan - 1u, 2));

    // All channels carry the encoded value, alpha is opaque.
    const usize offset = (static_cast<usize>(2) * kAtlasCellSize + 50u) * 4u;
    CHECK(cell[offset + 0] == cell[offset + 1]);
    CHECK(cell[offset + 1] == cell[offset + 2]);
    CHECK(cell[offset + 3] == 255u);
}

TEST_CASE(light_function_bake_rejects_bad_inputs) {
    std::vector<u8> cell(static_cast<usize>(kAtlasCellSize) * kAtlasCellSize * 4u, 0u);
    CHECK(!bake_cell(Image{}, cell));
    CHECK(!bake_cell(make_ramp(), std::span<u8>(cell.data(), cell.size() - 1u)));
    CHECK(!bake_cell(make_ramp(), cell, 4u));
}

TEST_CASE(light_function_atlas_deduplicates_and_caps_capacity) {
    Atlas atlas;
    const Image white = make_image(1, 1, {255u});
    const u32 first = atlas.add(0xC0FFEEu, white);
    CHECK(first == 1u);
    CHECK(atlas.slot_for(0xC0FFEEu) == 1u);
    CHECK(atlas.add(0xC0FFEEu, white) == first);
    CHECK(atlas.add(0u, white) == 0u);
    CHECK(atlas.add(0xBEEFu, Image{}) == 0u);
    CHECK(atlas.slot_for(0u) == 0u);
    CHECK(atlas.slot_for(0xDEADu) == 0u);

    for (u32 index = 1; index < kAtlasCapacity; ++index) {
        CHECK(atlas.add(0x1000u + index, white) == index + 1u);
    }
    CHECK(atlas.slot_count() == kAtlasCapacity);
    CHECK(atlas.add(0xFFFFu, white) == 0u);

    atlas.clear();
    CHECK(atlas.slot_count() == 0u);
    CHECK(atlas.add(0xC0FFEEu, white) == 1u);
}

TEST_CASE(light_function_atlas_sampling_squares_and_offsets_slots) {
    Atlas atlas;
    const Image black = make_image(1, 1, {0u});
    const Image white = make_image(1, 1, {255u});
    REQUIRE(atlas.add(1u, black) == 1u);
    REQUIRE(atlas.add(2u, white) == 2u);

    CHECK_NEAR(sample_atlas(atlas.image(), 1u, 0.5f, 0.5f), 0.0f, kTolerance);
    CHECK_NEAR(sample_atlas(atlas.image(), 2u, 0.5f, 0.5f), 1.0f, kTolerance);
    CHECK_NEAR(sample_atlas(atlas.image(), 0u, 0.5f, 0.5f), 0.0f, kTolerance);
    CHECK_NEAR(sample_atlas(atlas.image(), kAtlasCapacity + 1u, 0.5f, 0.5f), 0.0f, kTolerance);
    CHECK_NEAR(sample_atlas(AtlasImage{}, 1u, 0.5f, 0.5f), 0.0f, kTolerance);

    // Slot 2 starts at cell (1, 0): its texels must not leak into slot 1's cell.
    CHECK_NEAR(sample_atlas(atlas.image(), 1u, 0.999f, 0.999f), 0.0f, kTolerance);
}

TEST_CASE(light_function_record_layout_and_basis) {
    Desc desc;
    desc.atlas_slot = 3u;
    desc.fade_distance = 40.0f;
    desc.disabled_brightness = 0.25f;
    desc.light_position = Vec3(10.0f, 5.0f, -2.0f);
    desc.travel_axis = Vec3(0.0f, -1.0f, 0.0f);
    desc.spot = true;
    desc.outer_cone_radians = 0.5f;

    const Record record = make_record(desc);
    CHECK(sizeof(Record) == 80u);
    CHECK_NEAR(record.params.x, 40.0f, kTolerance);
    CHECK_NEAR(record.params.y, 0.25f, kTolerance);
    CHECK_NEAR(record.params.z, 3.0f, kTolerance);
    CHECK_NEAR(record.params.w, std::tan(0.5f), kTolerance);

    // The light position maps to the local origin.
    const Vec4 origin = record.world_to_light * Vec4(desc.light_position, 1.0f);
    CHECK_NEAR(origin.x, 0.0f, kTolerance);
    CHECK_NEAR(origin.y, 0.0f, kTolerance);
    CHECK_NEAR(origin.z, 0.0f, kTolerance);
    CHECK_NEAR(origin.w, 1.0f, kTolerance);

    // The travel axis maps to local +Z; the basis is right-handed and orthonormal.
    const Vec4 ahead = record.world_to_light * Vec4(desc.light_position + desc.travel_axis, 1.0f);
    CHECK_NEAR(ahead.x, 0.0f, kTolerance);
    CHECK_NEAR(ahead.y, 0.0f, kTolerance);
    CHECK_NEAR(ahead.z, 1.0f, kTolerance);

    const Vec3 tangent{record.world_to_light(0, 0), record.world_to_light(0, 1),
                       record.world_to_light(0, 2)};
    const Vec3 bitangent{record.world_to_light(1, 0), record.world_to_light(1, 1),
                         record.world_to_light(1, 2)};
    const Vec3 axis{record.world_to_light(2, 0), record.world_to_light(2, 1),
                    record.world_to_light(2, 2)};
    CHECK_NEAR(dot(tangent, tangent), 1.0f, kTolerance);
    CHECK_NEAR(dot(bitangent, bitangent), 1.0f, kTolerance);
    CHECK_NEAR(dot(axis, axis), 1.0f, kTolerance);
    CHECK_NEAR(dot(tangent, bitangent), 0.0f, kTolerance);
    CHECK_NEAR(dot(tangent, axis), 0.0f, kTolerance);
    CHECK_NEAR(dot(cross(tangent, bitangent), axis), 1.0f, kTolerance);

    // The near-vertical axis selects world +X as its reference, so the tangent is along -Z.
    CHECK_NEAR(tangent.x, 0.0f, kTolerance);
    CHECK_NEAR(tangent.y, 0.0f, kTolerance);
    CHECK_NEAR(tangent.z, -1.0f, kTolerance);

    // Point lights store -1 in params.w.
    Desc point = desc;
    point.spot = false;
    CHECK_NEAR(make_record(point).params.w, -1.0f, kTolerance);

    // A zero axis falls back to world down.
    Desc degenerate = desc;
    degenerate.travel_axis = Vec3::zero();
    const Record fallback = make_record(degenerate);
    const Vec4 down = fallback.world_to_light * Vec4(desc.light_position + Vec3(0.0f, -2.0f, 0.0f), 1.0f);
    CHECK_NEAR(down.x, 0.0f, kTolerance);
    CHECK_NEAR(down.y, 0.0f, kTolerance);
    CHECK_NEAR(down.z, 2.0f, kTolerance);
}

TEST_CASE(light_function_spot_and_point_projection) {
    Desc spot_desc;
    spot_desc.light_position = Vec3(2.0f, 3.0f, 4.0f);
    spot_desc.travel_axis = Vec3(0.0f, 0.0f, -1.0f);
    spot_desc.spot = true;
    spot_desc.outer_cone_radians = 0.25f * 3.14159265358979323846f; // tan = 1
    const Record spot = make_record(spot_desc);

    f32 u = 0.0f;
    f32 v = 0.0f;
    REQUIRE(project_uv(spot, spot_desc.light_position + Vec3(0.0f, 0.0f, -4.0f), u, v));
    CHECK_NEAR(u, 0.5f, kTolerance);
    CHECK_NEAR(v, 0.5f, kTolerance);

    // Receiver at +X in world. The tangent for a -Z travel axis is -X, so the local x is negative.
    REQUIRE(project_uv(spot, spot_desc.light_position + Vec3(2.0f, 0.0f, -4.0f), u, v));
    CHECK_NEAR(u, 0.25f, kTolerance);
    CHECK_NEAR(v, 0.5f, kTolerance);

    REQUIRE(project_uv(spot, spot_desc.light_position + Vec3(0.0f, 2.0f, -4.0f), u, v));
    CHECK_NEAR(u, 0.5f, kTolerance);
    CHECK_NEAR(v, 0.75f, kTolerance);

    // The receiver on the light plane has no perspective projection.
    CHECK(!project_uv(spot, spot_desc.light_position + Vec3(1.0f, 1.0f, 0.0f), u, v));
    // A spot behind the light still projects, but the cone test in the shader removes it; the UV
    // wraps instead of producing a negative coordinate.
    REQUIRE(project_uv(spot, spot_desc.light_position + Vec3(2.0f, 0.0f, 4.0f), u, v));
    CHECK(u >= 0.0f);
    CHECK(u < 1.0f);

    Desc point_desc;
    point_desc.light_position = Vec3(1.0f, 2.0f, 3.0f);
    point_desc.travel_axis = Vec3(0.0f, -1.0f, 0.0f);
    const Record point = make_record(point_desc);

    // Directly below the light: the default axis points to local +Z, so v = 0.
    REQUIRE(project_uv(point, point_desc.light_position + Vec3(0.0f, -3.0f, 0.0f), u, v));
    CHECK_NEAR(u, 0.5f, kTolerance);
    CHECK_NEAR(v, 0.0f, kTolerance);

    // Receiver at the light maps to no direction.
    CHECK(!project_uv(point, point_desc.light_position, u, v));
}

TEST_CASE(light_function_fade_and_evaluation) {
    Record record;
    record.params = Vec4(10.0f, 0.25f, 1.0f, -1.0f);

    CHECK_NEAR(fade_alpha(record, Vec3::zero(), Vec3::zero()), 1.0f, kTolerance);
    // 0.9 * fade distance: (10 - 9) / 2 = 0.5.
    CHECK_NEAR(fade_alpha(record, Vec3(9.0f, 0.0f, 0.0f), Vec3::zero()), 0.5f, kTolerance);
    // At/after the fade distance the light falls to the disabled brightness.
    CHECK_NEAR(fade_alpha(record, Vec3(10.0f, 0.0f, 0.0f), Vec3::zero()), 0.0f, kTolerance);
    CHECK_NEAR(fade_alpha(record, Vec3(20.0f, 0.0f, 0.0f), Vec3::zero()), 0.0f, kTolerance);

    record.params.x = 0.0f;
    CHECK_NEAR(fade_alpha(record, Vec3(100.0f, 0.0f, 0.0f), Vec3::zero()), 1.0f, kTolerance);

    Atlas atlas;
    REQUIRE(atlas.add(7u, make_image(1, 1, {64u})) == 1u);
    const f32 sampled = sample_atlas(atlas.image(), 1u, 0.5f, 0.5f);

    record.params = Vec4(10.0f, 0.25f, 1.0f, -1.0f);
    record.world_to_light = make_record(Desc{}).world_to_light;
    const Vec3 light_position{0.0f, 0.0f, 0.0f};
    record.world_to_light = make_record([&] {
        Desc desc;
        desc.light_position = light_position;
        return desc;
    }()).world_to_light;

    const Vec3 receiver{0.0f, -1.0f, 0.0f};
    const f32 near_value = evaluate(record, atlas.image(), receiver, Vec3(0.0f, 2.0f, 0.0f));
    CHECK_NEAR(near_value, sampled, 2.0f / 255.0f);

    // Far from the camera the value is the disabled brightness.
    record.params.x = 1.0f;
    CHECK_NEAR(evaluate(record, atlas.image(), receiver, Vec3(0.0f, 100.0f, 0.0f)),
               record.params.y, kTolerance);

    record.params.z = 0.0f;
    CHECK_NEAR(evaluate(record, atlas.image(), receiver, Vec3::zero()), 1.0f, kTolerance);
    record.params.z = static_cast<f32>(kAtlasCapacity + 1u);
    CHECK_NEAR(evaluate(record, atlas.image(), receiver, Vec3::zero()), 0.0f, kTolerance);
}

TEST_CASE(light_function_keys_and_canonical_record_order) {
    lux::Light a;
    a.position = Vec3(1.0f, 2.0f, 3.0f);
    a.light_function = 1u;
    lux::Light b = a;
    b.position = Vec3(4.0f, 5.0f, 6.0f);
    b.light_function = 2u;

    const u64 key_a = lux::light_key(a);
    const u64 key_b = lux::light_key(b);
    CHECK(key_a != key_b);

    lux::Light changed = a;
    changed.light_function = 2u;
    CHECK(lux::light_key(changed) != key_a);
    changed = a;
    changed.light_function_fade = 12.0f;
    CHECK(lux::light_key(changed) != key_a);
    changed = a;
    changed.light_function_disabled_brightness = 0.5f;
    CHECK(lux::light_key(changed) != key_a);

    // The canonical order is stable under permutation: the index lists differ, but the key
    // sequence is identical.
    const std::vector<lux::Light> lights{a, b};
    const std::vector<u32> order = lux::canonical_light_order(lights);
    std::vector<lux::Light> permuted{b, a};
    const std::vector<u32> permuted_order = lux::canonical_light_order(permuted);
    REQUIRE(permuted_order.size() == order.size());
    for (usize index = 0; index < order.size(); ++index) {
        CHECK(lux::light_key(lights[order[index]]) ==
              lux::light_key(permuted[permuted_order[index]]));
    }

    std::vector<Record> records;
    for (const u32 index : order) {
        const lux::Light& light = lights[index];
        Desc desc;
        desc.atlas_slot = light.light_function;
        desc.fade_distance = light.light_function_fade;
        desc.disabled_brightness = light.light_function_disabled_brightness;
        desc.light_position = light.position;
        records.push_back(make_record(desc));
    }
    REQUIRE(records.size() == 2u);
    CHECK_NEAR(records[0].params.z, lights[order[0]].light_function, kTolerance);
    CHECK_NEAR(records[1].params.z, lights[order[1]].light_function, kTolerance);
}
