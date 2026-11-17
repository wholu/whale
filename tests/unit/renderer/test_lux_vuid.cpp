// Regression for the Lux local-shadow descriptor/view mismatch.
//
// `lux_lighting.comp` declares set 3 binding 3 as `sampler2DArray` unconditionally. On the default
// `--lux` path (no local shadow pages) the pass binds a dummy 1 x 1 atlas; before this fix that
// texture exposed a 2D view, so every Lux dispatch reported
// VUID-vkCmdDispatch-viewType-07752. The real page atlas is multi-layer and was already clean.
//
// The sample is the only way to exercise the real descriptor write and dispatch, so these cases
// spawn it with the validation layer enabled, at both submission-ring depths, and fail on any
// `VUID-` in the log. They skip when no Vulkan device (or no validation layer) is available.

#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>

using namespace whale;

namespace {

enum class SampleOutcome { Ok, Skipped, Failed };

struct SampleCapture {
    SampleOutcome outcome = SampleOutcome::Skipped;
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
    // The sample creates its own Vulkan device. Hold the suite-wide GPU lock so it never overlaps
    // another whale_tests process's GPU section (see gpu_test_context.h).
    if (!whale_gpu_test::ensure_gpu_test_lock()) {
        test::count_gpu_skip();
        std::printf("    SKIP lux capture: GPU test lock unavailable\n");
        return capture;
    }
    const std::filesystem::path executable = WHALE_PBR_PATH;
    if (!std::filesystem::exists(executable)) {
        return capture;
    }
    std::error_code error_code;
    std::filesystem::create_directories(directory, error_code);
    const std::filesystem::path log_path = directory / (name + ".log");
    const std::string inner = "\"" + executable.string() + "\" --headless " + extra_args +
                              " > \"" + log_path.string() + "\" 2>&1";
#if defined(_WIN32)
    // std::system() runs `cmd /c <string>`. When the string itself starts with a quote, cmd strips
    // the first and last quote; wrapping the whole command in one more pair keeps the exe path
    // quoted and the redirection intact.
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

std::size_t count_occurrences(const std::string& text, const std::string& needle) {
    std::size_t count = 0;
    for (std::size_t offset = text.find(needle); offset != std::string::npos;
         offset = text.find(needle, offset + needle.size())) {
        ++count;
    }
    return count;
}

void check_sample_validation_clean(const char* test_name, const std::string& args,
                                   const char* expected_log_line) {
    const std::filesystem::path directory = make_temp_directory("whale_lux_vuid_");
    const SampleCapture capture = run_sample(directory, test_name, args);
    if (capture.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP %s: no Vulkan device or sample binary\n", test_name);
        std::filesystem::remove_all(directory);
        return;
    }
    if (capture.outcome == SampleOutcome::Failed) {
        std::printf("    %s sample failed (exit %d):\n%s\n", test_name, capture.exit_code,
                    capture.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }

    // A run that silently dropped the validation layer would make this test vacuous.
    if (capture.log.find("Vulkan instance created (validation=true)") == std::string::npos) {
        test::count_gpu_skip();
        std::printf("    SKIP %s: validation layer unavailable\n", test_name);
        std::filesystem::remove_all(directory);
        return;
    }

    CHECK(capture.log.find(expected_log_line) != std::string::npos);
    const std::size_t vuid_count = count_occurrences(capture.log, "VUID-");
    std::printf("    %s: %zu VUID line(s)\n", test_name, vuid_count);
    if (vuid_count != 0) {
        const std::size_t first = capture.log.find("VUID-");
        const std::size_t start = first > 400 ? first - 400 : 0;
        std::printf("    first validation failure near:\n%s\n",
                    capture.log.substr(start, 1400).c_str());
    }
    CHECK(vuid_count == 0);
    CHECK(count_occurrences(capture.log, "[vulkan]") == 0);
    std::filesystem::remove_all(directory);
}

} // namespace

// The repro command from the lane brief, at the ring depth that reported the failure and the
// two-frame variant that proves the defect was independent of the submission ring.
TEST_CASE(lux_shadow_default_validation_clean_ring3) {
    check_sample_validation_clean(
        "lux_shadow_default_validation_clean_ring3",
        "--deferred --lux --frames-in-flight 3 --deterministic --frames 3 --width 320 --height 180 "
        "--validation",
        "[app] frames in flight: 3");
}

TEST_CASE(lux_shadow_default_validation_clean_ring2) {
    check_sample_validation_clean(
        "lux_shadow_default_validation_clean_ring2",
        "--deferred --lux --frames-in-flight 2 --deterministic --frames 3 --width 320 --height 180 "
        "--validation",
        "[app] frames in flight: 2");
}

// The page path binds the real multi-layer atlas; it must stay clean and keep rendering pages.
TEST_CASE(lux_shadow_pages_validation_clean_ring3) {
    check_sample_validation_clean(
        "lux_shadow_pages_validation_clean_ring3",
        "--deferred --lux --lux-shadows --frames-in-flight 3 --deterministic --frames 3 --width 320 "
        "--height 180 --validation",
        "[lux-shadow] local pages:");
}

// The documented eight-sample tier under the stress light count. This pins the new CLI path and
// the larger light capacity in the R2 culler, not just the default 1,024-light ring.
TEST_CASE(lux_importance_tier_validation_clean) {
    check_sample_validation_clean(
        "lux_importance_tier_validation_clean",
        "--deferred --lux --lux-samples 8 --lux-count 4096 --frames-in-flight 2 --deterministic "
        "--frames 3 --width 320 --height 180 --validation",
        "Lux: 4096 demo lights, budget 8 per pixel");
}

// The RHI contract behind the fix: a single-layer texture can expose a 2D array view when the
// shader declares an arrayed image, and a plain single-layer texture still gets a 2D view.
TEST_CASE(lux_shadow_empty_atlas_view_contract) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("lux_shadow_empty_atlas_view_contract");
        return;
    }

    rhi::TextureDesc desc;
    desc.width = 1;
    desc.height = 1;
    desc.format = rhi::TextureFormat::R32Float;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.layers = 1;
    desc.arrayed = true;
    desc.name = "lux_empty_atlas_view_contract";
    const std::unique_ptr<rhi::Texture> arrayed = gpu.device().create_texture(desc);
    REQUIRE(arrayed != nullptr);
    CHECK(arrayed->is_arrayed());
    CHECK(!arrayed->is_cubemap());

    desc.arrayed = false;
    desc.name = "lux_empty_atlas_view_contract_2d";
    const std::unique_ptr<rhi::Texture> flat = gpu.device().create_texture(desc);
    REQUIRE(flat != nullptr);
    CHECK(!flat->is_arrayed());
}
