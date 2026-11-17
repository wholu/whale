#include "whale/asset/CookedTexture.h"
#include "whale/asset/Manifest.h"
#include "whale/asset/Pak.h"
#include "whale/asset/VirtualTexture.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace whale;

asset::CookedTexture make_compressed_texture(u32 width, u32 height, asset::TextureFormat format) {
    asset::CookedTexture texture;
    texture.format = format;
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
        if (!asset::texture_mip_size(format, mip_width, mip_height, size)) {
            CHECK(false);
            return texture;
        }
        mip.row_pitch = static_cast<u32>(asset::texture_row_pitch(format, mip_width));
        mip.bytes.resize(static_cast<usize>(size));
        for (usize index = 0; index < mip.bytes.size(); ++index) {
            seed = seed * 1664525u + 1013904223u;
            mip.bytes[index] = static_cast<u8>(seed >> 24);
        }
        texture.mips.push_back(std::move(mip));
    }
    return texture;
}

asset::CookedTexture make_bc7_texture(u32 width, u32 height) {
    return make_compressed_texture(width, height, asset::TextureFormat::Bc7);
}

asset::VtexBuildResult build(u32 width, u32 height) {
    const asset::CookedTexture source = make_bc7_texture(width, height);
    asset::VtexBuildResult result;
    std::string error;
    if (!asset::build_virtual_texture(source, result, &error)) {
        CHECK(false);
    }
    return result;
}

asset::VtexBuildResult build_astc(u32 width, u32 height) {
    const asset::CookedTexture source =
        make_compressed_texture(width, height, asset::TextureFormat::Astc4x4);
    asset::VtexBuildResult result;
    std::string error;
    if (!asset::build_virtual_texture(source, result, &error)) {
        CHECK(false);
    }
    return result;
}

} // namespace

TEST_CASE(vtex_4k_page_table_math) {
    const asset::VtexBuildResult result = build(4096, 4096);
    const asset::VirtualTextureAsset& asset = result.asset;
    REQUIRE(asset.valid());
    CHECK(asset.mip_count == 13u);
    CHECK(asset.tail_mip == 6u);
    CHECK(asset.page_count == 1366u);
    CHECK(asset.virtual_page_count == 1372u);
    CHECK(asset.max_pages_x == 32u);
    CHECK(asset.max_pages_y == 32u);
    CHECK(asset.pages.size() == 1366u);
    CHECK(asset.page_table.size() == 1372u);

    const u32 expected_pages[] = {1024, 256, 64, 16, 4, 1};
    for (u32 mip = 0; mip < 6; ++mip) {
        CHECK(asset.mips[mip].pages_x * asset.mips[mip].pages_y == expected_pages[mip]);
        CHECK(asset.mips[mip].tail == false);
    }
    for (u32 mip = 6; mip < 13; ++mip) {
        CHECK(asset.mips[mip].tail == true);
        CHECK(asset.page_table[asset.page_table_index(mip, 0, 0)] == 1365u);
    }
    // The tail packs the largest level first at the page origin; the 1x1 level
    // wraps into the row below it.
    CHECK(asset.mips[6].tail_x == 0u);
    CHECK(asset.mips[6].tail_y == 0u);
    CHECK(asset.mips[12].tail_x == 0u);
    CHECK(asset.mips[12].tail_y == 16u * 4u); // stored in texels
    CHECK(asset.page_table[asset.page_table_index(0, 31, 31)] == 1023u);
    CHECK(asset.page_table[asset.page_table_index(5, 0, 0)] == 1364u);
    CHECK(result.bytes.size() == asset.data.size());
}

TEST_CASE(vtex_cook_is_deterministic_and_round_trips) {
    asset::CookedTexture source = make_bc7_texture(512, 512);
    asset::VtexBuildResult first;
    asset::VtexBuildResult second;
    std::string error;
    REQUIRE(asset::build_virtual_texture(source, first, &error));
    REQUIRE(asset::build_virtual_texture(source, second, &error));
    CHECK(first.bytes == second.bytes);

    asset::VirtualTextureAsset parsed;
    REQUIRE(asset::parse_virtual_texture(first.bytes, parsed, &error));
    CHECK(parsed.width == 512u);
    CHECK(parsed.height == 512u);
    CHECK(parsed.page_count == first.asset.page_count);
    CHECK(parsed.page_table == first.asset.page_table);
    CHECK(parsed.data == first.bytes);
    CHECK(parsed.page_bytes(0).size() == asset::kVtexPageBytes);

    std::vector<u8> corrupt = first.bytes;
    corrupt[corrupt.size() / 2] ^= 0x40;
    CHECK(!asset::parse_virtual_texture(corrupt, parsed, &error));
    corrupt = first.bytes;
    corrupt.resize(first.bytes.size() - 1);
    CHECK(!asset::parse_virtual_texture(corrupt, parsed, &error));
    corrupt = first.bytes;
    corrupt[asset::kVtexHeaderSize + 8] ^= 0x01; // mip table, protected by the manifest hash
    CHECK(!asset::parse_virtual_texture(corrupt, parsed, &error));
}

TEST_CASE(vtex_pak_round_trip) {
    const asset::VtexBuildResult built = build(256, 256);
    asset::PakBuildEntry entry;
    entry.path = "vtex/floor.kvtex";
    entry.id = asset::make_asset_id("floor");
    entry.kind = asset::ProductKind::VirtualTexture;
    entry.sub = 0;
    entry.bytes = built.bytes;
    std::string error;
    const asset::PakBuildResult pak =
        asset::build_pak(std::span<const asset::PakBuildEntry>(&entry, 1), {}, &error);
    REQUIRE(!pak.bytes.empty());

    asset::PakReader reader;
    REQUIRE(reader.open(pak.bytes, &error));
    const asset::PakEntry* found =
        reader.find(asset::make_asset_id("floor"), asset::ProductKind::VirtualTexture, 0);
    REQUIRE(found != nullptr);
    std::vector<u8> bytes;
    REQUIRE(reader.read(*found, bytes, &error));
    CHECK(bytes == built.bytes);
    asset::VirtualTextureAsset parsed;
    REQUIRE(asset::parse_virtual_texture(bytes, parsed, &error));
    CHECK(parsed.page_table == built.asset.page_table);
}

TEST_CASE(vtex_residency_mip_fallback) {
    const asset::VtexBuildResult built = build(512, 512);
    asset::VtexResidency residency;
    asset::VtexResidencyConfig config;
    config.atlas_slots = 4;
    config.budget_bytes = 4ull * asset::kVtexPageBytes;
    std::string error;
    REQUIRE(residency.create(built.asset, config, &error));

    // Start with only the packed tail resident.
    const u32 tail_index = built.asset.page_table_index(built.asset.tail_mip, 0, 0);
    REQUIRE(residency.ingest_feedback(std::span<const u32>(&tail_index, 1), 0) == 1u);
    std::vector<asset::VtexUpload> uploads;
    REQUIRE(residency.schedule(0, uploads));
    REQUIRE(uploads.size() == 1u);

    asset::VtexPageTableEntry entry;
    REQUIRE(residency.resolve(built.asset.page_table_index(0, 0, 0), entry));
    CHECK((entry.flags & asset::kVtexEntryValid) != 0);
    CHECK((entry.flags & asset::kVtexEntryDirect) == 0);
    CHECK(entry.source_mip == built.asset.tail_mip);
    const u32 level_width = built.asset.mips[built.asset.tail_mip].width;
    CHECK(entry.region_x == level_width / 4u);
    CHECK(entry.offset_x == built.asset.mips[built.asset.tail_mip].tail_x);
    CHECK(entry.offset_y == built.asset.mips[built.asset.tail_mip].tail_y);

    // A resident parent page maps a child page into one quarter of its region.
    const u32 parent_index = built.asset.page_table_index(1, 0, 0);
    REQUIRE(residency.ingest_feedback(std::span<const u32>(&parent_index, 1), 1) == 1u);
    REQUIRE(residency.schedule(1, uploads));
    REQUIRE(uploads.size() == 1u);
    REQUIRE(residency.resolve(built.asset.page_table_index(0, 1, 1), entry));
    CHECK(entry.source_mip == 1u);
    CHECK(entry.region_x == 64u);
    CHECK(entry.offset_x == 64u);
    CHECK(entry.offset_y == 64u);

    // No resident ancestor: the shader falls back to the .ktex product.
    asset::VtexResidency empty;
    REQUIRE(empty.create(built.asset, config, &error));
    CHECK(!empty.resolve(built.asset.page_table_index(0, 0, 0), entry));
}

TEST_CASE(vtex_residency_byte_budgeted_upload_plan) {
    const asset::VtexBuildResult built = build(512, 512);
    const u32 pages[4] = {
        built.asset.page_table_index(1, 0, 0), built.asset.page_table_index(1, 1, 0),
        built.asset.page_table_index(1, 0, 1), built.asset.page_table_index(1, 1, 1),
    };

    asset::VtexResidencyConfig config;
    config.atlas_slots = 8u;
    config.budget_bytes = 8ull * asset::kVtexPageBytes;
    config.max_uploads_per_frame = 8u;
    config.upload_byte_budget = static_cast<usize>(asset::kVtexPageBytes);

    asset::VtexResidency budgeted;
    std::string error;
    REQUIRE(budgeted.create(built.asset, config, &error));
    REQUIRE(budgeted.ingest_feedback(std::span<const u32>(pages, 4u), 0) == 4u);

    std::vector<asset::VtexUpload> uploads;
    REQUIRE(budgeted.schedule(0, uploads));
    CHECK(uploads.size() == 1u);
    CHECK(budgeted.upload_stats().planned == 1u);
    CHECK(budgeted.upload_stats().planned_bytes == static_cast<usize>(asset::kVtexPageBytes));
    CHECK(budgeted.upload_stats().pending_items == 3u);

    REQUIRE(budgeted.schedule(1, uploads));
    CHECK(uploads.size() == 1u);
    CHECK(budgeted.upload_stats().pending_items == 2u);

    // Default-off path keeps the v1 count-only behavior.
    config.upload_byte_budget = 0u;
    asset::VtexResidency legacy;
    REQUIRE(legacy.create(built.asset, config, &error));
    REQUIRE(legacy.ingest_feedback(std::span<const u32>(pages, 4u), 0) == 4u);
    REQUIRE(legacy.schedule(0, uploads));
    CHECK(uploads.size() == 4u);
    CHECK(legacy.upload_stats().planned == 0u);
}

TEST_CASE(vtex_residency_lru_and_budget) {
    const asset::VtexBuildResult built = build(512, 512);
    asset::VtexResidency residency;
    asset::VtexResidencyConfig config;
    config.atlas_slots = 2;
    config.budget_bytes = 2ull * asset::kVtexPageBytes;
    std::string error;
    REQUIRE(residency.create(built.asset, config, &error));
    CHECK(residency.stats().atlas_slots == 2u);

    const u32 page_a = built.asset.page_table_index(1, 0, 0);
    const u32 page_b = built.asset.page_table_index(1, 1, 0);
    const u32 page_c = built.asset.page_table_index(1, 0, 1);
    std::vector<asset::VtexUpload> uploads;

    REQUIRE(residency.ingest_feedback(std::span<const u32>(&page_a, 1), 0) == 1u);
    REQUIRE(residency.schedule(0, uploads));
    REQUIRE(uploads.size() == 1u);
    REQUIRE(residency.ingest_feedback(std::span<const u32>(&page_b, 1), 1) == 1u);
    REQUIRE(residency.schedule(1, uploads));
    REQUIRE(uploads.size() == 1u);
    CHECK(residency.stats().resident_pages == 2u);

    // Touch A, then request C. B is the least recently used page.
    REQUIRE(residency.ingest_feedback(std::span<const u32>(&page_a, 1), 2) == 1u);
    REQUIRE(residency.ingest_feedback(std::span<const u32>(&page_c, 1), 2) == 1u);
    REQUIRE(residency.schedule(2, uploads));
    REQUIRE(uploads.size() == 1u);
    CHECK(residency.resident(page_a));
    CHECK(!residency.resident(page_b));
    CHECK(residency.resident(page_c));
    CHECK(residency.stats().resident_pages == 2u);
    CHECK(residency.stats().resident_bytes == 2ull * asset::kVtexPageBytes);
    CHECK(residency.stats().evictions == 1u);
    CHECK(residency.stats().resident_bytes <= config.budget_bytes);
}

TEST_CASE(vtex_feedback_dedup_and_budget_cap) {
    const asset::VtexBuildResult built = build(512, 512);
    asset::VtexResidency residency;
    asset::VtexResidencyConfig config;
    config.atlas_slots = 4;
    config.budget_bytes = 2ull * asset::kVtexPageBytes;
    config.max_uploads_per_frame = 1;
    std::string error;
    REQUIRE(residency.create(built.asset, config, &error));
    CHECK(residency.stats().atlas_slots == 2u); // budget caps the requested atlas

    const u32 pages[] = {1, 1, 2, 2, 1};
    CHECK(residency.ingest_feedback(pages, 0) == 2u);
    CHECK(residency.stats().feedback_requests == 5u);
    CHECK(residency.stats().feedback_accepted == 2u);

    std::vector<asset::VtexUpload> uploads;
    REQUIRE(residency.schedule(0, uploads));
    CHECK(uploads.size() == 1u); // max_uploads_per_frame
    REQUIRE(residency.schedule(1, uploads));
    CHECK(uploads.size() == 1u);
    CHECK(residency.stats().resident_pages == 2u);
    // The budget is the hard limit even though more pages were requested.
    REQUIRE(residency.schedule(2, uploads));
    CHECK(uploads.empty());
    CHECK(residency.stats().resident_bytes <= config.budget_bytes);
}

TEST_CASE(vtex_page_table_entry_packing) {
    asset::VtexPageTableEntry valid;
    valid.slot = 0x1234;
    valid.offset_x = 64;
    valid.offset_y = 32;
    valid.region_x = 64;
    valid.region_y = 32;
    valid.flags = asset::kVtexEntryValid;
    u8 packed[8]{};
    asset::pack_vtex_page_table_entry(valid, packed);
    CHECK(packed[0] == 0x34u);
    CHECK(packed[1] == 0x12u);
    CHECK(packed[2] == 64u);
    CHECK(packed[3] == 32u);
    CHECK(packed[4] == 64u);
    CHECK(packed[5] == 32u);
    CHECK(packed[6] == asset::kVtexEntryValid);
    CHECK(packed[7] == 0u);

    // An invalid entry still carries the fallback region, but the slot is
    // clamped to the no-slot sentinel so a stale atlas page can never be read.
    asset::VtexPageTableEntry missing;
    missing.slot = 7;
    missing.region_x = 8;
    missing.region_y = 8;
    asset::pack_vtex_page_table_entry(missing, packed);
    CHECK(packed[0] == 0xFFu);
    CHECK(packed[1] == 0xFFu);
    CHECK(packed[6] == 0u);
}

TEST_CASE(vtex_tail_preload_covers_every_page) {
    const asset::VtexBuildResult built = build(512, 512);
    asset::VtexResidency residency;
    asset::VtexResidencyConfig config;
    config.atlas_slots = 1;
    config.budget_bytes = asset::kVtexPageBytes;
    std::string error;
    REQUIRE(residency.create(built.asset, config, &error));

    const u32 tail_index = built.asset.page_table_index(built.asset.tail_mip, 0, 0);
    REQUIRE(residency.ingest_feedback(std::span<const u32>(&tail_index, 1), 0) == 1u);
    std::vector<asset::VtexUpload> uploads;
    REQUIRE(residency.schedule(0, uploads));
    REQUIRE(uploads.size() == 1u);

    asset::VtexPageTableEntry entry;
    for (u32 index = 0; index < built.asset.virtual_page_count; ++index) {
        REQUIRE(residency.resolve(index, entry));
        // Every virtual page maps into the packed tail page.
        CHECK(entry.source_mip >= built.asset.tail_mip);
        CHECK((entry.flags & asset::kVtexEntryValid) != 0);
    }
    CHECK(residency.stats().resident_pages == 1u);
    CHECK(residency.stats().resident_bytes == asset::kVtexPageBytes);
}

TEST_CASE(vtex_cpu_sampler_matches_shader_math) {
    const asset::VtexBuildResult built = build(512, 512);
    asset::VtexResidency residency;
    asset::VtexResidencyConfig config;
    config.atlas_slots = 4;
    config.budget_bytes = 4ull * asset::kVtexPageBytes;
    config.atlas_pages_x = 2;
    std::string error;
    REQUIRE(residency.create(built.asset, config, &error));

    const u32 parent = built.asset.page_table_index(1, 0, 0);
    REQUIRE(residency.ingest_feedback(std::span<const u32>(&parent, 1), 0) == 1u);
    std::vector<asset::VtexUpload> uploads;
    REQUIRE(residency.schedule(0, uploads));

    const asset::VtexResidency::CpuSample sample =
        residency.sample_cpu(0.30f, 0.30f, 1.0f / 512.0f, 0.0f, 0.0f, 1.0f / 512.0f, 0.0f);
    REQUIRE(sample.valid);
    CHECK(sample.direct == false);
    CHECK(sample.mip_level == 0.0f);
    CHECK(sample.entry.source_mip == 1u);
    CHECK(sample.entry.region_x == 64u);
    // Page (1,1) of mip 0 maps to the lower-right quarter of parent (0,0).
    CHECK(sample.entry.offset_x == 64u);
    CHECK(sample.entry.offset_y == 64u);
    const u32 slot = residency.slot_for(parent);
    const f32 expected_x = static_cast<f32>((slot % 2u) * 128u + 64u) + (0.30f * 4.0f - 1.0f) * 64.0f;
    const f32 expected_y = static_cast<f32>((slot / 2u) * 128u + 64u) + (0.30f * 4.0f - 1.0f) * 64.0f;
    CHECK_NEAR(sample.physical_x, expected_x, 1.0e-3);
    CHECK_NEAR(sample.physical_y, expected_y, 1.0e-3);

    // Anisotropy clamp: a non-zero clamp limits how far the level may fall
    // below the major axis, so it can only select a finer (or equal) mip than
    // the unclamped reduction.
    const asset::VtexResidency::CpuSample no_clamp =
        residency.sample_cpu(0.5f, 0.5f, 1.0f / 64.0f, 0.0f, 0.0f, 1.0f / 4096.0f, 0.0f);
    const asset::VtexResidency::CpuSample clamped =
        residency.sample_cpu(0.5f, 0.5f, 1.0f / 64.0f, 0.0f, 0.0f, 1.0f / 4096.0f, 3.0f);
    CHECK(clamped.mip_level <= no_clamp.mip_level);

    // Exact page/texel math for a resident page with no fallback.
    asset::VtexResidency direct;
    REQUIRE(direct.create(built.asset, config, &error));
    const u32 direct_page = built.asset.page_table_index(0, 2, 3);
    REQUIRE(direct.ingest_feedback(std::span<const u32>(&direct_page, 1), 0) == 1u);
    REQUIRE(direct.schedule(0, uploads));
    const asset::VtexResidency::CpuSample exact =
        direct.sample_cpu(0.55f, 0.80f, 1.0f / 512.0f, 0.0f, 0.0f, 1.0f / 512.0f, 0.0f);
    REQUIRE(exact.valid);
    CHECK(exact.direct);
    CHECK(exact.entry.region_x == 128u);
    const u32 direct_slot = direct.slot_for(direct_page);
    CHECK_NEAR(exact.physical_x, static_cast<f32>((direct_slot % 2u) * 128u) + (0.55f * 4.0f - 2.0f) * 128.0f,
               1.0e-3);
    CHECK_NEAR(exact.physical_y, static_cast<f32>((direct_slot / 2u) * 128u) + (0.80f * 4.0f - 3.0f) * 128.0f,
               1.0e-3);
}

TEST_CASE(vtex_anisotropy_ratio_and_tap_count) {
    const asset::VtexBuildResult built = build(256, 256);
    asset::VtexResidency residency;
    asset::VtexResidencyConfig config;
    config.atlas_slots = 8;
    config.budget_bytes = 8ull * asset::kVtexPageBytes;
    std::string error;
    REQUIRE(residency.create(built.asset, config, &error));

    const u32 tail = built.asset.page_table_index(built.asset.tail_mip, 0, 0);
    REQUIRE(residency.ingest_feedback(std::span<const u32>(&tail, 1), 0) == 1u);
    std::vector<asset::VtexUpload> uploads;
    REQUIRE(residency.schedule(0, uploads));

    const f32 one = 1.0f / 256.0f;
    // A 1:1 footprint takes one tap and lands on the isotropic path.
    const auto iso = residency.sample_cpu_aniso(0.3f, 0.3f, one, 0.0f, 0.0f, one, 3.0f, 8, true);
    CHECK(iso.tap_count == 1u);
    CHECK(!iso.enabled);
    CHECK_NEAR(iso.ratio, 1.0f, 1.0e-4);

    // 4:1 and 8:1 footprints take 4 and 8 taps.
    const auto four = residency.sample_cpu_aniso(0.3f, 0.3f, one, 0.0f, 0.0f, 4.0f * one, 3.0f, 8, true);
    CHECK(four.tap_count == 4u);
    CHECK(four.enabled);
    CHECK_NEAR(four.ratio, 4.0f, 1.0e-4);
    CHECK_NEAR(four.aniso_ratio, 4.0f, 1.0e-4);

    const auto eight = residency.sample_cpu_aniso(0.3f, 0.3f, one, 0.0f, 0.0f, 8.0f * one, 3.0f, 8, true);
    CHECK(eight.tap_count == 8u);
    CHECK_NEAR(eight.ratio, 8.0f, 1.0e-4);

    // The tap clamp: a 32:1 footprint with a 4-tap budget reports 4x.
    const auto clamped = residency.sample_cpu_aniso(0.3f, 0.3f, one, 0.0f, 0.0f, 32.0f * one, 2.0f, 4, true);
    CHECK(clamped.tap_count == 4u);
    CHECK_NEAR(clamped.ratio, 32.0f, 1.0e-3);
    CHECK_NEAR(clamped.aniso_ratio, 4.0f, 1.0e-4);
    CHECK_NEAR(clamped.lod, 3.0f, 1.0e-4); // major 5 - clamp 2
}

TEST_CASE(vtex_anisotropy_mip_pair_weights_and_disabled_parity) {
    const asset::VtexBuildResult built = build(256, 256);
    asset::VtexResidency residency;
    asset::VtexResidencyConfig config;
    config.atlas_slots = 8;
    config.budget_bytes = 8ull * asset::kVtexPageBytes;
    std::string error;
    REQUIRE(residency.create(built.asset, config, &error));

    const u32 pages[] = {built.asset.page_table_index(1, 0, 0),
                         built.asset.page_table_index(built.asset.tail_mip, 0, 0)};
    REQUIRE(residency.ingest_feedback(pages, 0) == 2u);
    std::vector<asset::VtexUpload> uploads;
    REQUIRE(residency.schedule(0, uploads));

    // major = 2^2.5 texels, minor = 2^0.5 texels: ratio 4, LOD 0.5 after the
    // 4x anisotropy offset. Both mips resolve through the resident parent/tail.
    const f32 major = std::exp2(2.5f) / 256.0f;
    const f32 minor = std::exp2(0.5f) / 256.0f;
    const auto sample =
        residency.sample_cpu_aniso(0.3f, 0.3f, major, 0.0f, 0.0f, minor, 3.0f, 8, true);
    REQUIRE(sample.valid);
    CHECK(sample.tap_count == 4u);
    CHECK(sample.mip_lower == 0u);
    CHECK(sample.mip_upper == 1u);
    CHECK_NEAR(sample.lod, 0.5f, 1.0e-4);
    CHECK_NEAR(sample.weight, 0.5f, 1.0e-4);
    for (u32 tap = 0; tap < sample.tap_count; ++tap) {
        CHECK(sample.taps[tap].lower.valid);
        CHECK(sample.taps[tap].upper.valid);
    }
    // The outer taps land on different texels than the centre taps, which is
    // what makes the multi-tap footprint anisotropic rather than a copy.
    CHECK(sample.taps[0].lower.physical_x != sample.taps[3].lower.physical_x);

    // Disabled parity: the anisotropic entry point returns exactly the
    // trilinear reference when the tap budget is one or enabled is false.
    const auto trilinear =
        residency.sample_cpu_trilinear(0.3f, 0.3f, major, 0.0f, 0.0f, minor, 3.0f);
    for (const bool enabled : {false, true}) {
        const auto off =
            residency.sample_cpu_aniso(0.3f, 0.3f, major, 0.0f, 0.0f, minor, 3.0f, 1, enabled);
        CHECK(off.tap_count == 1u);
        CHECK(off.lod == trilinear.lod);
        CHECK(off.mip_lower == trilinear.mip_lower);
        CHECK(off.mip_upper == trilinear.mip_upper);
        CHECK(off.weight == trilinear.weight);
        CHECK(off.taps[0].lower.page_index == trilinear.lower.page_index);
        CHECK(off.taps[0].upper.page_index == trilinear.upper.page_index);
    }
}

TEST_CASE(vtex_heat_map_colour_mapping) {
    const asset::VtexHeatColor missing = asset::vtex_heat_color(0u, 255u);
    CHECK(missing.r > missing.g);
    CHECK(missing.r > missing.b);

    const asset::VtexHeatColor fresh_direct =
        asset::vtex_heat_color(asset::kVtexEntryValid | asset::kVtexEntryDirect, 255u);
    const asset::VtexHeatColor stale_direct =
        asset::vtex_heat_color(asset::kVtexEntryValid | asset::kVtexEntryDirect, 0u);
    CHECK(fresh_direct.g > fresh_direct.r);
    CHECK(fresh_direct.g > stale_direct.g);
    CHECK(fresh_direct.b >= stale_direct.b);

    const asset::VtexHeatColor ancestor = asset::vtex_heat_color(asset::kVtexEntryValid, 200u);
    CHECK(ancestor.r > ancestor.g);
    CHECK(ancestor.g > ancestor.b);

    // Recency round-trips through the second page-table texel's alpha.
    asset::VtexPageTableEntry entry;
    entry.slot = 3;
    entry.region_x = 64;
    entry.region_y = 64;
    entry.flags = asset::kVtexEntryValid | asset::kVtexEntryDirect;
    entry.recency = 200;
    u8 packed[8]{};
    asset::pack_vtex_page_table_entry(entry, packed);
    CHECK(packed[7] == 200u);
}

TEST_CASE(vtex_astc_cook_and_validation) {
    const asset::CookedTexture astc_source =
        make_compressed_texture(256, 256, asset::TextureFormat::Astc4x4);
    asset::VtexBuildResult astc;
    std::string error;
    REQUIRE(asset::build_virtual_texture(astc_source, astc, &error));
    CHECK(astc.asset.format == asset::kVtexFormatAstc4x4);
    CHECK(astc.asset.valid());
    CHECK(asset::vtex_format_name(astc.asset.format) == std::string("astc4x4"));
    CHECK(astc.asset.page_count == build(256, 256).asset.page_count);
    CHECK(astc.bytes.size() == build(256, 256).bytes.size());
    CHECK(astc.asset.page_bytes(0).size() == asset::kVtexPageBytes);

    // Both codecs are accepted by the reader; anything else is rejected.
    asset::VirtualTextureAsset parsed;
    REQUIRE(asset::parse_virtual_texture(astc.bytes, parsed, &error));
    CHECK(parsed.format == asset::kVtexFormatAstc4x4);
    CHECK(parsed.page_table == astc.asset.page_table);

    CHECK(asset::vtex_format_valid(asset::kVtexFormatBc7));
    CHECK(asset::vtex_format_valid(asset::kVtexFormatAstc4x4));
    CHECK(!asset::vtex_format_valid(asset::kVtexFormatAstc4x4 + 1u));

    // ASTC 6x6 blocks do not tile a 128 px page; the builder must reject it.
    const asset::CookedTexture astc6 =
        make_compressed_texture(256, 256, asset::TextureFormat::Astc6x6);
    asset::VtexBuildResult rejected;
    CHECK(!asset::build_virtual_texture(astc6, rejected, &error));
}

TEST_CASE(vtex_astc_4k_cook_matches_bc7_layout) {
    const asset::VtexBuildResult bc7 = build(4096, 4096);
    const asset::VtexBuildResult astc = build_astc(4096, 4096);

    REQUIRE(bc7.asset.valid());
    REQUIRE(astc.asset.valid());
    CHECK(astc.asset.format == asset::kVtexFormatAstc4x4);
    CHECK(astc.asset.width == 4096u);
    CHECK(astc.asset.height == 4096u);
    CHECK(astc.asset.page_count == 1366u);
    CHECK(astc.asset.virtual_page_count == 1372u);
    CHECK(astc.asset.mip_count == 13u);
    CHECK(astc.asset.tail_mip == 6u);
    CHECK(astc.asset.page_size == 128u);
    // Both codecs use 4x4/16-byte blocks, so the container layout and every
    // page-table entry are identical; only the header format differs.
    CHECK(astc.bytes.size() == bc7.bytes.size());
    CHECK(astc.asset.page_table == bc7.asset.page_table);
    CHECK(astc.asset.pages.size() == bc7.asset.pages.size());

    asset::VirtualTextureAsset parsed;
    std::string error;
    REQUIRE(asset::parse_virtual_texture(astc.bytes, parsed, &error));
    CHECK(parsed.format == asset::kVtexFormatAstc4x4);
    CHECK(parsed.page_bytes(0).size() == asset::kVtexPageBytes);
    CHECK(parsed.pages.front().size == asset::kVtexPageBytes);
    CHECK(parsed.pages.front().offset % 64u == 0u);
    CHECK(parsed.pages.back().offset + parsed.pages.back().size == astc.bytes.size());

    // The tail page covers mip 6..12 and every level maps into it.
    const u32 tail_page = astc.asset.page_count - 1;
    for (u32 mip = astc.asset.tail_mip; mip < astc.asset.mip_count; ++mip) {
        CHECK(astc.asset.mips[mip].tail);
        CHECK(astc.asset.mips[mip].tail_page == tail_page);
        CHECK(astc.asset.page_table[astc.asset.page_table_index(mip, 0, 0)] == tail_page);
    }
    CHECK(astc.asset.pages[tail_page].tail == 1u);
}

TEST_CASE(vtex_manifest_prefers_astc_only_when_supported) {
    asset::ManifestAsset asset;
    asset::ProductInfo bc7_product;
    bc7_product.kind = asset::ProductKind::VirtualTexture;
    bc7_product.sub = asset::kVtexProductSubBc7;
    bc7_product.path = "vtex/demo.kvtex";
    asset.products.push_back(bc7_product);
    asset::ProductInfo astc_product;
    astc_product.kind = asset::ProductKind::VirtualTexture;
    astc_product.sub = asset::kVtexProductSubAstc4x4;
    astc_product.path = "vtex/demo.astc.kvtex";
    asset.products.push_back(astc_product);

    const asset::ProductInfo* capable = asset::find_virtual_texture_product(asset, true);
    REQUIRE(capable != nullptr);
    CHECK(capable->path == "vtex/demo.astc.kvtex");
    const asset::ProductInfo* fallback = asset::find_virtual_texture_product(asset, false);
    REQUIRE(fallback != nullptr);
    CHECK(fallback->path == "vtex/demo.kvtex");

    // An ASTC-only asset is still returned so the loader can report the codec
    // mismatch and try its own sibling fallback.
    asset.products.erase(asset.products.begin());
    const asset::ProductInfo* astc_only = asset::find_virtual_texture_product(asset, false);
    REQUIRE(astc_only != nullptr);
    CHECK(astc_only->path == "vtex/demo.astc.kvtex");

    asset.products.clear();
    CHECK(asset::find_virtual_texture_product(asset, false) == nullptr);
}
