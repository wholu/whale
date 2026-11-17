#include "whale/golden/Image.h"
#include "whale/rhi/Device.h"

#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

using namespace whale;

namespace {

enum class CaptureOutcome { Ok, Skipped, Failed };

struct CaptureResult {
    CaptureOutcome outcome = CaptureOutcome::Skipped;
    std::string output;
    golden::Image image;
    int exit_code = 0;
};

std::string read_text_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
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

// Runs the game sample against the deterministic 4 x 4 km smoke world and
// captures one frame. The renderer draws the streamed cells through the
// instanced Mosaic path, so the PNG must contain more than sky and ground.
CaptureResult run_capture(const std::filesystem::path& directory) {
    CaptureResult result;
#if !defined(WHALE_GAME_PATH)
    (void)directory;
    return result;
#else
    if (!whale_gpu_test::ensure_gpu_test_lock()) {
        std::printf("    SKIP mosaic_draw_frame: GPU test lock unavailable\n");
        return result;
    }
    const std::filesystem::path executable = WHALE_GAME_PATH;
    if (!std::filesystem::exists(executable)) {
        return result;
    }
    std::error_code error_code;
    std::filesystem::create_directories(directory, error_code);
    const std::filesystem::path world = directory / "world";
    const std::filesystem::path frame = directory / "frame.png";
    const std::filesystem::path log = directory / "run.log";
    std::string inner = "\"" + executable.string() + "\" --headless --print-stats --mosaic \"" +
                        world.string() + "\" --mosaic-world-size 4096 --mosaic-cell-size 256 " +
                        "--mosaic-actors-per-cell 4 --mosaic-generate --mosaic-demo-content " +
                        "--frames 2 --width 640 --height 360 " +
                        "--dump-frame \"" + frame.string() + "\" > \"" + log.string() +
                        "\" 2>&1";
#if defined(_WIN32)
    inner = "\"" + inner + "\"";
#endif
    const int status = std::system(inner.c_str());
    result.exit_code = status;
    result.output = read_text_file(log);
    if (status != 0) {
        result.outcome = result.output.find("failed to create the Vulkan device") != std::string::npos ||
                                 result.output.find("failed to create the window") != std::string::npos
                             ? CaptureOutcome::Skipped
                             : CaptureOutcome::Failed;
        return result;
    }
    if (!golden::load_png(frame, result.image, nullptr) || !result.image.valid()) {
        result.outcome = CaptureOutcome::Failed;
        return result;
    }
    result.outcome = CaptureOutcome::Ok;
    return result;
#endif
}

u32 distinct_color_count(const golden::Image& image) {
    std::set<u32> colors;
    for (usize index = 0; index + 3 < image.rgba.size(); index += 4) {
        const u32 packed = (static_cast<u32>(image.rgba[index]) << 16u) |
                           (static_cast<u32>(image.rgba[index + 1]) << 8u) |
                           static_cast<u32>(image.rgba[index + 2]);
        colors.insert(packed);
        if (colors.size() > 4096) {
            break;
        }
    }
    return static_cast<u32>(colors.size());
}

u32 bright_pixel_count(const golden::Image& image, u8 threshold) {
    u32 count = 0;
    for (usize index = 0; index + 3 < image.rgba.size(); index += 4) {
        const u32 luma = (static_cast<u32>(image.rgba[index]) * 2126u +
                          static_cast<u32>(image.rgba[index + 1]) * 7152u +
                          static_cast<u32>(image.rgba[index + 2]) * 722u) /
                         10000u;
        if (luma >= threshold) {
            ++count;
        }
    }
    return count;
}

} // namespace

TEST_CASE(game_mosaic_headless_frame_draws_streamed_cells) {
    const std::filesystem::path directory = make_temp_directory("whale_mosaic_draw_frame_");
    const CaptureResult result = run_capture(directory);
    if (result.outcome == CaptureOutcome::Skipped) {
        std::filesystem::remove_all(directory);
        return;
    }
    REQUIRE(result.outcome == CaptureOutcome::Ok);

    // The stats line proves the renderer emitted instanced draws for the
    // streamed cells, not just the GameWorld scene.
    CHECK(result.output.find("mosaic_instances=") != std::string::npos);
    CHECK(result.output.find("mosaic_draws=") != std::string::npos);
    const std::size_t instances_at = result.output.find("mosaic_instances=");
    const u32 instances =
        static_cast<u32>(std::strtoul(result.output.c_str() + instances_at + 17, nullptr, 10));
    CHECK(instances > 0);
    const std::size_t draws_at = result.output.find("mosaic_draws=");
    const u32 draws =
        static_cast<u32>(std::strtoul(result.output.c_str() + draws_at + 13, nullptr, 10));
    CHECK(draws > 0);
    CHECK(result.output.find("mosaic_detail=") != std::string::npos);
    CHECK(result.output.find("mosaic_proxy=") != std::string::npos);
    CHECK(result.output.find("mosaic_mesh_buckets=") != std::string::npos);
    const std::size_t mesh_at = result.output.find("mosaic_mesh_buckets=");
    const u32 mesh_buckets =
        static_cast<u32>(std::strtoul(result.output.c_str() + mesh_at + 20, nullptr, 10));
    CHECK(mesh_buckets > 0);
    const std::size_t mesh_instances_at = result.output.find("mosaic_detail_mesh=");
    REQUIRE(mesh_instances_at != std::string::npos);
    const u32 mesh_instances =
        static_cast<u32>(std::strtoul(result.output.c_str() + mesh_instances_at + 19, nullptr, 10));
    CHECK(mesh_instances > 0);
    const std::size_t proxy_mesh_at = result.output.find("mosaic_proxy_mesh=");
    REQUIRE(proxy_mesh_at != std::string::npos);
    const u32 proxy_mesh =
        static_cast<u32>(std::strtoul(result.output.c_str() + proxy_mesh_at + 18, nullptr, 10));
    CHECK(proxy_mesh > 0);
    const std::size_t missing_at = result.output.find("mosaic_missing_meshes=");
    REQUIRE(missing_at != std::string::npos);
    const u32 missing =
        static_cast<u32>(std::strtoul(result.output.c_str() + missing_at + 22, nullptr, 10));
    CHECK(missing == 0);

    CHECK(result.image.width == 640);
    CHECK(result.image.height == 360);
    CHECK(distinct_color_count(result.image) > 64);
    CHECK(bright_pixel_count(result.image, 40) > 1000);
    std::filesystem::remove_all(directory);
}
