// Courtyard look-dev capture smoke test.
//
// The PBR courtyard used to render as flat blue stone under sky IBL only. This test runs the
// real sample exactly as a reviewer would (`--courtyard --headless --frames 20 --dump-frame`),
// then checks two things that the old output could not satisfy:
//   1. the display-space luminance histogram has real range: >5% above 0.5 and >5% below 0.2;
//   2. the floor under the character has shadow-edge variance rather than a flat fill.
//
// The sample subprocess owns the Vulkan device, so the test skips cleanly when the device cannot
// be created or the sample binary is not part of this build.

#include "whale/golden/Image.h"
#include "test_framework.h"
#include "test_paths.h"
#include "unit/rhi/gpu_test_context.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using namespace whale;

namespace {

enum class SampleOutcome { Ok, Skipped, Failed };

struct SampleCapture {
    SampleOutcome outcome = SampleOutcome::Skipped;
    golden::Image image;
    std::string log;
    int exit_code = 0;
};

[[maybe_unused]] std::string read_text_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

std::filesystem::path resolve_sample_executable() {
#if !defined(WHALE_PBR_PATH)
    return {};
#else
    // CTest runs with build/<preset>/tests as the working directory, but the documented
    // developer command runs build/windows-x64/bin/whale_tests.exe from the repository root.
    // Accept both (and the bin directory itself) so the smoke test does not silently skip.
    const std::filesystem::path configured = test::absolute_path(WHALE_PBR_PATH);
    if (std::filesystem::exists(configured)) {
        return configured;
    }
    const std::filesystem::path cwd = std::filesystem::current_path();
    const std::filesystem::path candidates[] = {
        cwd / "build" / "windows-x64" / "bin" / "whale_pbr.exe",
        cwd / "bin" / "whale_pbr.exe",
        cwd / ".." / "bin" / "whale_pbr.exe",
    };
    for (const std::filesystem::path& candidate : candidates) {
        if (std::filesystem::exists(candidate)) {
            return candidate;
        }
    }
    return configured;
#endif
}

SampleCapture run_sample(const std::filesystem::path& directory, const std::string& name,
                         const std::string& args) {
    SampleCapture capture;
#if !defined(WHALE_PBR_PATH)
    (void)directory;
    (void)name;
    (void)args;
    return capture;
#else
    // Each sample subprocess owns a Vulkan device; take the suite-wide GPU lock so the capture
    // never overlaps another test's GPU section.
    if (!whale_gpu_test::ensure_gpu_test_lock()) {
        test::count_gpu_skip();
        std::printf("    SKIP courtyard capture: GPU test lock unavailable\n");
        return capture;
    }
    const std::filesystem::path executable = resolve_sample_executable();
    if (!std::filesystem::exists(executable)) {
        return capture;
    }
    std::error_code error_code;
    std::filesystem::create_directories(directory, error_code);
    const std::filesystem::path frame_path = directory / (name + ".png");
    const std::filesystem::path log_path = directory / (name + ".log");
    const std::string inner = "\"" + executable.string() + "\" --headless " + args +
                              " --dump-frame \"" + frame_path.string() + "\" > \"" +
                              log_path.string() + "\" 2>&1";
#if defined(_WIN32)
    const std::string command = "\"" + inner + "\"";
#else
    const std::string command = inner;
#endif
    const int status = std::system(command.c_str());
    capture.exit_code = status;
    capture.log = read_text_file(log_path);
    if (status != 0) {
        const bool no_device =
            capture.log.find("failed to create the Vulkan device") != std::string::npos;
        capture.outcome = no_device ? SampleOutcome::Skipped : SampleOutcome::Failed;
        return capture;
    }
    if (!golden::load_png(frame_path, capture.image, nullptr)) {
        capture.outcome = SampleOutcome::Failed;
        return capture;
    }
    capture.outcome = SampleOutcome::Ok;
    return capture;
#endif
}

std::filesystem::path make_temp_directory(const char* prefix) {
    std::error_code error_code;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path path =
        std::filesystem::temp_directory_path(error_code) /
        (std::string(prefix) + std::to_string(static_cast<long long>(stamp)));
    std::filesystem::create_directories(path, error_code);
    return path;
}

f32 display_luminance(const u8* rgba) {
    return (0.2126f * static_cast<f32>(rgba[0]) + 0.7152f * static_cast<f32>(rgba[1]) +
            0.0722f * static_cast<f32>(rgba[2])) /
           255.0f;
}

// Normalised region [x0,x1) x [y0,y1) under the character. The sun shadow falls to the
// character's left and the warm/cool fills keep the region from becoming a flat pool, so a
// real-shadow frame has both a high variance and a wide min/max range. The old IBL-only frame
// measured ~0.0036 variance in this band; the lit look measures ~0.010.
struct RegionStats {
    f32 mean = 0.0f;
    f32 variance = 0.0f;
    f32 minimum = 1.0f;
    f32 maximum = 0.0f;
};

RegionStats region_stats(const golden::Image& image, f32 x0, f32 x1, f32 y0, f32 y1) {
    RegionStats stats;
    const u32 left = static_cast<u32>(x0 * static_cast<f32>(image.width));
    const u32 right = std::min(static_cast<u32>(x1 * static_cast<f32>(image.width)), image.width);
    const u32 top = static_cast<u32>(y0 * static_cast<f32>(image.height));
    const u32 bottom = std::min(static_cast<u32>(y1 * static_cast<f32>(image.height)), image.height);
    f64 sum = 0.0;
    f64 sum_squared = 0.0;
    u32 count = 0;
    for (u32 y = top; y < bottom; ++y) {
        for (u32 x = left; x < right; ++x) {
            const usize index = (static_cast<usize>(y) * image.width + x) * 4u;
            const f32 luminance = display_luminance(&image.rgba[index]);
            stats.minimum = std::min(stats.minimum, luminance);
            stats.maximum = std::max(stats.maximum, luminance);
            sum += luminance;
            sum_squared += static_cast<f64>(luminance) * luminance;
            ++count;
        }
    }
    if (count != 0u) {
        stats.mean = static_cast<f32>(sum / count);
        stats.variance = static_cast<f32>(sum_squared / count - static_cast<f64>(stats.mean) * stats.mean);
    }
    return stats;
}

} // namespace

TEST_CASE(courtyard_look_capture_histogram_and_shadow) {
    const std::filesystem::path directory = make_temp_directory("whale_courtyard_look_");
    const SampleCapture capture =
        run_sample(directory, "courtyard", "--courtyard --frames 20 --width 640 --height 360");
    if (capture.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP courtyard_look_capture_histogram_and_shadow: no Vulkan device\n");
        std::filesystem::remove_all(directory);
        return;
    }
    if (capture.outcome == SampleOutcome::Failed) {
        std::printf("    courtyard sample failed (exit %d):\n%s\n", capture.exit_code,
                    capture.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }
    REQUIRE(capture.image.valid());

    usize total = 0;
    usize above_half = 0;
    usize below_fifth = 0;
    for (usize index = 0; index + 3 < capture.image.rgba.size(); index += 4) {
        const f32 luminance = display_luminance(&capture.image.rgba[index]);
        ++total;
        if (luminance > 0.5f) {
            ++above_half;
        }
        if (luminance < 0.2f) {
            ++below_fifth;
        }
    }
    REQUIRE(total != 0u);
    const f32 above_ratio = static_cast<f32>(above_half) / static_cast<f32>(total);
    const f32 below_ratio = static_cast<f32>(below_fifth) / static_cast<f32>(total);
    std::printf("    courtyard luminance: above 0.5 = %.1f%%, below 0.2 = %.1f%%\n",
                100.0 * static_cast<double>(above_ratio),
                100.0 * static_cast<double>(below_ratio));
    CHECK(above_ratio > 0.05f);
    CHECK(below_ratio > 0.05f);

    const RegionStats shadow = region_stats(capture.image, 0.20f, 0.55f, 0.78f, 0.99f);
    std::printf("    courtyard shadow band: mean %.3f, variance %.5f, range %.3f..%.3f\n",
                static_cast<double>(shadow.mean), static_cast<double>(shadow.variance),
                static_cast<double>(shadow.minimum), static_cast<double>(shadow.maximum));
    CHECK(shadow.variance > 0.006f);
    CHECK(shadow.maximum - shadow.minimum > 0.25f);

    std::filesystem::remove_all(directory);
}
