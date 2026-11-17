// Gates the "effect on/off pair" requirement: two captures of the same frame must differ.
// Used by the R3 golden tests to prove that enabling SSAO/SSR actually changes the image instead
// of silently producing an identical frame.

#include "whale/golden/Image.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

int main(int argc, char** argv) {
    std::filesystem::path first_path;
    std::filesystem::path second_path;
    double minimum_ratio = 0.002;
    unsigned channel_tolerance = 0;

    for (int index = 1; index < argc; ++index) {
        if (std::strcmp(argv[index], "--min-different-ratio") == 0 && index + 1 < argc) {
            minimum_ratio = std::strtod(argv[++index], nullptr);
        } else if (std::strcmp(argv[index], "--channel-tolerance") == 0 && index + 1 < argc) {
            channel_tolerance =
                static_cast<unsigned>(std::strtoul(argv[++index], nullptr, 10));
        } else if (first_path.empty()) {
            first_path = argv[index];
        } else if (second_path.empty()) {
            second_path = argv[index];
        }
    }

    if (first_path.empty() || second_path.empty()) {
        std::fprintf(stderr,
                     "usage: whale_image_pair_check <a.png> <b.png> "
                     "[--min-different-ratio F] [--channel-tolerance N]\n");
        return 2;
    }

    whale::golden::Image first;
    whale::golden::Image second;
    std::string error;
    if (!whale::golden::load_png(first_path, first, &error) ||
        !whale::golden::load_png(second_path, second, &error)) {
        std::fprintf(stderr, "failed to load images: %s\n", error.c_str());
        return 2;
    }

    whale::golden::CompareOptions options;
    options.channel_tolerance = channel_tolerance;
    options.max_bad_pixel_ratio = 1.0;
    options.min_ssim = 0.0;
    const whale::golden::CompareResult result = whale::golden::compare(first, second, options);

    if (result.width == 0) {
        std::fprintf(stderr, "image dimensions do not match\n");
        return 2;
    }

    const double ratio = static_cast<double>(result.bad_pixels) / static_cast<double>(result.pixel_count);
    std::printf("pair: %llu/%llu pixels differ (%.4f), max delta %u, SSIM %.6f\n",
                static_cast<unsigned long long>(result.bad_pixels),
                static_cast<unsigned long long>(result.pixel_count), ratio, result.max_channel_delta,
                result.ssim);

    if (ratio < minimum_ratio) {
        std::fprintf(stderr,
                     "FAIL: the effect pair differs on only %.4f of pixels (minimum %.4f)\n", ratio,
                     minimum_ratio);
        return 1;
    }
    std::printf("PASS: %.4f of pixels differ (minimum %.4f)\n", ratio, minimum_ratio);
    return 0;
}
