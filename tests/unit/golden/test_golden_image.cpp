#include "whale/golden/Image.h"
#include "test_framework.h"
#include "test_paths.h"

#include <filesystem>
#include <string>

namespace {

whale::golden::Image make_image(whale::u32 width, whale::u32 height, whale::u8 seed = 0) {
    whale::golden::Image image;
    image.width = width;
    image.height = height;
    image.rgba.resize(static_cast<whale::usize>(width) * height * 4);
    for (whale::u32 y = 0; y < height; ++y) {
        for (whale::u32 x = 0; x < width; ++x) {
            const whale::usize offset = (static_cast<whale::usize>(y) * width + x) * 4;
            image.rgba[offset + 0] = static_cast<whale::u8>(x * 37 + y * 11 + seed);
            image.rgba[offset + 1] = static_cast<whale::u8>(x * 13 + y * 29 + seed);
            image.rgba[offset + 2] = static_cast<whale::u8>(x * 7 + y * 53 + seed);
            image.rgba[offset + 3] = 255;
        }
    }
    return image;
}

std::filesystem::path temporary_path(const char* name) {
    return test::process_temp_directory("whale_golden_tests") / name;
}

} // namespace

TEST_CASE(golden_identical_images_pass) {
    const whale::golden::Image image = make_image(16, 12);
    const whale::golden::CompareResult result = whale::golden::compare(image, image);
    CHECK(result.passed);
    CHECK(result.bad_pixels == 0);
    CHECK(result.max_channel_delta == 0);
    CHECK_NEAR(result.ssim, 1.0, 1e-9);
}

TEST_CASE(golden_tolerance_ignores_small_deltas) {
    const whale::golden::Image reference = make_image(16, 12);
    whale::golden::Image actual = reference;
    for (whale::usize index = 0; index < actual.rgba.size(); index += 4) {
        for (whale::usize channel = 0; channel < 3; ++channel) {
            const whale::u8 value = actual.rgba[index + channel];
            actual.rgba[index + channel] =
                value >= 3 ? static_cast<whale::u8>(value - 2) : static_cast<whale::u8>(value + 2);
        }
    }

    whale::golden::CompareOptions options;
    options.channel_tolerance = 2;
    options.min_ssim = 0.0;
    const whale::golden::CompareResult result = whale::golden::compare(reference, actual, options);
    CHECK(result.passed);
    CHECK(result.bad_pixels == 0);
    CHECK(result.max_channel_delta == 2);
}

TEST_CASE(golden_large_delta_fails_and_builds_diff) {
    const whale::golden::Image reference = make_image(16, 12);
    whale::golden::Image actual = reference;
    const whale::usize offset = (static_cast<whale::usize>(5) * actual.width + 7) * 4;
    actual.rgba[offset + 1] = 250;

    whale::golden::CompareOptions options;
    options.channel_tolerance = 2;
    options.max_bad_pixel_ratio = 0.0;
    options.min_ssim = 0.0;
    const whale::golden::CompareResult result = whale::golden::compare(reference, actual, options);
    CHECK(!result.passed);
    CHECK(result.bad_pixels == 1);
    CHECK(result.diff_rgba.size() == actual.rgba.size());
    CHECK(result.diff_rgba[offset + 0] == 255);
    CHECK(result.diff_rgba[offset + 1] == 0);
}

TEST_CASE(golden_ssim_detects_inverted_contrast) {
    whale::golden::Image reference = make_image(32, 32);
    whale::golden::Image actual = reference;
    for (whale::usize index = 0; index < actual.rgba.size(); index += 4) {
        actual.rgba[index + 0] = static_cast<whale::u8>(255 - actual.rgba[index + 0]);
        actual.rgba[index + 1] = static_cast<whale::u8>(255 - actual.rgba[index + 1]);
        actual.rgba[index + 2] = static_cast<whale::u8>(255 - actual.rgba[index + 2]);
    }

    whale::golden::CompareOptions options;
    options.channel_tolerance = 255;
    options.max_bad_pixel_ratio = 1.0;
    options.min_ssim = 0.9;
    const whale::golden::CompareResult result = whale::golden::compare(reference, actual, options);
    CHECK(!result.passed);
    CHECK(result.ssim < 0.9);
}

TEST_CASE(golden_dimension_mismatch_fails) {
    const whale::golden::Image reference = make_image(8, 8);
    const whale::golden::Image actual = make_image(8, 7);
    const whale::golden::CompareResult result = whale::golden::compare(reference, actual);
    CHECK(!result.passed);
}

TEST_CASE(golden_png_round_trip_and_flip) {
    const whale::golden::Image image = make_image(9, 5);
    const std::filesystem::path path = temporary_path("roundtrip.png");
    std::string error;
    REQUIRE(whale::golden::write_png(path, image.width, image.height, image.rgba, false, &error));

    whale::golden::Image decoded;
    REQUIRE(whale::golden::load_png(path, decoded, &error));
    CHECK(decoded.width == image.width);
    CHECK(decoded.height == image.height);
    CHECK(decoded.rgba == image.rgba);

    const std::filesystem::path flipped_path = temporary_path("flipped.png");
    REQUIRE(whale::golden::write_png(flipped_path, image.width, image.height, image.rgba, true, &error));
    whale::golden::Image flipped;
    REQUIRE(whale::golden::load_png(flipped_path, flipped, &error));
    const whale::usize top_row = 0;
    const whale::usize bottom_row = static_cast<whale::usize>(image.height - 1) * image.width * 4;
    for (whale::u32 x = 0; x < image.width; ++x) {
        CHECK(flipped.rgba[top_row + static_cast<whale::usize>(x) * 4 + 0] ==
              image.rgba[bottom_row + static_cast<whale::usize>(x) * 4 + 0]);
    }

    std::error_code code;
    std::filesystem::remove(path, code);
    std::filesystem::remove(flipped_path, code);
}
