#include "whale/golden/Image.h"

#include "whale/asset/Image.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

// stb_image_write has no other implementation in the engine, so this is the single
// definition. Decoding uses whale_asset's stb_image implementation instead of pulling
// in a second copy here. Suppress aggregate-initializer warnings in the third party.
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace whale::golden {
namespace {

void set_error(std::string* error, const char* message) {
    if (error != nullptr) {
        *error = message;
    }
}

[[nodiscard]] bool ensure_parent_directory(const std::filesystem::path& path) {
    const std::filesystem::path parent = path.parent_path();
    if (parent.empty()) {
        return true;
    }
    std::error_code code;
    std::filesystem::create_directories(parent, code);
    return !code;
}

[[nodiscard]] f64 luma(const u8* rgba) {
    return 0.2126 * static_cast<f64>(rgba[0]) + 0.7152 * static_cast<f64>(rgba[1]) +
           0.0722 * static_cast<f64>(rgba[2]);
}

// Display-encoded 8-bit values converted to linear light once, so the metric
// does not depend on a pow() per pixel.
[[nodiscard]] f64 srgb_to_linear(u8 value) {
    static const std::array<f64, 256> table = [] {
        std::array<f64, 256> values{};
        for (usize index = 0; index < values.size(); ++index) {
            const f64 encoded = static_cast<f64>(index) / 255.0;
            values[index] = encoded <= 0.04045 ? encoded / 12.92 : std::pow((encoded + 0.055) / 1.055, 2.4);
        }
        return values;
    }();
    return table[value];
}

// Mean absolute per-channel error, in linear display space normalized to [0, 1].
[[nodiscard]] f64 linear_pixel_error(const u8* reference, const u8* actual) {
    f64 total = 0.0;
    for (u32 channel = 0; channel < 3; ++channel) {
        total += std::abs(srgb_to_linear(reference[channel]) - srgb_to_linear(actual[channel]));
    }
    return total / 3.0;
}

struct IntegralImage {
    u32 width = 0;
    u32 height = 0;
    std::vector<f64> values;

    void build(const std::vector<f64>& source, u32 source_width, u32 source_height) {
        width = source_width + 1;
        height = source_height + 1;
        values.assign(static_cast<usize>(width) * height, 0.0);
        for (u32 y = 0; y < source_height; ++y) {
            f64 row_sum = 0.0;
            for (u32 x = 0; x < source_width; ++x) {
                row_sum += source[static_cast<usize>(y) * source_width + x];
                values[static_cast<usize>(y + 1) * width + (x + 1)] =
                    values[static_cast<usize>(y) * width + (x + 1)] + row_sum;
            }
        }
    }

    [[nodiscard]] f64 sum(u32 x0, u32 y0, u32 x1, u32 y1) const {
        const f64 a = values[static_cast<usize>(y0) * width + x0];
        const f64 b = values[static_cast<usize>(y0) * width + x1];
        const f64 c = values[static_cast<usize>(y1) * width + x0];
        const f64 d = values[static_cast<usize>(y1) * width + x1];
        return d - b - c + a;
    }
};

[[nodiscard]] f64 windowed_ssim(const std::vector<f64>& reference_luma, const std::vector<f64>& actual_luma,
                                u32 width, u32 height, u32 window_size) {
    if (width == 0 || height == 0) {
        return 0.0;
    }
    const u32 window = std::max(1u, std::min(window_size, std::min(width, height)));
    const usize count = static_cast<usize>(width) * height;

    std::vector<f64> reference_squared(count);
    std::vector<f64> actual_squared(count);
    std::vector<f64> cross(count);
    for (usize index = 0; index < count; ++index) {
        reference_squared[index] = reference_luma[index] * reference_luma[index];
        actual_squared[index] = actual_luma[index] * actual_luma[index];
        cross[index] = reference_luma[index] * actual_luma[index];
    }

    IntegralImage reference_sum;
    IntegralImage actual_sum;
    IntegralImage reference_sq_sum;
    IntegralImage actual_sq_sum;
    IntegralImage cross_sum;
    reference_sum.build(reference_luma, width, height);
    actual_sum.build(actual_luma, width, height);
    reference_sq_sum.build(reference_squared, width, height);
    actual_sq_sum.build(actual_squared, width, height);
    cross_sum.build(cross, width, height);

    constexpr f64 kC1 = (0.01 * 255.0) * (0.01 * 255.0);
    constexpr f64 kC2 = (0.03 * 255.0) * (0.03 * 255.0);
    const f64 samples = static_cast<f64>(window) * static_cast<f64>(window);

    const u32 step = std::max(1u, window / 2);
    f64 total = 0.0;
    u64 windows = 0;
    for (u32 y = 0; y + window <= height; y += step) {
        for (u32 x = 0; x + window <= width; x += step) {
            const f64 s1 = reference_sum.sum(x, y, x + window, y + window);
            const f64 s2 = actual_sum.sum(x, y, x + window, y + window);
            const f64 sq1 = reference_sq_sum.sum(x, y, x + window, y + window);
            const f64 sq2 = actual_sq_sum.sum(x, y, x + window, y + window);
            const f64 sc = cross_sum.sum(x, y, x + window, y + window);

            const f64 mu1 = s1 / samples;
            const f64 mu2 = s2 / samples;
            const f64 var1 = std::max(0.0, sq1 / samples - mu1 * mu1);
            const f64 var2 = std::max(0.0, sq2 / samples - mu2 * mu2);
            const f64 covariance = sc / samples - mu1 * mu2;

            const f64 numerator = (2.0 * mu1 * mu2 + kC1) * (2.0 * covariance + kC2);
            const f64 denominator = (mu1 * mu1 + mu2 * mu2 + kC1) * (var1 + var2 + kC2);
            if (denominator > 0.0) {
                total += numerator / denominator;
            } else {
                total += 1.0;
            }
            ++windows;
        }
    }
    return windows == 0 ? 1.0 : total / static_cast<f64>(windows);
}

} // namespace

bool load_png(const std::filesystem::path& path, Image& image, std::string* error) {
    whale::asset::Image decoded;
    if (!whale::asset::load_image(path, decoded, error) || !decoded.valid()) {
        if (error != nullptr && error->empty()) {
            *error = "decoded image has no pixels";
        }
        return false;
    }

    image.width = decoded.width;
    image.height = decoded.height;
    image.rgba = std::move(decoded.pixels);
    if (!image.valid()) {
        set_error(error, "decoded image has an invalid size");
        return false;
    }
    return true;
}

bool write_png(const std::filesystem::path& path, u32 width, u32 height, std::span<const u8> rgba,
               bool flip_vertical, std::string* error) {
    if (width == 0 || height == 0 ||
        rgba.size() != static_cast<usize>(width) * static_cast<usize>(height) * 4) {
        set_error(error, "invalid RGBA image size");
        return false;
    }
    if (!ensure_parent_directory(path)) {
        set_error(error, "failed to create the output directory");
        return false;
    }

    std::vector<u8> flipped;
    const u8* pixels = rgba.data();
    if (flip_vertical) {
        const usize row_size = static_cast<usize>(width) * 4;
        flipped.resize(rgba.size());
        for (u32 row = 0; row < height; ++row) {
            const u32 source_row = height - 1 - row;
            std::memcpy(flipped.data() + static_cast<usize>(row) * row_size,
                        rgba.data() + static_cast<usize>(source_row) * row_size, row_size);
        }
        pixels = flipped.data();
    }

    const int stride = static_cast<int>(width) * 4;
    if (!stbi_write_png(path.string().c_str(), static_cast<int>(width), static_cast<int>(height), 4, pixels,
                        stride)) {
        set_error(error, "stb_image_write failed");
        return false;
    }
    return true;
}

CompareResult compare(const Image& reference, const Image& actual, const CompareOptions& options) {
    CompareResult result;
    result.width = reference.width;
    result.height = reference.height;
    if (!reference.valid() || !actual.valid()) {
        return result;
    }
    if (reference.width != actual.width || reference.height != actual.height) {
        return result;
    }

    const usize pixels = static_cast<usize>(reference.width) * reference.height;
    result.pixel_count = pixels;
    result.diff_rgba.resize(pixels * 4);
    std::vector<f64> reference_luma(pixels);
    std::vector<f64> actual_luma(pixels);

    f64 total_error = 0.0;
    for (usize index = 0; index < pixels; ++index) {
        const u8* ref = reference.rgba.data() + index * 4;
        const u8* cur = actual.rgba.data() + index * 4;
        u32 max_delta = 0;
        for (u32 channel = 0; channel < 3; ++channel) {
            const u32 delta =
                static_cast<u32>(std::abs(static_cast<int>(ref[channel]) - static_cast<int>(cur[channel])));
            max_delta = std::max(max_delta, delta);
            total_error += static_cast<f64>(delta);
        }
        result.max_channel_delta = std::max(result.max_channel_delta, max_delta);

        const bool bad = max_delta > options.channel_tolerance;
        if (bad) {
            ++result.bad_pixels;
        }
        const f64 reference_luminance = luma(ref);
        const f64 actual_luminance = luma(cur);
        reference_luma[index] = reference_luminance;
        actual_luma[index] = actual_luminance;

        u8* out = result.diff_rgba.data() + index * 4;
        if (bad) {
            out[0] = 255;
            out[1] = 0;
            out[2] = 0;
            out[3] = 255;
        } else {
            // Dim reference luminance plus an amplified (blue) delta ramp so small
            // tolerated changes remain visible without being mistaken for failures.
            const u8 gray = static_cast<u8>(std::min(255.0, reference_luminance * 0.35));
            out[0] = gray;
            out[1] = gray;
            out[2] = static_cast<u8>(std::min(255u, max_delta * 24u));
            out[3] = 255;
        }
    }

    result.mean_abs_error = total_error / (static_cast<f64>(pixels) * 3.0);
    f64 linear_total = 0.0;
    for (usize index = 0; index < pixels; ++index) {
        linear_total += linear_pixel_error(reference.rgba.data() + index * 4, actual.rgba.data() + index * 4);
    }
    result.mae = linear_total / static_cast<f64>(pixels);

    const f64 ghost_threshold = options.ghost_threshold;
    if (std::isfinite(ghost_threshold) && ghost_threshold > 0.0 && result.mae > 0.0) {
        const f64 ghost_limit = ghost_threshold * result.mae;
        for (usize index = 0; index < pixels; ++index) {
            const f64 error =
                linear_pixel_error(reference.rgba.data() + index * 4, actual.rgba.data() + index * 4);
            if (error > ghost_limit) {
                ++result.ghost_pixels;
            }
        }
    }
    result.ghost_ratio = static_cast<f64>(result.ghost_pixels) / static_cast<f64>(pixels);
    result.bad_pixel_ratio = static_cast<f64>(result.bad_pixels) / static_cast<f64>(pixels);
    result.ssim = options.min_ssim > 0.0 ? windowed_ssim(reference_luma, actual_luma, reference.width,
                                                         reference.height, options.window_size)
                                         : 1.0;

    const bool pixels_ok = result.bad_pixel_ratio <= options.max_bad_pixel_ratio;
    const bool structure_ok = options.min_ssim <= 0.0 || result.ssim >= options.min_ssim;
    const bool ghost_enabled = std::isfinite(options.max_ghost_ratio) && options.max_ghost_ratio < 1.0;
    const bool ghost_ok = !ghost_enabled || result.ghost_ratio <= options.max_ghost_ratio;
    result.passed = pixels_ok && structure_ok && ghost_ok;
    return result;
}

f64 flicker_metric(std::span<const Image> frames) {
    constexpr f64 kInvalid = std::numeric_limits<f64>::quiet_NaN();
    if (frames.size() < 2) {
        return kInvalid;
    }
    const Image& first = frames.front();
    if (!first.valid()) {
        return kInvalid;
    }
    for (usize index = 1; index < frames.size(); ++index) {
        if (!frames[index].valid() || frames[index].width != first.width ||
            frames[index].height != first.height) {
            return kInvalid;
        }
    }

    const usize pixels = static_cast<usize>(first.width) * first.height;
    f64 total = 0.0;
    for (usize frame = 1; frame < frames.size(); ++frame) {
        const Image& previous = frames[frame - 1];
        const Image& current = frames[frame];
        for (usize index = 0; index < pixels; ++index) {
            total += linear_pixel_error(previous.rgba.data() + index * 4, current.rgba.data() + index * 4);
        }
    }
    return total / (static_cast<f64>(pixels) * static_cast<f64>(frames.size() - 1));
}

f64 ghost_metric(const Image& reference, const Image& actual, f64 threshold) {
    constexpr f64 kInvalid = std::numeric_limits<f64>::quiet_NaN();
    if (!reference.valid() || !actual.valid() || reference.width != actual.width ||
        reference.height != actual.height || !std::isfinite(threshold) || threshold <= 0.0) {
        return kInvalid;
    }
    const usize pixels = static_cast<usize>(reference.width) * reference.height;
    f64 total = 0.0;
    for (usize index = 0; index < pixels; ++index) {
        total += linear_pixel_error(reference.rgba.data() + index * 4, actual.rgba.data() + index * 4);
    }
    const f64 static_mae = total / static_cast<f64>(pixels);
    if (static_mae <= 0.0) {
        return 0.0;
    }
    const f64 limit = threshold * static_mae;
    u64 ghosts = 0;
    for (usize index = 0; index < pixels; ++index) {
        const f64 error =
            linear_pixel_error(reference.rgba.data() + index * 4, actual.rgba.data() + index * 4);
        if (error > limit) {
            ++ghosts;
        }
    }
    return static_cast<f64>(ghosts) / static_cast<f64>(pixels);
}

bool write_diff_png(const std::filesystem::path& path, const CompareResult& result, std::string* error) {
    if (result.diff_rgba.empty()) {
        set_error(error, "compare result has no diff image");
        return false;
    }
    return write_png(path, result.width, result.height, result.diff_rgba, false, error);
}

std::string format_report(const CompareResult& result, const CompareOptions& options) {
    char buffer[768];
    std::snprintf(buffer, sizeof(buffer),
                  "%s: %ux%u, %llu bad pixel(s) / %llu (%.4f%% > %u LSB, limit %.4f%%), "
                  "max delta %u, MAE %.6f linear (%.4f LSB), SSIM %.6f (min %.4f), "
                  "ghost %.4f%% (limit %.4f%%)",
                  result.passed ? "PASS" : "FAIL", result.width, result.height,
                  static_cast<unsigned long long>(result.bad_pixels),
                  static_cast<unsigned long long>(result.pixel_count), result.bad_pixel_ratio * 100.0,
                  options.channel_tolerance, options.max_bad_pixel_ratio * 100.0, result.max_channel_delta,
                  result.mae, result.mean_abs_error, result.ssim, options.min_ssim,
                  result.ghost_ratio * 100.0, options.max_ghost_ratio * 100.0);
    return std::string(buffer);
}

} // namespace whale::golden
