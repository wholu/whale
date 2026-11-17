// Perceptual gate metrics: identical pairs, shifted content, uniform exposure
// changes, transparency, temporal flicker, localized ghosting, and degenerate
// inputs. The synthetic images keep the expected values computable by hand.

#include "whale/golden/Image.h"
#include "test_framework.h"

#include <cmath>
#include <limits>
#include <vector>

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

whale::golden::Image make_solid(whale::u32 width, whale::u32 height, whale::u8 value) {
    whale::golden::Image image;
    image.width = width;
    image.height = height;
    image.rgba.assign(static_cast<whale::usize>(width) * height * 4, value);
    for (whale::usize index = 3; index < image.rgba.size(); index += 4) {
        image.rgba[index] = 255;
    }
    return image;
}

void fill_rect(whale::golden::Image& image, whale::u32 x0, whale::u32 y0, whale::u32 width, whale::u32 height,
               whale::u8 value) {
    for (whale::u32 y = y0; y < y0 + height; ++y) {
        for (whale::u32 x = x0; x < x0 + width; ++x) {
            const whale::usize offset = (static_cast<whale::usize>(y) * image.width + x) * 4;
            image.rgba[offset + 0] = value;
            image.rgba[offset + 1] = value;
            image.rgba[offset + 2] = value;
            image.rgba[offset + 3] = 255;
        }
    }
}

whale::f64 srgb_to_linear(whale::u8 value) {
    const whale::f64 encoded = static_cast<whale::f64>(value) / 255.0;
    return encoded <= 0.04045 ? encoded / 12.92 : std::pow((encoded + 0.055) / 1.055, 2.4);
}

} // namespace

TEST_CASE(visual_identical_images_pass) {
    const whale::golden::Image image = make_image(32, 24);
    const whale::golden::CompareResult result = whale::golden::compare(image, image);
    CHECK(result.passed);
    CHECK(result.mae == 0.0);
    CHECK(result.ghost_pixels == 0);
    CHECK(result.ghost_ratio == 0.0);
    CHECK_NEAR(result.ssim, 1.0, 1e-9);
}

TEST_CASE(visual_one_pixel_shift_fails_structure) {
    const whale::golden::Image reference = make_image(32, 32);
    whale::golden::Image actual = reference;
    for (whale::u32 y = 0; y < actual.height; ++y) {
        const whale::usize row = static_cast<whale::usize>(y) * actual.width * 4;
        for (whale::u32 x = actual.width - 1; x > 0; --x) {
            for (whale::u32 channel = 0; channel < 3; ++channel) {
                actual.rgba[row + static_cast<whale::usize>(x) * 4 + channel] =
                    reference.rgba[row + static_cast<whale::usize>(x - 1) * 4 + channel];
            }
        }
    }

    whale::golden::CompareOptions options;
    const whale::golden::CompareResult result = whale::golden::compare(reference, actual, options);
    CHECK(result.mae > 0.0);
    CHECK(result.ssim < 0.999);
    CHECK(!std::isnan(whale::golden::ghost_metric(reference, actual)));
}

TEST_CASE(visual_uniform_brightness_delta_is_not_ghosting) {
    const whale::golden::Image reference = make_solid(24, 18, 100);
    whale::golden::Image actual = reference;
    for (whale::usize index = 0; index < actual.rgba.size(); index += 4) {
        for (whale::usize channel = 0; channel < 3; ++channel) {
            actual.rgba[index + channel] = static_cast<whale::u8>(actual.rgba[index + channel] + 8);
        }
    }

    const whale::golden::CompareResult result = whale::golden::compare(reference, actual);
    CHECK(result.mae > 0.0);
    // Every pixel carries the same error, so nothing exceeds twice the static MAE.
    CHECK(result.ghost_pixels == 0);
    CHECK(result.ghost_ratio == 0.0);
    CHECK(result.ssim > 0.9);
}

TEST_CASE(visual_half_transparent_overlay_is_uniform_error) {
    const whale::golden::Image reference = make_solid(16, 16, 0);
    whale::golden::Image actual = reference;
    // 50% white over black in display encoding is 128 for every channel.
    for (whale::usize index = 0; index < actual.rgba.size(); index += 4) {
        actual.rgba[index + 0] = 128;
        actual.rgba[index + 1] = 128;
        actual.rgba[index + 2] = 128;
    }

    const whale::golden::CompareResult result = whale::golden::compare(reference, actual);
    CHECK_NEAR(result.mae, srgb_to_linear(128), 1e-9);
    CHECK(result.ghost_pixels == 0);
}

TEST_CASE(visual_flicker_sequence) {
    const whale::golden::Image black = make_solid(16, 16, 0);
    const whale::golden::Image white = make_solid(16, 16, 255);
    const std::vector<whale::golden::Image> flashing{black, white, black};
    CHECK_NEAR(whale::golden::flicker_metric(flashing), 1.0, 1e-9);

    const std::vector<whale::golden::Image> still{black, black, black};
    CHECK(whale::golden::flicker_metric(still) == 0.0);

    whale::golden::Image dim = black;
    for (whale::usize index = 0; index < dim.rgba.size(); index += 4) {
        dim.rgba[index + 0] = 2;
        dim.rgba[index + 1] = 2;
        dim.rgba[index + 2] = 2;
    }
    const std::vector<whale::golden::Image> subtle{black, dim, black};
    const whale::f64 flicker = whale::golden::flicker_metric(subtle);
    CHECK(flicker > 0.0);
    CHECK_NEAR(flicker, srgb_to_linear(2), 1e-9);
}

TEST_CASE(visual_ghosting_sprite) {
    const whale::golden::Image background = make_solid(64, 64, 128);
    whale::golden::Image reference = background;
    whale::golden::Image actual = background;
    fill_rect(reference, 4, 4, 8, 8, 255);
    fill_rect(actual, 24, 4, 8, 8, 255);

    const whale::f64 ratio = whale::golden::ghost_metric(reference, actual);
    // Two disjoint 8x8 sprites on 64x64: 128/4096.
    CHECK_NEAR(ratio, 128.0 / 4096.0, 1e-9);

    const whale::golden::CompareResult result = whale::golden::compare(reference, actual);
    CHECK_NEAR(result.ghost_ratio, 128.0 / 4096.0, 1e-9);
    CHECK(result.ghost_pixels == 128);
}

TEST_CASE(visual_invalid_inputs_are_nan_or_fail) {
    const whale::golden::Image valid = make_image(8, 8);
    const whale::golden::Image mismatched = make_image(8, 7);
    const whale::golden::Image empty;

    const std::vector<whale::golden::Image> none;
    CHECK(std::isnan(whale::golden::flicker_metric(none)));
    const std::vector<whale::golden::Image> single{valid};
    CHECK(std::isnan(whale::golden::flicker_metric(single)));
    const std::vector<whale::golden::Image> bad_sequence{valid, mismatched};
    CHECK(std::isnan(whale::golden::flicker_metric(bad_sequence)));
    const std::vector<whale::golden::Image> empty_sequence{valid, empty};
    CHECK(std::isnan(whale::golden::flicker_metric(empty_sequence)));

    CHECK(std::isnan(whale::golden::ghost_metric(valid, mismatched)));
    CHECK(std::isnan(whale::golden::ghost_metric(empty, empty)));
    CHECK(std::isnan(whale::golden::ghost_metric(valid, valid, std::numeric_limits<whale::f64>::quiet_NaN())));
    CHECK(std::isnan(whale::golden::ghost_metric(valid, valid, 0.0)));

    CHECK(!whale::golden::compare(empty, empty).passed);
    CHECK(!whale::golden::compare(valid, mismatched).passed);

    whale::golden::CompareOptions poisoned;
    poisoned.max_bad_pixel_ratio = std::numeric_limits<whale::f64>::quiet_NaN();
    CHECK(!whale::golden::compare(valid, valid, poisoned).passed);
}
