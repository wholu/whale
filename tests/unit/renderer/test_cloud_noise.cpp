#include "whale/renderer/CloudNoiseVolume.h"
#include "test_framework.h"

#include <cmath>

using namespace whale;

namespace {

// Small power-of-two layout so centre coordinates land exactly on texels and frames.
renderer::CloudNoiseLayout test_layout() {
    renderer::CloudNoiseLayout layout;
    layout.tile_size = 8;
    layout.tiles_x = 4;
    layout.tiles_y = 4;
    layout.frame_count = 16;
    layout.domain = 4.0f;
    return layout;
}

f32 baked_byte(const renderer::CloudNoiseData& data, u32 frame, u32 x, u32 y) {
    const renderer::CloudNoiseLayout& layout = data.layout;
    const u32 tile_x = frame % layout.tiles_x;
    const u32 tile_y = frame / layout.tiles_x;
    const u32 pixel_x = tile_x * layout.tile_size + x;
    const u32 pixel_y = tile_y * layout.tile_size + y;
    const usize index = (static_cast<usize>(pixel_y) * layout.width() + pixel_x) * 4u;
    return static_cast<f32>(data.pixels[index]) * (1.0f / 255.0f);
}

Vec3 voxel_centre(const renderer::CloudNoiseLayout& layout, u32 frame, u32 x, u32 y) {
    const f32 step = layout.domain / static_cast<f32>(layout.tile_size);
    const f32 frame_step = layout.domain / static_cast<f32>(layout.frame_count);
    return Vec3{(static_cast<f32>(x) + 0.5f) * step,
                (static_cast<f32>(y) + 0.5f) * step,
                (static_cast<f32>(frame) + 0.5f) * frame_step};
}

} // namespace

TEST_CASE(cloud_noise_bake_is_deterministic_and_layout_sized) {
    const renderer::CloudNoiseLayout layout = test_layout();
    REQUIRE(layout.valid());
    CHECK(layout.width() == 32);
    CHECK(layout.height() == 32);

    const renderer::CloudNoiseData first = renderer::bake_cloud_noise(layout);
    const renderer::CloudNoiseData second = renderer::bake_cloud_noise(layout);
    REQUIRE(first.valid());
    CHECK(first.pixels.size() == 32u * 32u * 4u);
    CHECK(first.pixels == second.pixels);

    renderer::CloudNoiseLayout mismatch = layout;
    mismatch.frame_count = 15; // PseudoVolumeTexture's frame wrap needs a full tile grid.
    CHECK(!mismatch.valid());
    CHECK(!renderer::bake_cloud_noise(mismatch).valid());
}

TEST_CASE(cloud_noise_sample_reads_voxel_centres) {
    const renderer::CloudNoiseLayout layout = test_layout();
    const renderer::CloudNoiseData data = renderer::bake_cloud_noise(layout);
    REQUIRE(data.valid());

    const u32 frames[] = {0, 3, 7, 15};
    const u32 xs[] = {0, 1, 5};
    const u32 ys[] = {0, 2, 6};
    for (u32 frame : frames) {
        for (u32 y : ys) {
            for (u32 x : xs) {
                const f32 sampled =
                    renderer::sample_cloud_noise(data, voxel_centre(layout, frame, x, y));
                CHECK_NEAR(sampled, baked_byte(data, frame, x, y), 2.0e-5);
            }
        }
    }
}

TEST_CASE(cloud_noise_sample_blends_z_frames) {
    const renderer::CloudNoiseLayout layout = test_layout();
    const renderer::CloudNoiseData data = renderer::bake_cloud_noise(layout);
    REQUIRE(data.valid());

    const f32 step = layout.domain / static_cast<f32>(layout.tile_size);
    const f32 frame_step = layout.domain / static_cast<f32>(layout.frame_count);
    const f32 x = (5.0f + 0.5f) * step;
    const f32 y = (6.0f + 0.5f) * step;

    // Half-way between frame 2 and 3: the Z phase is 0.5.
    const Vec3 middle{x, y, 3.0f * frame_step};
    CHECK_NEAR(renderer::sample_cloud_noise(data, middle),
               0.5f * (baked_byte(data, 2, 5, 6) + baked_byte(data, 3, 5, 6)), 2.0e-5);

    // 75% into frame 14: 75% frame 14, 25% frame 15.
    const Vec3 late{x, y, 15.25f * frame_step};
    CHECK_NEAR(renderer::sample_cloud_noise(data, late),
               0.25f * baked_byte(data, 14, 5, 6) + 0.75f * baked_byte(data, 15, 5, 6),
               2.0e-5);

    // The frame after the last one wraps to tile 0 through the repeat sampler.
    const Vec3 after_last{x, y, 15.75f * frame_step};
    CHECK_NEAR(renderer::sample_cloud_noise(data, after_last),
               0.75f * baked_byte(data, 15, 5, 6) + 0.25f * baked_byte(data, 0, 5, 6),
               2.0e-5);

    // Before frame 0 the previous tile wraps to the last frame.
    const Vec3 before_first{x, y, 0.0f};
    CHECK_NEAR(renderer::sample_cloud_noise(data, before_first),
               0.5f * (baked_byte(data, 15, 5, 6) + baked_byte(data, 0, 5, 6)), 2.0e-5);
}

TEST_CASE(cloud_noise_sample_wraps_the_volume_domain) {
    const renderer::CloudNoiseLayout layout = test_layout();
    const renderer::CloudNoiseData data = renderer::bake_cloud_noise(layout);
    REQUIRE(data.valid());

    const Vec3 inside = voxel_centre(layout, 4, 3, 2);
    const Vec3 shifted{inside.x + layout.domain, inside.y + 2.0f * layout.domain,
                       inside.z + layout.domain};
    CHECK_NEAR(renderer::sample_cloud_noise(data, shifted),
               renderer::sample_cloud_noise(data, inside), 2.0e-5);

    const Vec3 negative{inside.x - layout.domain, inside.y, inside.z};
    CHECK_NEAR(renderer::sample_cloud_noise(data, negative),
               renderer::sample_cloud_noise(data, inside), 2.0e-5);
}

TEST_CASE(cloud_noise_params_describe_the_flipbook) {
    const renderer::CloudNoiseLayout layout = test_layout();
    const renderer::CloudNoiseParams params = renderer::cloud_noise_params(layout);
    CHECK(params.enabled);
    CHECK_NEAR(params.tiles_x, 4.0f, 1.0e-6);
    CHECK_NEAR(params.tiles_y, 4.0f, 1.0e-6);
    CHECK_NEAR(params.frame_count, 16.0f, 1.0e-6);
    CHECK_NEAR(params.domain, 4.0f, 1.0e-6);
    CHECK(!renderer::CloudNoiseParams{}.enabled);
}

TEST_CASE(cloud_noise_default_bake_layout_is_rgba8_grayscale) {
    const renderer::CloudNoiseLayout layout{};
    REQUIRE(layout.valid());
    CHECK(layout.tile_size == 64);
    CHECK(layout.tiles_x == 8);
    CHECK(layout.tiles_y == 8);
    CHECK(layout.frame_count == 64);
    CHECK(layout.width() == 512);
    CHECK(layout.height() == 512);

    const renderer::CloudNoiseData data = renderer::bake_cloud_noise(layout);
    REQUIRE(data.valid());
    CHECK(data.pixels.size() == 512u * 512u * 4u);

    // Stride-sampled to keep the test cheap: the fBm is replicated into RGB and alpha is opaque.
    for (usize index = 0; index < data.pixels.size(); index += 4u * 1021u) {
        CHECK(data.pixels[index + 0] == data.pixels[index + 1]);
        CHECK(data.pixels[index + 1] == data.pixels[index + 2]);
        CHECK(data.pixels[index + 3] == 255);
    }
}

TEST_CASE(cloud_noise_textured_density_uses_the_baked_field) {
    const renderer::CloudNoiseLayout layout = test_layout();
    const renderer::CloudNoiseData data = renderer::bake_cloud_noise(layout);
    REQUIRE(data.valid());

    renderer::CloudLayerParams layer;
    layer.coverage = 1.0f;
    layer.density = 0.02f;
    layer.erosion = 0.35f;

    f32 sum = 0.0f;
    for (u32 i = 0; i < 32; ++i) {
        for (u32 j = 0; j < 32; ++j) {
            const f32 height = 2200.0f + 1800.0f * (static_cast<f32>(j) / 31.0f);
            const Vec3 position{static_cast<f32>(i) * 140.0f, height,
                                static_cast<f32>(j) * 90.0f};
            const f32 density =
                renderer::cloud_textured_density_at(position, layer, data, 1.5f);
            CHECK(density >= 0.0f);
            CHECK(density <= layer.density);
            sum += density;
        }
    }
    CHECK(sum > 0.0f);

    // Outside the shell the field is empty.
    CHECK(renderer::cloud_textured_density_at(Vec3{0.0f, 1000.0f, 0.0f}, layer, data) == 0.0f);

    // An invalid volume delegates to the procedural reference.
    const Vec3 sample{2500.0f, 3000.0f, 1200.0f};
    const renderer::CloudNoiseData empty;
    CHECK_NEAR(renderer::cloud_textured_density_at(sample, layer, empty, 0.75f),
               renderer::cloud_density_at(sample, layer, 0.75f), 1.0e-6);
}
