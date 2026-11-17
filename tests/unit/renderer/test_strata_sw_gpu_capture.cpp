// test_strata_sw_gpu_capture.cpp - part of the Strata software-raster GPU test suite, split out of
// tests/unit/renderer/test_strata_sw_gpu.cpp by the module-layout split lane.
//
// The cases moved verbatim; the include block is the original file's, so the
// helpers in unit/renderer/test_strata_sw_shared.h stay shared exactly as
// before. Behavior is unchanged.

#include "whale/asset/Strata.h"
#include "whale/renderer/GBuffer.h"
#include "whale/renderer/PbrMath.h"
#include "strata/StrataSwPass.h"
#include "strata/StrataSwRaster.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"
#include "unit/renderer/test_strata_sw_shared.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::renderer::strata;

TEST_CASE(strata_sw_visibility_gbuffer_matches_mesh_capture) {
#if !defined(WHALE_PBR_PATH)
    test::count_gpu_skip();
    std::printf("    SKIP strata_sw_visibility_gbuffer_matches_mesh_capture: no sample path\n");
#else
    const std::filesystem::path executable = WHALE_PBR_PATH;
    if (!std::filesystem::exists(executable)) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_visibility_gbuffer_matches_mesh_capture: sample missing\n");
        return;
    }
    if (!whale_gpu_test::ensure_gpu_test_lock()) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_visibility_gbuffer_matches_mesh_capture: no GPU lock\n");
        return;
    }
    std::error_code error_code;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path(error_code) /
        ("whale_strata_sw_ab_" + std::to_string(static_cast<long long>(stamp)));
    std::filesystem::create_directories(directory, error_code);
    const std::filesystem::path mesh_png = directory / "mesh.png";
    const std::filesystem::path vis_png = directory / "visibility.png";
    const std::filesystem::path mesh_log = directory / "mesh.log";
    const std::filesystem::path vis_log = directory / "visibility.log";

    const auto run = [&](const std::string& arguments, const std::filesystem::path& log) {
        const std::string inner = "\"" + executable.string() + "\" " + arguments +
                                  " > \"" + log.string() + "\" 2>&1";
#if defined(_WIN32)
        return std::system(("\"" + inner + "\"").c_str());
#else
        return std::system(inner.c_str());
#endif
    };
    const std::string common =
        "--headless --deterministic --frames 3 --width 320 --height 180 --validation "
        "--no-taa --no-auto-exposure --shadow-off ";
    const int mesh_status = run("--deferred --strata-sw-ab " + common + "--dump-frame \"" +
                                    mesh_png.string() + "\"",
                                mesh_log);
    if (mesh_status != 0) {
        const std::string log = [&] {
            std::ifstream file(mesh_log, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(file),
                               std::istreambuf_iterator<char>());
        }();
        if (log.find("failed to create the Vulkan device") != std::string::npos) {
            test::count_gpu_skip();
            std::printf("    SKIP strata_sw_visibility_gbuffer_matches_mesh_capture: no device\n");
            std::filesystem::remove_all(directory, error_code);
            return;
        }
        std::printf("    mesh capture failed (exit %d)\n%s\n", mesh_status, log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory, error_code);
        return;
    }
    const int vis_status =
        run("--deferred --strata-sw --strata-sw-gbuffer --strata-sw-ab " + common +
                "--golden \"" + mesh_png.string() + "\" --dump-frame \"" + vis_png.string() +
                "\"",
            vis_log);
    std::ifstream file(vis_log, std::ios::binary);
    const std::string log{std::istreambuf_iterator<char>(file),
                          std::istreambuf_iterator<char>()};
    CHECK(vis_status == 0);
    CHECK(log.find("visibility GBuffer:") != std::string::npos);
    CHECK(log.find("[golden] PASS") != std::string::npos);
    CHECK(log.find("VUID") == std::string::npos);
    CHECK(log.find("validation error") == std::string::npos);
    CHECK(log.find("leaked") == std::string::npos);
    if (vis_status != 0) {
        std::printf("    visibility capture failed (exit %d)\n%s\n", vis_status, log.c_str());
    }
    std::filesystem::remove_all(directory, error_code);
#endif
}

TEST_CASE(strata_sw_visibility_gbuffer_alpha_matches_mesh_capture_720p) {
#if !defined(WHALE_PBR_PATH)
    test::count_gpu_skip();
    std::printf("    SKIP strata_sw_visibility_gbuffer_alpha_matches_mesh_capture_720p: no "
                "sample path\n");
#else
    const std::filesystem::path executable = WHALE_PBR_PATH;
    if (!std::filesystem::exists(executable)) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_visibility_gbuffer_alpha_matches_mesh_capture_720p: "
                    "sample missing\n");
        return;
    }
    if (!whale_gpu_test::ensure_gpu_test_lock()) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_visibility_gbuffer_alpha_matches_mesh_capture_720p: no "
                    "GPU lock\n");
        return;
    }
    std::error_code error_code;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path(error_code) /
        ("whale_strata_sw_alpha_ab_" + std::to_string(static_cast<long long>(stamp)));
    std::filesystem::create_directories(directory, error_code);
    const std::filesystem::path mesh_png = directory / "mesh.png";
    const std::filesystem::path vis_png = directory / "visibility.png";
    const std::filesystem::path mesh_log = directory / "mesh.log";
    const std::filesystem::path vis_log = directory / "visibility.log";

    const auto run = [&](const std::string& arguments, const std::filesystem::path& log) {
        const std::string inner = "\"" + executable.string() + "\" " + arguments +
                                  " > \"" + log.string() + "\" 2>&1";
#if defined(_WIN32)
        return std::system(("\"" + inner + "\"").c_str());
#else
        return std::system(inner.c_str());
#endif
    };
    const auto read_log = [](const std::filesystem::path& path) {
        std::ifstream file(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file),
                           std::istreambuf_iterator<char>());
    };
    const std::string common =
        "--headless --deterministic --frames 3 --width 1280 --height 720 --validation "
        "--no-taa --no-auto-exposure --shadow-off ";
    const int mesh_status = run("--deferred --strata-sw-ab " + common + "--dump-frame \"" +
                                    mesh_png.string() + "\"",
                                mesh_log);
    if (mesh_status != 0) {
        const std::string log = read_log(mesh_log);
        if (log.find("failed to create the Vulkan device") != std::string::npos) {
            test::count_gpu_skip();
            std::printf("    SKIP strata_sw_visibility_gbuffer_alpha_matches_mesh_capture_720p: "
                        "no device\n");
            std::filesystem::remove_all(directory, error_code);
            return;
        }
        std::printf("    mesh capture failed (exit %d)\n%s\n", mesh_status, log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory, error_code);
        return;
    }
    const int vis_status =
        run("--deferred --strata-sw --strata-sw-gbuffer --strata-sw-ab " + common +
                "--golden \"" + mesh_png.string() + "\" --dump-frame \"" + vis_png.string() +
                "\"",
            vis_log);
    const std::string log = read_log(vis_log);
    CHECK(vis_status == 0);
    CHECK(log.find("visibility GBuffer:") != std::string::npos);
    CHECK(log.find("alpha-cut") != std::string::npos);
    // The mask must actually cut pixels, and both paths must cut the same set. A log that always
    // says "alpha-cut" (even with a count of 0) would pass the substring check above while the
    // cutout silently became opaque.
    const auto alpha_cut_count = [](const std::string& text, const std::string& marker) -> u32 {
        const usize line_start = text.find(marker);
        if (line_start == std::string::npos) {
            return 0u;
        }
        const usize line_end = text.find('\n', line_start);
        const std::string line = text.substr(line_start, line_end - line_start);
        const usize cut = line.find(" alpha-cut");
        if (cut == std::string::npos) {
            return 0u;
        }
        usize begin = cut;
        while (begin > 0u && std::isdigit(static_cast<unsigned char>(line[begin - 1u])) != 0) {
            --begin;
        }
        if (begin == cut) {
            return 0u;
        }
        return static_cast<u32>(std::stoul(line.substr(begin, cut - begin)));
    };
    const u32 cpu_cut = alpha_cut_count(log, "CPU reference");
    const u32 gpu_cut = alpha_cut_count(log, "GPU readback");
    std::printf("    alpha A/B cut pixels: CPU %u, GPU %u\n", cpu_cut, gpu_cut);
    CHECK(cpu_cut > 0u);
    CHECK(gpu_cut > 0u);
    const u32 cut_delta = cpu_cut > gpu_cut ? cpu_cut - gpu_cut : gpu_cut - cpu_cut;
    CHECK(cut_delta * 1000u <= cpu_cut); // within 0.1% of each other
    CHECK(log.find("[golden] PASS") != std::string::npos);
    CHECK(log.find("VUID") == std::string::npos);
    CHECK(log.find("validation error") == std::string::npos);
    CHECK(log.find("leaked") == std::string::npos);
    for (const std::string& line : [&] {
             std::vector<std::string> lines;
             std::istringstream stream(log);
             std::string current;
             while (std::getline(stream, current)) {
                 lines.push_back(current);
             }
             return lines;
         }()) {
        if (line.find("[golden]") != std::string::npos ||
            line.find("CPU reference") != std::string::npos ||
            line.find("GPU readback") != std::string::npos) {
            std::printf("    %s\n", line.c_str());
        }
    }
    if (vis_status != 0) {
        std::printf("    visibility capture failed (exit %d)\n%s\n", vis_status, log.c_str());
    }
    std::filesystem::remove_all(directory, error_code);
#endif
}

TEST_CASE(strata_sw_visibility_gbuffer_skinned_wpo_matches_mesh_capture_720p) {
#if !defined(WHALE_PBR_PATH)
    test::count_gpu_skip();
    std::printf("    SKIP strata_sw_visibility_gbuffer_skinned_wpo_matches_mesh_capture_720p: no sample path\n");
#else
    const std::filesystem::path executable = WHALE_PBR_PATH;
    if (!std::filesystem::exists(executable)) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_visibility_gbuffer_skinned_wpo_matches_mesh_capture_720p: sample missing\n");
        return;
    }
    if (!whale_gpu_test::ensure_gpu_test_lock()) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_visibility_gbuffer_skinned_wpo_matches_mesh_capture_720p: no GPU lock\n");
        return;
    }
    std::error_code error_code;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path(error_code) /
        ("whale_strata_sw_skin_ab_" + std::to_string(static_cast<long long>(stamp)));
    std::filesystem::create_directories(directory, error_code);
    const std::filesystem::path mesh_png = directory / "mesh.png";
    const std::filesystem::path vis_png = directory / "visibility.png";
    const std::filesystem::path static_png = directory / "static.png";
    const std::filesystem::path mesh_log = directory / "mesh.log";
    const std::filesystem::path vis_log = directory / "visibility.log";
    const std::filesystem::path static_log = directory / "static.log";

    const auto run = [&](const std::string& arguments, const std::filesystem::path& log) {
        const std::string inner = "\"" + executable.string() + "\" " + arguments +
                                  " > \"" + log.string() + "\" 2>&1";
#if defined(_WIN32)
        return std::system(("\"" + inner + "\"").c_str());
#else
        return std::system(inner.c_str());
#endif
    };
    const auto read_log = [](const std::filesystem::path& path) {
        std::ifstream file(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file),
                           std::istreambuf_iterator<char>());
    };
    const auto covered_count = [](const std::string& text) -> u32 {
        const std::string marker = "CPU reference ";
        const usize begin = text.find(marker);
        if (begin == std::string::npos) {
            return 0u;
        }
        const usize number_begin = begin + marker.size();
        const usize end = text.find(" covered px", number_begin);
        if (end == std::string::npos) {
            return 0u;
        }
        return static_cast<u32>(std::stoul(text.substr(number_begin, end - number_begin)));
    };
    const std::string common =
        "--headless --deterministic --frames 3 --width 1280 --height 720 --validation "
        "--no-taa --no-auto-exposure --shadow-off ";
    const int mesh_status = run("--deferred --strata-sw-ab --strata-sw-skin " + common +
                                    "--dump-frame \"" + mesh_png.string() + "\"",
                                mesh_log);
    if (mesh_status != 0) {
        const std::string log = read_log(mesh_log);
        if (log.find("failed to create the Vulkan device") != std::string::npos) {
            test::count_gpu_skip();
            std::printf("    SKIP strata_sw_visibility_gbuffer_skinned_wpo_matches_mesh_capture_720p: no device\n");
            std::filesystem::remove_all(directory, error_code);
            return;
        }
        std::printf("    skinned mesh capture failed (exit %d)\n%s\n", mesh_status, log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory, error_code);
        return;
    }
    const int vis_status =
        run("--deferred --strata-sw --strata-sw-gbuffer --strata-sw-ab --strata-sw-skin " +
                common + "--golden \"" + mesh_png.string() + "\" --dump-frame \"" +
                vis_png.string() + "\"",
            vis_log);
    const std::string log = read_log(vis_log);
    CHECK(vis_status == 0);
    CHECK(log.find("visibility GBuffer:") != std::string::npos);
    // The fixture really uploaded a skin palette; a static fallback would silently pass the image
    // comparison because both paths would then agree on un-skinned geometry.
    CHECK(log.find("skinned/WPO palette") != std::string::npos);
    CHECK(log.find("[golden] PASS") != std::string::npos);
    CHECK(log.find("VUID") == std::string::npos);
    CHECK(log.find("validation error") == std::string::npos);
    CHECK(log.find("leaked") == std::string::npos);

    // The skinned fixture must differ from the static fixture; a silent fallback to the static
    // triangle list would still pass the per-run mesh comparison but would not exercise the
    // vertex stage. The CPU reference covered-pixel count is deterministic for each fixture.
    const int static_status =
        run("--deferred --strata-sw --strata-sw-gbuffer --strata-sw-ab " + common +
                "--dump-frame \"" + static_png.string() + "\"",
            static_log);
    const std::string static_text = read_log(static_log);
    CHECK(static_status == 0);
    CHECK(static_text.find("skinned/WPO palette") == std::string::npos);
    const u32 skin_covered = covered_count(log);
    const u32 static_covered = covered_count(static_text);
    std::printf("    720p A/B covered px: skinned %u, static %u\n", skin_covered,
                static_covered);
    CHECK(skin_covered > 0u);
    CHECK(static_covered > 0u);
    CHECK(skin_covered != static_covered);
    if (vis_status != 0) {
        std::printf("    skinned visibility capture failed (exit %d)\n%s\n", vis_status,
                    log.c_str());
    }
    if (static_status != 0) {
        std::printf("    static visibility capture failed (exit %d)\n%s\n", static_status,
                    static_text.c_str());
    }
    for (const std::string& line : [&] {
             std::vector<std::string> lines;
             std::istringstream stream(log);
             std::string current;
             while (std::getline(stream, current)) {
                 lines.push_back(current);
             }
             return lines;
         }()) {
        if (line.find("[golden]") != std::string::npos ||
            line.find("visibility GBuffer:") != std::string::npos ||
            line.find("CPU reference") != std::string::npos ||
            line.find("GPU readback") != std::string::npos) {
            std::printf("    %s\n", line.c_str());
        }
    }
    std::filesystem::remove_all(directory, error_code);
#endif
}

TEST_CASE(strata_sw_gpu_clear_matches_an_empty_cpu_image) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("strata_sw_gpu_clear_matches_an_empty_cpu_image");
        return;
    }
    if (!gpu.device().capabilities().compute || !gpu.device().capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_sw_gpu_clear_matches_an_empty_cpu_image: unavailable\n");
        return;
    }
    StrataSwPassDesc desc;
    desc.width = 32u;
    desc.height = 24u;
    desc.frame_slots = 1u;
    StrataSwPass pass;
    REQUIRE(pass.create(gpu.device(), test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR), desc));
    REQUIRE(pass.valid());
    REQUIRE(pass.set_triangles(std::span<const StrataSwTriangle>(), Mat4::identity()));
    bool recorded = false;
    REQUIRE(gpu.device().submit_immediate(
        [&](rhi::CommandList& commands) { recorded = pass.record(commands, 0u); }));
    REQUIRE(recorded);
    StrataSwImage image;
    REQUIRE(pass.readback(0u, image));
    REQUIRE(image.valid());
    CHECK(image.stats.triangles == 0u);
    CHECK(image.stats.covered == 0u);
    CHECK(image.stats.fragments == 0u);
    CHECK(image.keys == strata_sw_clear_image(32u, 24u).keys);
}
