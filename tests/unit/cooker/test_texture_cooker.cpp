#include "whale/asset/CookedTexture.h"
#include "whale/asset/Hash.h"
#include "whale/asset/Image.h"
#include "whale/asset/Manifest.h"
#include "whale/asset/VirtualTexture.h"
#include "whale/cooker/Cooker.h"
#include "test_framework.h"
#include "test_paths.h"

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wgnu-anonymous-struct"
#pragma clang diagnostic ignored "-Wnested-anon-types"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
#include <bc7decomp.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

namespace {

using namespace whale;

std::filesystem::path unique_directory(const char* label) {
    static u32 counter = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path() /
        ("whale_m16b_" + std::string(label) + "_" + std::to_string(stamp) + "_" + std::to_string(counter++));
    std::error_code code;
    std::filesystem::remove_all(directory, code);
    std::filesystem::create_directories(directory, code);
    return directory;
}

struct TemporaryDirectory {
    std::filesystem::path path;
    explicit TemporaryDirectory(const char* label) : path(unique_directory(label)) {}
    ~TemporaryDirectory() {
        std::error_code code;
        std::filesystem::remove_all(path, code);
    }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
};

std::filesystem::path data_directory() {
    return test::absolute_path(WHALE_TEST_COOK_DATA_DIR);
}

std::vector<u8> read_bytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamoff size = file.tellg();
    file.seekg(0, std::ios::beg);
    std::vector<u8> bytes(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
    }
    return bytes;
}

cooker::CookOptions options_for(const std::filesystem::path& manifest, const std::filesystem::path& output) {
    cooker::CookOptions options;
    options.manifest = manifest;
    options.output = output;
    return options;
}

asset::Image make_image(u32 width, u32 height, const std::vector<u8>& pixels) {
    asset::Image image;
    image.width = width;
    image.height = height;
    image.pixels = pixels;
    return image;
}

const asset::ManifestAsset* find_manifest_asset(const asset::CookedManifest& manifest,
                                                std::string_view name) {
    for (const asset::ManifestAsset& entry : manifest.assets) {
        if (entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

u8 bc4_value(const u8* block, u32 index) {
    const u8 high = block[0];
    const u8 low = block[1];
    if (index == 0) {
        return high;
    }
    if (index == 1) {
        return low;
    }
    if (high >= low) {
        const u32 high_weight = 8U - index;
        const u32 low_weight = index - 1U;
        return static_cast<u8>((high_weight * high + low_weight * low + 3U) / 7U);
    }
    if (index == 6) {
        return 0;
    }
    if (index == 7) {
        return 255;
    }
    const u32 high_weight = 6U - (index - 2U);
    const u32 low_weight = index - 2U;
    return static_cast<u8>((high_weight * high + low_weight * low + 2U) / 5U);
}

u8 bc4_decode(const u8* block, u32 texel) {
    u64 bits = 0;
    for (u32 byte = 0; byte < 6; ++byte) {
        bits |= static_cast<u64>(block[2 + byte]) << (byte * 8U);
    }
    const u32 index = static_cast<u32>((bits >> (texel * 3U)) & 7U);
    return bc4_value(block, index);
}

struct Vec3d {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

Vec3d normalize_direction(Vec3d value) {
    const double length = std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
    if (length <= 1.0e-9) {
        return {0.0, 0.0, 1.0};
    }
    return {value.x / length, value.y / length, value.z / length};
}

Vec3d pixel_normal(const u8* pixel) {
    return normalize_direction({static_cast<double>(pixel[0]) / 127.5 - 1.0,
                                static_cast<double>(pixel[1]) / 127.5 - 1.0,
                                static_cast<double>(pixel[2]) / 127.5 - 1.0});
}

} // namespace

TEST_CASE(cooker_cooks_texture_products) {
    TemporaryDirectory output("cook_textures");
    const cooker::CookResult result =
        cooker::cook(options_for(data_directory() / "texture-manifest.json", output.path));

    REQUIRE(result.ok);
    CHECK(result.cooked_assets == 3);
    CHECK(result.skipped_assets == 0);
    REQUIRE(result.order.size() == 3);
    CHECK(result.order[0] == "checker_rgba");
    CHECK(result.order[1] == "gradient_bc7");
    CHECK(result.order[2] == "normal_bc5");

    asset::CookedManifest manifest;
    std::string error;
    REQUIRE(asset::load_manifest(output.path / "manifest.whalebin", manifest, &error));
    CHECK(manifest.package == "m16-texture-test");
    REQUIRE(manifest.assets.size() == 3);

    const asset::ManifestAsset* checker = find_manifest_asset(manifest, "checker_rgba");
    REQUIRE(checker != nullptr);
    CHECK(checker->importer == "texture");
    REQUIRE(checker->products.size() == 1);
    CHECK(checker->products[0].kind == asset::ProductKind::Texture);
    CHECK(checker->products[0].sub == 0);
    CHECK(checker->products[0].path == "textures/checker_rgba.ktex");
    CHECK(checker->products[0].size == std::filesystem::file_size(output.path / checker->products[0].path));

    asset::CookedTexture texture;
    REQUIRE(asset::load_cooked_texture(output.path / checker->products[0].path, texture, &error));
    CHECK(texture.version_major == asset::kCookedTextureMajor);
    CHECK(texture.format == asset::TextureFormat::Rgba8);
    CHECK(texture.width == 256);
    CHECK(texture.height == 256);
    CHECK(texture.mips.size() == asset::texture_mip_count(256, 256));
    CHECK(texture.srgb());
    CHECK(!texture.normal_map());
    CHECK(texture.alpha_mode != asset::TextureAlphaMode::Mask);

    asset::Image source;
    REQUIRE(asset::load_image(data_directory() / "checker.png", source, &error));
    REQUIRE(texture.mips.size() == 9);
    CHECK(texture.mips.front().bytes == source.pixels);

    // Re-encoding a loaded product must reproduce the canonical bytes.
    const std::vector<u8> encoded = asset::encode_cooked_texture(texture, &error);
    CHECK(encoded == read_bytes(output.path / checker->products[0].path));

    const asset::ManifestAsset* gradient = find_manifest_asset(manifest, "gradient_bc7");
    REQUIRE(gradient != nullptr);
    REQUIRE(gradient->products.size() == 1);
    asset::CookedTexture bc7;
    REQUIRE(asset::load_cooked_texture(output.path / gradient->products[0].path, bc7, &error));
    CHECK(bc7.format == asset::TextureFormat::Bc7);
    CHECK(bc7.width == 32);
    CHECK(bc7.height == 32);
    CHECK(bc7.alpha_mode == asset::TextureAlphaMode::Straight);
    CHECK(bc7.srgb());
    CHECK(bc7.mips.size() == 6);
    for (const asset::CookedTextureMip& mip : bc7.mips) {
        u64 expected = 0;
        REQUIRE(asset::texture_mip_size(bc7.format, mip.width, mip.height, expected));
        CHECK(mip.bytes.size() == expected);
        CHECK(mip.row_pitch == asset::texture_row_pitch(bc7.format, mip.width));
        CHECK(mip.offset % asset::kCookedTextureMipAlignment == 0);
    }

    const asset::ManifestAsset* normal = find_manifest_asset(manifest, "normal_bc5");
    REQUIRE(normal != nullptr);
    asset::CookedTexture bc5;
    REQUIRE(asset::load_cooked_texture(output.path / normal->products[0].path, bc5, &error));
    CHECK(bc5.format == asset::TextureFormat::Bc5);
    CHECK(bc5.width == 32);
    CHECK(bc5.height == 32);
    CHECK(bc5.normal_map());
    CHECK(!bc5.srgb());
    CHECK(bc5.alpha_mode == asset::TextureAlphaMode::Opaque);
    CHECK(bc5.alpha_cutoff == 128);
}

TEST_CASE(texture_cooking_is_deterministic) {
    TemporaryDirectory first("texture_deterministic_a");
    TemporaryDirectory second("texture_deterministic_b");

    cooker::CookOptions first_options = options_for(data_directory() / "texture-manifest.json", first.path);
    first_options.force = true;
    cooker::CookOptions second_options = options_for(data_directory() / "texture-manifest.json", second.path);
    second_options.force = true;

    const cooker::CookResult a = cooker::cook(first_options);
    const cooker::CookResult b = cooker::cook(second_options);
    REQUIRE(a.ok);
    REQUIRE(b.ok);
    CHECK(a.manifest_hash == b.manifest_hash);
    CHECK(a.output_hash == b.output_hash);
    CHECK(read_bytes(first.path / "manifest.whalebin") == read_bytes(second.path / "manifest.whalebin"));
    for (const char* product :
         {"textures/checker_rgba.ktex", "textures/gradient_bc7.ktex", "textures/normal_bc5.ktex"}) {
        CHECK(read_bytes(first.path / product) == read_bytes(second.path / product));
    }
}

TEST_CASE(texture_cooking_is_incremental) {
    TemporaryDirectory output("texture_incremental");
    cooker::CookOptions options = options_for(data_directory() / "texture-manifest.json", output.path);

    const cooker::CookResult first = cooker::cook(options);
    REQUIRE(first.ok);
    CHECK(first.cooked_assets == 3);
    CHECK(first.skipped_assets == 0);

    const cooker::CookResult second = cooker::cook(options);
    REQUIRE(second.ok);
    CHECK(second.cooked_assets == 0);
    CHECK(second.skipped_assets == 3);
    CHECK(second.output_hash == first.output_hash);

    options.force = true;
    const cooker::CookResult third = cooker::cook(options);
    REQUIRE(third.ok);
    CHECK(third.cooked_assets == 3);
    CHECK(third.output_hash == first.output_hash);
}

TEST_CASE(texture_mip_generation_box_filters_and_sizes) {
    // 8x8 linear RGBA8 gradient: R = x * 32, G = y * 32. Every 2x2 box has an
    // exact average, so mip values are predictable without float tolerance.
    std::vector<u8> pixels(8 * 8 * 4);
    for (u32 y = 0; y < 8; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            u8* pixel = pixels.data() + (static_cast<usize>(y) * 8 + x) * 4;
            pixel[0] = static_cast<u8>(x * 32);
            pixel[1] = static_cast<u8>(y * 32);
            pixel[2] = 0;
            pixel[3] = 255;
        }
    }
    const asset::Image image = make_image(8, 8, pixels);

    cooker::TextureCookOptions options;
    options.srgb = false;
    options.alpha = cooker::TextureAlphaChoice::Opaque;

    asset::CookedTexture texture;
    std::string error;
    REQUIRE(cooker::cook_texture_from_image(image, asset::TextureFormat::Rgba8, options, texture, &error));
    REQUIRE(texture.mips.size() == 4);
    CHECK(texture.mips[0].width == 8 && texture.mips[0].height == 8);
    CHECK(texture.mips[1].width == 4 && texture.mips[1].height == 4);
    CHECK(texture.mips[2].width == 2 && texture.mips[2].height == 2);
    CHECK(texture.mips[3].width == 1 && texture.mips[3].height == 1);

    const u8* mip1 = texture.mips[1].bytes.data();
    CHECK(mip1[0] == 16 && mip1[1] == 16 && mip1[2] == 0 && mip1[3] == 255);
    CHECK(mip1[4] == 80 && mip1[5] == 16 && mip1[6] == 0);
    const u8* mip2 = texture.mips[2].bytes.data();
    CHECK(mip2[0] == 48 && mip2[1] == 48 && mip2[2] == 0 && mip2[3] == 255);
    CHECK(mip2[4] == 176 && mip2[5] == 48 && mip2[6] == 0);
    const u8* mip3 = texture.mips[3].bytes.data();
    CHECK(mip3[0] == 112 && mip3[1] == 112 && mip3[2] == 0 && mip3[3] == 255);

    // Limited mip chains stop where asked.
    options.mips = 2;
    asset::CookedTexture limited;
    REQUIRE(cooker::cook_texture_from_image(image, asset::TextureFormat::Rgba8, options, limited, &error));
    CHECK(limited.mips.size() == 2);
    CHECK(limited.mips[1].width == 4);

    // Non-power-of-two sizes still produce a complete chain.
    const asset::Image odd = make_image(5, 3, std::vector<u8>(5 * 3 * 4, 128));
    asset::CookedTexture odd_texture;
    options.mips = 0;
    REQUIRE(cooker::cook_texture_from_image(odd, asset::TextureFormat::Rgba8, options, odd_texture, &error));
    REQUIRE(odd_texture.mips.size() == 3);
    CHECK(odd_texture.mips[0].width == 5 && odd_texture.mips[0].height == 3);
    CHECK(odd_texture.mips[1].width == 2 && odd_texture.mips[1].height == 1);
    CHECK(odd_texture.mips[2].width == 1 && odd_texture.mips[2].height == 1);
}

TEST_CASE(texture_bc7_round_trips_through_the_decoder) {
    std::string error;
    asset::Image source;
    REQUIRE(asset::load_image(data_directory() / "gradient.png", source, &error));

    cooker::TextureCookOptions options;
    options.srgb = true;
    options.alpha = cooker::TextureAlphaChoice::Straight;

    asset::CookedTexture texture;
    REQUIRE(cooker::cook_texture_from_image(source, asset::TextureFormat::Bc7, options, texture, &error));
    REQUIRE(texture.mips.size() == 6);

    const asset::CookedTextureMip& mip = texture.mips.front();
    REQUIRE(mip.bytes.size() == 64 * 16);

    double total_error = 0.0;
    usize samples = 0;
    for (u32 block_y = 0; block_y < 8; ++block_y) {
        for (u32 block_x = 0; block_x < 8; ++block_x) {
            const u8* block = mip.bytes.data() + (block_y * 8 + block_x) * 16;
            bc7decomp::color_rgba decoded[16];
            REQUIRE(bc7decomp::unpack_bc7(block, decoded));
            for (u32 y = 0; y < 4; ++y) {
                for (u32 x = 0; x < 4; ++x) {
                    const u32 source_x = block_x * 4 + x;
                    const u32 source_y = block_y * 4 + y;
                    const u8* expected =
                        source.pixels.data() + (static_cast<usize>(source_y) * source.width + source_x) * 4;
                    const bc7decomp::color_rgba& actual = decoded[y * 4 + x];
                    for (u32 channel = 0; channel < 4; ++channel) {
                        total_error += std::abs(static_cast<int>(actual.m_comps[channel]) -
                                                static_cast<int>(expected[channel]));
                        ++samples;
                    }
                }
            }
        }
    }
    REQUIRE(samples != 0);
    const double mean_error = total_error / static_cast<double>(samples);
    CHECK(mean_error < 12.0);
}

TEST_CASE(texture_bc5_normal_map_round_trips) {
    std::string error;
    asset::Image source;
    REQUIRE(asset::load_image(data_directory() / "normal.png", source, &error));

    cooker::TextureCookOptions options;
    options.srgb = false;
    options.normal_map = true;
    options.alpha = cooker::TextureAlphaChoice::Opaque;

    asset::CookedTexture texture;
    REQUIRE(cooker::cook_texture_from_image(source, asset::TextureFormat::Bc5, options, texture, &error));
    CHECK(texture.normal_map());
    CHECK(!texture.srgb());
    REQUIRE(texture.mips.size() == 6);

    const asset::CookedTextureMip& mip = texture.mips.front();
    REQUIRE(mip.bytes.size() == 64 * 16);

    double dot_sum = 0.0;
    double worst = 1.0;
    for (u32 block_y = 0; block_y < 8; ++block_y) {
        for (u32 block_x = 0; block_x < 8; ++block_x) {
            const u8* block = mip.bytes.data() + (block_y * 8 + block_x) * 16;
            for (u32 y = 0; y < 4; ++y) {
                for (u32 x = 0; x < 4; ++x) {
                    const u32 texel = y * 4 + x;
                    const double decoded_x = static_cast<double>(bc4_decode(block, texel)) / 127.5 - 1.0;
                    const double decoded_y = static_cast<double>(bc4_decode(block + 8, texel)) / 127.5 - 1.0;
                    const double decoded_z =
                        std::sqrt(std::max(0.0, 1.0 - decoded_x * decoded_x - decoded_y * decoded_y));
                    const Vec3d decoded = normalize_direction({decoded_x, decoded_y, decoded_z});
                    const u32 source_x = block_x * 4 + x;
                    const u32 source_y = block_y * 4 + y;
                    const u8* expected =
                        source.pixels.data() + (static_cast<usize>(source_y) * source.width + source_x) * 4;
                    const Vec3d original = pixel_normal(expected);
                    const double dot =
                        decoded.x * original.x + decoded.y * original.y + decoded.z * original.z;
                    dot_sum += dot;
                    worst = std::min(worst, dot);
                }
            }
        }
    }
    const double mean_dot = dot_sum / (32.0 * 32.0);
    CHECK(mean_dot > 0.98);
    CHECK(worst > 0.90);
}

TEST_CASE(texture_alpha_modes_are_applied) {
    std::vector<u8> pixels = {
        255, 0,   0,   255, // red, opaque
        0,   255, 0,   0,   // green, transparent
        0,   0,   255, 255, // blue, opaque
        255, 255, 255, 0,   // white, transparent
    };
    const asset::Image image = make_image(2, 2, pixels);

    cooker::TextureCookOptions options;
    options.srgb = false;

    options.alpha = cooker::TextureAlphaChoice::Straight;
    asset::CookedTexture straight;
    std::string error;
    REQUIRE(cooker::cook_texture_from_image(image, asset::TextureFormat::Rgba8, options, straight, &error));
    CHECK(straight.alpha_mode == asset::TextureAlphaMode::Straight);
    REQUIRE(straight.mips.size() == 2);
    const u8* filtered = straight.mips[1].bytes.data();
    CHECK_NEAR(filtered[0], 127, 1); // red and blue survive; green and white have no coverage
    CHECK_NEAR(filtered[1], 0, 1);
    CHECK_NEAR(filtered[2], 128, 1);
    CHECK_NEAR(filtered[3], 128, 1);

    options.alpha = cooker::TextureAlphaChoice::Opaque;
    asset::CookedTexture opaque;
    REQUIRE(cooker::cook_texture_from_image(image, asset::TextureFormat::Rgba8, options, opaque, &error));
    CHECK(opaque.alpha_mode == asset::TextureAlphaMode::Opaque);
    CHECK(opaque.mips[0].bytes[3] == 255);
    CHECK(opaque.mips[0].bytes[7] == 255);

    std::vector<u8> mask_pixels(4 * 4 * 4, 255);
    for (usize index = 0; index < 16; ++index) {
        mask_pixels[index * 4 + 3] = index < 8 ? 30 : 220;
    }
    const asset::Image mask = make_image(4, 4, mask_pixels);
    options.alpha = cooker::TextureAlphaChoice::Mask;
    options.alpha_cutoff = 128;
    asset::CookedTexture masked;
    REQUIRE(cooker::cook_texture_from_image(mask, asset::TextureFormat::Rgba8, options, masked, &error));
    CHECK(masked.alpha_mode == asset::TextureAlphaMode::Mask);
    CHECK(masked.alpha_cutoff == 128);
    for (usize index = 0; index < 8; ++index) {
        CHECK(masked.mips[0].bytes[index * 4 + 3] == 0);
    }
    for (usize index = 8; index < 16; ++index) {
        CHECK(masked.mips[0].bytes[index * 4 + 3] == 255);
    }
}

TEST_CASE(cooked_texture_rejects_corrupt_input) {
    TemporaryDirectory output("texture_corrupt");
    const cooker::CookResult result =
        cooker::cook(options_for(data_directory() / "texture-manifest.json", output.path));
    REQUIRE(result.ok);

    const std::vector<u8> valid = read_bytes(output.path / "textures" / "checker_rgba.ktex");
    REQUIRE(valid.size() > asset::kCookedTextureHeaderSize);
    asset::CookedTexture texture;
    std::string error;

    CHECK(!asset::parse_cooked_texture(std::span<const u8>(valid).first(8), texture, &error));

    std::vector<u8> corrupt = valid;
    corrupt[0] ^= 0xFF;
    CHECK(!asset::parse_cooked_texture(corrupt, texture, &error));

    corrupt = valid;
    corrupt[4] = 99; // major
    CHECK(!asset::parse_cooked_texture(corrupt, texture, &error));

    corrupt = valid;
    corrupt[offsetof(asset::CookedTextureHeader, header_size)] = 64;
    CHECK(!asset::parse_cooked_texture(corrupt, texture, &error));

    corrupt = valid;
    corrupt[offsetof(asset::CookedTextureHeader, format)] = 0;
    CHECK(!asset::parse_cooked_texture(corrupt, texture, &error));

    corrupt = valid;
    corrupt[offsetof(asset::CookedTextureHeader, width)] = 0;
    corrupt[offsetof(asset::CookedTextureHeader, width) + 1] = 0;
    CHECK(!asset::parse_cooked_texture(corrupt, texture, &error));

    corrupt = valid;
    corrupt[offsetof(asset::CookedTextureHeader, mip_count)] = 0;
    CHECK(!asset::parse_cooked_texture(corrupt, texture, &error));

    corrupt = valid;
    corrupt[offsetof(asset::CookedTextureHeader, block_width)] = 4;
    CHECK(!asset::parse_cooked_texture(corrupt, texture, &error));

    corrupt = valid;
    corrupt[offsetof(asset::CookedTextureHeader, data_offset)] += 1; // misaligned
    CHECK(!asset::parse_cooked_texture(corrupt, texture, &error));

    const usize mip_table = asset::kCookedTextureHeaderSize;
    corrupt = valid;
    corrupt[mip_table + offsetof(asset::CookedTextureMipHeader, offset)] += 1; // misaligned
    CHECK(!asset::parse_cooked_texture(corrupt, texture, &error));

    corrupt = valid;
    corrupt[mip_table + offsetof(asset::CookedTextureMipHeader, size)] ^= 0x01;
    CHECK(!asset::parse_cooked_texture(corrupt, texture, &error));

    corrupt = valid;
    corrupt.pop_back();
    CHECK(!asset::parse_cooked_texture(corrupt, texture, &error));

    corrupt = valid;
    corrupt.back() ^= 0x01;
    CHECK(!asset::parse_cooked_texture(corrupt, texture, &error));

    // A BC7 product has block-aligned row pitches; a wrong pitch must fail.
    const std::vector<u8> bc7_bytes = read_bytes(output.path / "textures" / "gradient_bc7.ktex");
    REQUIRE(bc7_bytes.size() > mip_table);
    corrupt = bc7_bytes;
    corrupt[mip_table + offsetof(asset::CookedTextureMipHeader, row_pitch)] = 4;
    CHECK(!asset::parse_cooked_texture(corrupt, texture, &error));
}

TEST_CASE(texture_format_helpers_cover_mips_and_blocks) {
    CHECK(asset::texture_mip_count(1, 1) == 1);
    CHECK(asset::texture_mip_count(2, 2) == 2);
    CHECK(asset::texture_mip_count(8, 8) == 4);
    CHECK(asset::texture_mip_count(5, 3) == 3);
    CHECK(asset::texture_mip_count(256, 256) == 9);
    CHECK(asset::texture_mip_count(0, 8) == 0);

    CHECK(asset::texture_row_pitch(asset::TextureFormat::Rgba8, 5) == 20);
    CHECK(asset::texture_row_pitch(asset::TextureFormat::Bc7, 4) == 16);
    CHECK(asset::texture_row_pitch(asset::TextureFormat::Bc7, 5) == 32);
    CHECK(asset::texture_row_pitch(asset::TextureFormat::Bc5, 1) == 16);
    CHECK(asset::texture_row_pitch(asset::TextureFormat::Astc6x6, 7) == 32);

    u64 size = 0;
    REQUIRE(asset::texture_mip_size(asset::TextureFormat::Bc7, 5, 5, size));
    CHECK(size == 64);
    REQUIRE(asset::texture_mip_size(asset::TextureFormat::Bc5, 8, 8, size));
    CHECK(size == 64);
    REQUIRE(asset::texture_mip_size(asset::TextureFormat::Rgba8, 5, 3, size));
    CHECK(size == 60);
    CHECK(!asset::texture_mip_size(asset::TextureFormat::Rgba8, 0, 3, size));
}

TEST_CASE(texture_format_and_alpha_options_parse) {
    using cooker::TextureAlphaChoice;
    using cooker::TextureFormatChoice;

    TextureFormatChoice format{};
    CHECK(cooker::parse_texture_format_choice("auto", format));
    CHECK(format == TextureFormatChoice::Auto);
    CHECK(cooker::parse_texture_format_choice("bc7", format));
    CHECK(format == TextureFormatChoice::Bc7);
    CHECK(cooker::parse_texture_format_choice("astc6x6", format));
    CHECK(format == TextureFormatChoice::Astc6x6);
    CHECK(!cooker::parse_texture_format_choice("dxt5", format));

    TextureAlphaChoice alpha{};
    CHECK(cooker::parse_texture_alpha_choice("mask", alpha));
    CHECK(alpha == TextureAlphaChoice::Mask);
    CHECK(cooker::parse_texture_alpha_choice("premultiplied", alpha));
    CHECK(alpha == TextureAlphaChoice::Premultiplied);
    CHECK(!cooker::parse_texture_alpha_choice("cutout", alpha));

    asset::TextureFormat resolved = asset::TextureFormat::Rgba8;
    std::string error;
    REQUIRE(cooker::resolve_texture_format(TextureFormatChoice::Auto, true, "windows", resolved, &error));
    CHECK(resolved == asset::TextureFormat::Bc5);
    REQUIRE(cooker::resolve_texture_format(TextureFormatChoice::Auto, false, "windows", resolved, &error));
    CHECK(resolved == asset::TextureFormat::Bc7);
    REQUIRE(cooker::resolve_texture_format(TextureFormatChoice::Auto, false, "android", resolved, &error) ==
            cooker::astc_encoder_available());
    if (!cooker::astc_encoder_available()) {
        CHECK(error.find("ASTC") != std::string::npos);
        CHECK(!cooker::resolve_texture_format(TextureFormatChoice::Astc4x4, false, "windows", resolved,
                                              &error));
    } else {
        CHECK(resolved == asset::TextureFormat::Astc4x4);
        REQUIRE(
            cooker::resolve_texture_format(TextureFormatChoice::Astc6x6, false, "windows", resolved, &error));
        CHECK(resolved == asset::TextureFormat::Astc6x6);
    }
}

TEST_CASE(cooked_texture_file_layout_is_aligned_and_hashed) {
    TemporaryDirectory output("texture_layout");
    const cooker::CookResult result =
        cooker::cook(options_for(data_directory() / "texture-manifest.json", output.path));
    REQUIRE(result.ok);

    asset::CookedTexture texture;
    std::string error;
    REQUIRE(asset::load_cooked_texture(output.path / "textures" / "gradient_bc7.ktex", texture, &error));
    const u64 file_size = std::filesystem::file_size(output.path / "textures" / "gradient_bc7.ktex");
    CHECK(file_size % asset::kCookedTextureMipAlignment == 0);

    u64 previous_end =
        asset::kCookedTextureHeaderSize + texture.mips.size() * sizeof(asset::CookedTextureMipHeader);
    for (const asset::CookedTextureMip& mip : texture.mips) {
        CHECK(mip.offset >= previous_end);
        CHECK(mip.offset % asset::kCookedTextureMipAlignment == 0);
        previous_end = mip.offset + mip.bytes.size();
    }
    CHECK(previous_end <= file_size);

    // Payload hash covers the whole file with the stored hash zeroed.
    const std::vector<u8> bytes = read_bytes(output.path / "textures" / "gradient_bc7.ktex");
    REQUIRE(bytes.size() == file_size);
    asset::CookedTextureHeader header;
    std::memcpy(&header, bytes.data(), sizeof(header));
    asset::Hasher hasher;
    hasher.update(std::span<const u8>(bytes).first(offsetof(asset::CookedTextureHeader, payload_hash_hi)));
    const u8 zeros[16] = {};
    hasher.update(zeros);
    hasher.update(
        std::span<const u8>(bytes).subspan(offsetof(asset::CookedTextureHeader, payload_hash_hi) + 16));
    const asset::Hash128 expected = hasher.finish();
    CHECK(expected.hi == header.payload_hash_hi);
    CHECK(expected.lo == header.payload_hash_lo);
}

TEST_CASE(cooker_cooks_virtual_texture_product) {
    TemporaryDirectory directory("vtex_cook");
    {
        std::ofstream manifest(directory.path / "manifest.json", std::ios::binary);
        REQUIRE(manifest);
        manifest << R"({
  "package": "p1-vtex-test",
  "platform": "windows",
  "profile": "test",
  "assets": [
    {
      "name": "checker_vtex",
      "type": "texture",
      "source": "checker.png",
      "format": "bc7"
    }
  ]
})";
    }
    std::filesystem::copy_file(data_directory() / "checker.png", directory.path / "checker.png");

    cooker::CookOptions options;
    options.manifest = directory.path / "manifest.json";
    options.output = directory.path / "out";
    options.virtual_textures = true;
    const cooker::CookResult result = cooker::cook(options);
    REQUIRE(result.ok);
    CHECK(result.cooked_assets == 1);

    asset::CookedManifest manifest;
    std::string error;
    REQUIRE(asset::load_manifest(options.output / "manifest.whalebin", manifest, &error));
    const asset::ManifestAsset* asset_record = find_manifest_asset(manifest, "checker_vtex");
    REQUIRE(asset_record != nullptr);
    CHECK((asset_record->flags & asset::kManifestAssetFlagVirtualTexture) != 0);
    REQUIRE(asset_record->products.size() == 2);
    CHECK(asset_record->products[0].kind == asset::ProductKind::Texture);
    CHECK(asset_record->products[1].kind == asset::ProductKind::VirtualTexture);
    CHECK(asset_record->products[1].path == "vtex/checker_vtex.kvtex");

    asset::VirtualTextureAsset vtex;
    REQUIRE(asset::load_virtual_texture(options.output / asset_record->products[1].path, vtex, &error));
    CHECK(vtex.width == 256u);
    CHECK(vtex.height == 256u);
    CHECK(vtex.mip_count == asset::texture_mip_count(256, 256));
    CHECK(vtex.page_size == asset::kVtexPageSize);
    REQUIRE(!vtex.mips.empty());
    CHECK(vtex.mips.front().pages_x == 2u);
    CHECK(vtex.page_count == 6u); // four mip-0 pages, one mip-1 page, one tail
    CHECK(vtex.page_table.size() == 12u); // 4 + 1 + seven tail levels
}
