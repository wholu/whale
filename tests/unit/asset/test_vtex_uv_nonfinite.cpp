#include "whale/asset/CookedTexture.h"
#include "whale/asset/VirtualTexture.h"
#include "whale/editor/Landscape.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace {

using namespace whale;

// Fixtures mirror tests/unit/asset/test_virtual_texture.cpp.
asset::CookedTexture make_bc7_texture(u32 width, u32 height) {
    asset::CookedTexture texture;
    texture.format = asset::TextureFormat::Bc7;
    texture.width = width;
    texture.height = height;
    texture.flags = asset::kTextureFlagSrgb;
    texture.alpha_mode = asset::TextureAlphaMode::Opaque;
    const u32 mips = asset::texture_mip_count(width, height);
    u32 seed = 0x12345678u;
    for (u32 level = 0; level < mips; ++level) {
        const u32 mip_width = std::max(1u, width >> level);
        const u32 mip_height = std::max(1u, height >> level);
        asset::CookedTextureMip mip;
        mip.width = mip_width;
        mip.height = mip_height;
        u64 size = 0;
        if (!asset::texture_mip_size(asset::TextureFormat::Bc7, mip_width, mip_height, size)) {
            CHECK(false);
            return texture;
        }
        mip.row_pitch =
            static_cast<u32>(asset::texture_row_pitch(asset::TextureFormat::Bc7, mip_width));
        mip.bytes.resize(static_cast<usize>(size));
        for (usize index = 0; index < mip.bytes.size(); ++index) {
            seed = seed * 1664525u + 1013904223u;
            mip.bytes[index] = static_cast<u8>(seed >> 24);
        }
        texture.mips.push_back(std::move(mip));
    }
    return texture;
}

asset::VtexBuildResult build_vtex(u32 width, u32 height) {
    const asset::CookedTexture source = make_bc7_texture(width, height);
    asset::VtexBuildResult result;
    std::string error;
    if (!asset::build_virtual_texture(source, result, &error)) {
        CHECK(false);
    }
    return result;
}

// Pre-resolve the packed mip tail so every virtual page has a valid, finite entry.
void make_residency(const asset::VtexBuildResult& built, asset::VtexResidency& residency) {
    asset::VtexResidencyConfig config;
    config.atlas_slots = 4;
    config.budget_bytes = 4ull * asset::kVtexPageBytes;
    config.atlas_pages_x = 2;
    std::string error;
    CHECK(residency.create(built.asset, config, &error));
    const u32 tail = built.asset.page_table_index(built.asset.tail_mip, 0, 0);
    CHECK(residency.ingest_feedback(std::span<const u32>(&tail, 1), 0) == 1u);
    std::vector<asset::VtexUpload> uploads;
    CHECK(residency.schedule(0, uploads));
}

// The pre-port finite math, kept as the byte-for-byte reference for the sampler.
struct UvReference {
    u32 page_x = 0;
    u32 page_y = 0;
    f32 page_space_x = 0.0f;
    f32 page_space_y = 0.0f;
};

UvReference reference_uv(f32 u, f32 v, u32 pages_x, u32 pages_y) {
    const f32 wrapped_u = u - std::floor(u);
    const f32 wrapped_v = v - std::floor(v);
    const f32 clamped_u = std::clamp(wrapped_u, 0.0f, 1.0f - 1.0e-6f);
    const f32 clamped_v = std::clamp(wrapped_v, 0.0f, 1.0f - 1.0e-6f);
    UvReference result;
    result.page_space_x = clamped_u * static_cast<f32>(pages_x);
    result.page_space_y = clamped_v * static_cast<f32>(pages_y);
    result.page_x =
        std::min(std::max(static_cast<u32>(std::floor(result.page_space_x)), 0u), pages_x - 1);
    result.page_y =
        std::min(std::max(static_cast<u32>(std::floor(result.page_space_y)), 0u), pages_y - 1);
    return result;
}

} // namespace

// in Whale
// style: a non-finite UV must not reach the integer page/texel casts.
TEST_CASE(vtex_cpu_sampler_sanitizes_non_finite_uv) {
    const asset::VtexBuildResult built = build_vtex(512, 512);
    REQUIRE(built.asset.valid());
    asset::VtexResidency residency;
    make_residency(built, residency);

    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();
    const u32 expected_zero_page = built.asset.page_table_index(0, 0, 0);
    struct Case {
        f32 u;
        f32 v;
    };
    const Case cases[] = {
        {nan, 0.3f}, {0.3f, nan}, {nan, nan}, {inf, 0.3f},   {0.3f, inf},
        {-inf, 0.3f}, {0.3f, -inf}, {inf, -inf}, {1.0f, 1.0f}, {-0.0f, -0.0f},
    };
    for (const Case& test_case : cases) {
        const auto sample = residency.sample_cpu(test_case.u, test_case.v, 0.0f, 0.0f, 0.0f, 0.0f, 0u);
        CHECK(sample.page_index != asset::kVtexNoPage);
        CHECK(sample.page_index < built.asset.virtual_page_count);
        CHECK(std::isfinite(sample.physical_x));
        CHECK(std::isfinite(sample.physical_y));
        CHECK(sample.mip_level == 0.0f);
    }

    // Non-finite wraps to zero, so it resolves the same page as UV (0, 0).
    const auto from_nan = residency.sample_cpu(nan, nan, 0.0f, 0.0f, 0.0f, 0.0f, 0u);
    CHECK(from_nan.page_index == expected_zero_page);
    const auto from_inf = residency.sample_cpu(inf, -inf, 0.0f, 0.0f, 0.0f, 0.0f, 0u);
    CHECK(from_inf.page_index == expected_zero_page);

    // The derivative entry point funnels through the same level sampler.
    const auto derived =
        residency.sample_cpu(nan, inf, 1.0f / 512.0f, 0.0f, 0.0f, 1.0f / 512.0f, 0.0f);
    CHECK(derived.page_index != asset::kVtexNoPage);
    CHECK(derived.page_index < built.asset.virtual_page_count);
    CHECK(std::isfinite(derived.physical_x));
    CHECK(std::isfinite(derived.physical_y));
}

// NearestSampleUV: clamp(uv * extent, 0, extent - 1), so the largest UV below one
// addresses the last page / last texel instead of row == extent.
TEST_CASE(vtex_cpu_sampler_uv_one_hits_last_texel) {
    const asset::VtexBuildResult built = build_vtex(512, 512);
    REQUIRE(built.asset.valid());
    asset::VtexResidency residency;
    make_residency(built, residency);

    const u32 pages_x = std::max(1u, built.asset.mip_pages_x(0));
    const u32 pages_y = std::max(1u, built.asset.mip_pages_y(0));
    REQUIRE(pages_x == 4u);
    REQUIRE(pages_y == 4u);
    const u32 last_page = built.asset.page_table_index(0, pages_x - 1u, pages_y - 1u);

    // Exactly 1.0 wraps to page 0 (the GPU tiles UVs with fract()), so the
    // last-texel path is exercised by the largest representable UV below one.
    const f32 near_one = std::nextafter(1.0f, 0.0f);
    const auto sample = residency.sample_cpu(near_one, near_one, 0.0f, 0.0f, 0.0f, 0.0f, 0u);
    REQUIRE(sample.valid);
    CHECK(sample.page_index == last_page);

    asset::VtexPageTableEntry entry;
    REQUIRE(residency.resolve(last_page, entry));
    const f32 base_x = static_cast<f32>((entry.slot % 2u) * asset::kVtexPageSize + entry.offset_x);
    const f32 base_y = static_cast<f32>((entry.slot / 2u) * asset::kVtexPageSize + entry.offset_y);
    CHECK(sample.physical_x >= base_x);
    CHECK(sample.physical_y >= base_y);
    CHECK(sample.physical_x > base_x + 0.5f * static_cast<f32>(entry.region_x));
    CHECK(sample.physical_y > base_y + 0.5f * static_cast<f32>(entry.region_y));
}

// Finite inputs must take the untouched path: compare page and exact physical
// coordinates against the pre-port formula.
TEST_CASE(vtex_cpu_sampler_finite_uv_unchanged) {
    const asset::VtexBuildResult built = build_vtex(512, 512);
    REQUIRE(built.asset.valid());
    asset::VtexResidency residency;
    make_residency(built, residency);

    const u32 pages_x = std::max(1u, built.asset.mip_pages_x(0));
    const u32 pages_y = std::max(1u, built.asset.mip_pages_y(0));
    const f32 values[] = {0.3f, 0.5f, 0.8f};
    for (const f32 uv : values) {
        const UvReference reference = reference_uv(uv, uv, pages_x, pages_y);
        const auto sample = residency.sample_cpu(uv, uv, 0.0f, 0.0f, 0.0f, 0.0f, 0u);
        REQUIRE(sample.valid);
        CHECK(sample.page_index == built.asset.page_table_index(0, reference.page_x, reference.page_y));

        asset::VtexPageTableEntry entry;
        REQUIRE(residency.resolve(sample.page_index, entry));
        const f32 local_x =
            std::clamp(reference.page_space_x - static_cast<f32>(reference.page_x), 0.0f, 0.999999f);
        const f32 local_y =
            std::clamp(reference.page_space_y - static_cast<f32>(reference.page_y), 0.0f, 0.999999f);
        const f32 expected_x =
            static_cast<f32>((entry.slot % 2u) * asset::kVtexPageSize + entry.offset_x) +
            local_x * static_cast<f32>(entry.region_x);
        const f32 expected_y =
            static_cast<f32>((entry.slot / 2u) * asset::kVtexPageSize + entry.offset_y) +
            local_y * static_cast<f32>(entry.region_y);
        CHECK(sample.physical_x == expected_x);
        CHECK(sample.physical_y == expected_y);
    }
}

// The landscape splat sampler shares the non-finite guards.
TEST_CASE(landscape_splat_non_finite_uv_guards) {
    LandscapeComponent landscape;
    landscape.reset(9, 100.0f, 100.0f);
    REQUIRE(landscape.valid());
    for (u32 y = 0; y < landscape.resolution; ++y) {
        for (u32 x = 0; x < landscape.resolution; ++x) {
            const usize texel = landscape.index(x, y);
            landscape.splat[0][texel] = static_cast<f32>(x) / 8.0f;
            landscape.splat[1][texel] = 1.0f - static_cast<f32>(x) / 8.0f;
        }
    }

    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();
    const f32 bad[] = {nan, inf, -inf};
    for (const f32 value : bad) {
        const auto along_x = landscape.sample_splat(value, 0.0f);
        const auto along_z = landscape.sample_splat(0.0f, value);
        for (const f32 weight : along_x) {
            CHECK(std::isfinite(weight));
        }
        for (const f32 weight : along_z) {
            CHECK(std::isfinite(weight));
        }
    }

    // NaN collapses to the low edge, matching the world-space corner (0, 0).
    const auto from_nan = landscape.sample_splat(nan, nan);
    const auto corner = landscape.sample_splat(-50.0f, -50.0f);
    for (u32 layer = 0; layer < kLandscapeLayerCount; ++layer) {
        CHECK_NEAR(from_nan[layer], corner[layer], 1.0e-6f);
    }

    // The top edge (UV = 1) still addresses the last texel.
    const auto at_edge = landscape.sample_splat(50.0f, -50.0f);
    CHECK_NEAR(at_edge[0], 1.0f, 1.0e-5f);

    // Finite UVs 0.3 / 0.5 / 0.8 keep the original grid math.
    const f32 uvs[] = {0.3f, 0.5f, 0.8f};
    for (const f32 uv : uvs) {
        const f32 world_x = (uv - 0.5f) * 100.0f;
        const auto sample = landscape.sample_splat(world_x, -50.0f);
        CHECK_NEAR(sample[0], uv, 1.0e-5f);
        CHECK_NEAR(sample[1], 1.0f - uv, 1.0e-5f);
    }
}
