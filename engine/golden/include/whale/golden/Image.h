#pragma once

#include "whale/core/Config.h"

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace whale::golden {

// Canonical CPU image: tightly packed, top-down, straight-alpha RGBA8.
struct Image {
    u32 width = 0;
    u32 height = 0;
    std::vector<u8> rgba;

    [[nodiscard]] bool valid() const {
        return width != 0 && height != 0 &&
               rgba.size() == static_cast<usize>(width) * static_cast<usize>(height) * 4;
    }
};

// Decodes a PNG/JPEG/etc. through stb_image and normalizes it to RGBA8.
[[nodiscard]] bool load_png(const std::filesystem::path& path, Image& image, std::string* error = nullptr);

// Encodes tightly packed RGBA8 pixels through stb_image_write. When flip_vertical is
// true the rows are reversed first (Vulkan captures are bottom-up relative to PNG).
[[nodiscard]] bool write_png(const std::filesystem::path& path, u32 width, u32 height,
                             std::span<const u8> rgba, bool flip_vertical = false,
                             std::string* error = nullptr);

struct CompareOptions {
    // Per-channel absolute difference that is ignored before a pixel is counted as bad.
    u32 channel_tolerance = 2;
    // Fraction of pixels allowed to exceed channel_tolerance.
    f64 max_bad_pixel_ratio = 0.005;
    // Windowed luminance SSIM threshold. <= 0 disables the structural check.
    f64 min_ssim = 0.98;
    // Sliding window edge length in pixels (clamped to the image size).
    u32 window_size = 8;
    // A pixel is a ghost when its mean channel error is larger than
    // ghost_threshold * static MAE. Must be finite and > 0.
    f64 ghost_threshold = 2.0;
    // Fraction of ghost pixels allowed. 1.0 disables the ghost gate so the
    // existing pass/fail contract is unchanged unless a caller opts in.
    f64 max_ghost_ratio = 1.0;
};

struct CompareResult {
    bool passed = false;
    u32 width = 0;
    u32 height = 0;
    u64 pixel_count = 0;
    u64 bad_pixels = 0;
    u32 max_channel_delta = 0;
    // Legacy 8-bit mean absolute error, kept for existing report consumers.
    f64 mean_abs_error = 0.0;
    // Mean absolute per-channel error in linear display space, normalized to [0, 1].
    f64 mae = 0.0;
    f64 bad_pixel_ratio = 0.0;
    // Mean windowed SSIM over luminance (1.0 means identical).
    f64 ssim = 1.0;
    // Ghost pixels: errors above ghost_threshold * static MAE (the static MAE is
    // this comparison's own MAE).
    u64 ghost_pixels = 0;
    f64 ghost_ratio = 0.0;
    // Temporal flicker when the caller measured a frame sequence. compare()
    // leaves this at zero; use flicker_metric() and assign it before gating.
    f64 flicker = 0.0;
    // RGBA diff image: bad pixels are red, tolerated differences are a dim grayscale.
    std::vector<u8> diff_rgba;
};

// Compares two canonical images. Mismatched dimensions fail immediately.
[[nodiscard]] CompareResult compare(const Image& reference, const Image& actual,
                                    const CompareOptions& options = {});

// Mean absolute per-channel difference of consecutive frames in linear display
// space, normalized to [0, 1]. A three-frame sequence reports the mean of the
// 0->1 and 1->2 differences. Returns NaN unless every frame is valid and sized
// identically (at least two frames are required).
[[nodiscard]] f64 flicker_metric(std::span<const Image> frames);

// Fraction of pixels whose mean channel error in linear display space exceeds
// threshold * static MAE, where the static MAE is the mean error of the whole
// pair. threshold must be finite and > 0. Returns NaN for invalid or mismatched
// images and for an invalid threshold.
[[nodiscard]] f64 ghost_metric(const Image& reference, const Image& actual, f64 threshold = 2.0);

[[nodiscard]] bool write_diff_png(const std::filesystem::path& path, const CompareResult& result,
                                  std::string* error = nullptr);

[[nodiscard]] std::string format_report(const CompareResult& result, const CompareOptions& options);

} // namespace whale::golden
