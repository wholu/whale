// End-to-end parity for the configurable submission ring: `whale_pbr --deterministic` with
// --frames-in-flight 3 must match the two-frame path pixel for pixel. Deterministic mode already
// disables TAA/Rivet and auto-exposure, so the only difference is how many frames the CPU may
// queue. Skips when no Vulkan device or sample binary is available.

#include "whale/golden/Image.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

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

std::string read_text_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

SampleCapture run_sample(const std::filesystem::path& directory, const std::string& name,
                         const std::string& extra_args) {
    SampleCapture capture;
#if !defined(WHALE_PBR_PATH)
    (void)directory;
    (void)name;
    (void)extra_args;
    return capture;
#else
    if (!whale_gpu_test::ensure_gpu_test_lock()) {
        test::count_gpu_skip();
        std::printf("    SKIP frames_in_flight capture: GPU test lock unavailable\n");
        return capture;
    }
    const std::filesystem::path executable = WHALE_PBR_PATH;
    if (!std::filesystem::exists(executable)) {
        return capture;
    }
    std::error_code error_code;
    std::filesystem::create_directories(directory, error_code);
    const std::filesystem::path frame_path = directory / (name + ".png");
    const std::filesystem::path log_path = directory / (name + ".log");
    const std::string inner = "\"" + executable.string() + "\" --headless " + extra_args +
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

// Compares a two-frame and a three-frame capture. Deterministic mode gives both legs the same
// frame count, fixed 60 Hz step, frozen camera and frame-index-driven animation clock; TAA and
// Rivet are off, so the pixels must be identical.
void check_ring_parity(const char* test_name, const std::string& args) {
    const std::filesystem::path directory = make_temp_directory("whale_frames_in_flight_");
    const SampleCapture two = run_sample(directory, "ring2", args + " --frames-in-flight 2");
    if (two.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP %s: no Vulkan device\n", test_name);
        std::filesystem::remove_all(directory);
        return;
    }
    if (two.outcome == SampleOutcome::Failed) {
        std::printf("    two-frame sample failed (exit %d):\n%s\n", two.exit_code, two.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }

    const SampleCapture three = run_sample(directory, "ring3", args + " --frames-in-flight 3");
    if (three.outcome != SampleOutcome::Ok) {
        std::printf("    three-frame sample failed (exit %d):\n%s\n", three.exit_code,
                    three.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }

    CHECK(two.log.find("frames in flight: 2") != std::string::npos);
    CHECK(three.log.find("frames in flight: 3") != std::string::npos);
    // Validation must stay clean on both paths.
    CHECK(two.log.find("VUID-") == std::string::npos);
    CHECK(three.log.find("VUID-") == std::string::npos);
    CHECK(two.log.find("[vulkan]") == std::string::npos);
    CHECK(three.log.find("[vulkan]") == std::string::npos);

    REQUIRE(two.image.valid());
    REQUIRE(three.image.valid());
    golden::CompareOptions options;
    options.channel_tolerance = 0;
    options.max_bad_pixel_ratio = 0.0;
    const golden::CompareResult result = golden::compare(two.image, three.image, options);
    std::printf("    %s (2 vs 3 frames): %s\n", test_name,
                golden::format_report(result, options).c_str());
    CHECK(result.passed);
    std::filesystem::remove_all(directory);
}

} // namespace

TEST_CASE(frames_in_flight_forward_capture_parity) {
    check_ring_parity("frames_in_flight_forward_capture_parity",
                      "--deterministic --frames 6 --width 320 --height 180");
}

TEST_CASE(frames_in_flight_deferred_glint_capture_parity) {
    check_ring_parity("frames_in_flight_deferred_glint_capture_parity",
                      "--deterministic --deferred --glint --glint-rays 8 --glint-probe-budget 64 "
                      "--frames 6 --width 320 --height 180");
}
