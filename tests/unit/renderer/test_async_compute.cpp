// End-to-end parity for the asynchronous compute ring: the Glint probe update runs on a second
// queue behind `--async-compute`, and the deterministic capture must match the graphics-queue path
// pixel for pixel. Skips when no Vulkan device or sample binary is available.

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
        std::printf("    SKIP async_compute capture: GPU test lock unavailable\n");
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
                              " --dump-frame \"" + frame_path.string() + "\" > \"" + log_path.string() +
                              "\" 2>&1";
#if defined(_WIN32)
    const std::string command = "\"" + inner + "\"";
#else
    const std::string command = inner;
#endif
    const int status = std::system(command.c_str());
    capture.exit_code = status;
    capture.log = read_text_file(log_path);
    if (status != 0) {
        const bool no_device = capture.log.find("failed to create the Vulkan device") != std::string::npos;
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
    const std::filesystem::path path = std::filesystem::temp_directory_path(error_code) /
                                       (std::string(prefix) + std::to_string(static_cast<long long>(stamp)));
    std::filesystem::create_directories(path, error_code);
    return path;
}

const std::string kGlintArgs = "--deferred --glint --deterministic --width 320 --height 180 --frames 6";

} // namespace

TEST_CASE(async_compute_glint_sample_matches_graphics_queue) {
    const std::filesystem::path directory = make_temp_directory("whale_async_compute_");
    const SampleCapture sync = run_sample(directory, "glint_sync", kGlintArgs);
    if (sync.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP async_compute_glint_sample_matches_graphics_queue: no Vulkan device\n");
        std::filesystem::remove_all(directory);
        return;
    }
    if (sync.outcome == SampleOutcome::Failed) {
        std::printf("    sync sample failed (exit %d):\n%s\n", sync.exit_code, sync.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }

    const SampleCapture async = run_sample(directory, "glint_async", kGlintArgs + " --async-compute");
    if (async.outcome != SampleOutcome::Ok) {
        std::printf("    async sample failed (exit %d):\n%s\n", async.exit_code, async.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }

    // The async run must report the ring it selected; the sync run must not mention one.
    CHECK(async.log.find("async compute:") != std::string::npos);
    CHECK(async.log.find("overlay") != std::string::npos || async.log.find("dedicated") != std::string::npos);
    CHECK(sync.log.find("async compute:") == std::string::npos);
    // No validation error on either path.
    CHECK(async.log.find("VUID-") == std::string::npos);
    CHECK(async.log.find("[vulkan]") == std::string::npos);
    CHECK(sync.log.find("VUID-") == std::string::npos);

    REQUIRE(sync.image.valid());
    REQUIRE(async.image.valid());
    golden::CompareOptions options;
    options.channel_tolerance = 0;
    options.max_bad_pixel_ratio = 0.0;
    const golden::CompareResult result = golden::compare(sync.image, async.image, options);
    std::printf("    glint sync/async: %s\n", golden::format_report(result, options).c_str());
    CHECK(result.passed);

    std::filesystem::remove_all(directory);
}
