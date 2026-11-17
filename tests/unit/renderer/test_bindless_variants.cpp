// Bindless feature permutations: parity with the per-material combination, the compiled
// permutation matrix, and the one remaining fallback (GPU skin cache + bindless).
//
// The parity captures run the real sample twice with identical deterministic arguments. The
// only difference is --bindless, so a non-zero delta would mean the shared texture array changed
// the sampling path or the descriptor set order.

#include "whale/asset/CookedTexture.h"
#include "whale/asset/VirtualTexture.h"
#include "whale/golden/Image.h"
#include "whale/renderer/BindlessTextures.h"
#include "whale/rhi/Device.h"
#include "test_framework.h"
#include "test_paths.h"
#include "unit/rhi/gpu_test_context.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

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

std::filesystem::path make_temp_directory(const char* prefix) {
    std::error_code error_code;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path path = std::filesystem::temp_directory_path(error_code) /
                                       (std::string(prefix) +
                                        std::to_string(static_cast<long long>(stamp)));
    std::filesystem::create_directories(path, error_code);
    return path;
}

bool write_bytes(const std::filesystem::path& path, const std::vector<u8>& bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        return false;
    }
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(file);
}

bool log_has(const std::string& log, const std::string& needle) {
    return log.find(needle) != std::string::npos;
}

// A 256x256 BC7 source with a full mip chain is enough to cook one .kvtex product. The same
// product feeds both legs of a parity pair, so residency and feedback stay deterministic.
asset::VtexBuildResult build_vtex(u32 size = 256, u32 seed = 0x12345678u) {
    asset::CookedTexture texture;
    texture.format = asset::TextureFormat::Bc7;
    texture.width = size;
    texture.height = size;
    texture.flags = asset::kTextureFlagSrgb;
    texture.alpha_mode = asset::TextureAlphaMode::Opaque;
    const u32 mips = asset::texture_mip_count(size, size);
    for (u32 level = 0; level < mips; ++level) {
        const u32 mip_width = std::max(1u, size >> level);
        const u32 mip_height = std::max(1u, size >> level);
        asset::CookedTextureMip mip;
        mip.width = mip_width;
        mip.height = mip_height;
        u64 mip_size = 0;
        if (!asset::texture_mip_size(asset::TextureFormat::Bc7, mip_width, mip_height, mip_size)) {
            return {};
        }
        mip.row_pitch =
            static_cast<u32>(asset::texture_row_pitch(asset::TextureFormat::Bc7, mip_width));
        mip.bytes.resize(static_cast<usize>(mip_size));
        for (usize index = 0; index < mip.bytes.size(); ++index) {
            seed = seed * 1664525u + 1013904223u;
            mip.bytes[index] = static_cast<u8>(seed >> 24);
        }
        texture.mips.push_back(std::move(mip));
    }
    asset::VtexBuildResult result;
    std::string error;
    if (!asset::build_virtual_texture(texture, result, &error)) {
        return {};
    }
    return result;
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
    // Each sample subprocess owns a Vulkan device; take the suite-wide GPU lock so the runs
    // never overlap another test's GPU section.
    if (!whale_gpu_test::ensure_gpu_test_lock()) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless capture: GPU test lock unavailable\n");
        return capture;
    }
    const std::filesystem::path executable = test::absolute_path(WHALE_PBR_PATH);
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
            log_has(capture.log, "failed to create the Vulkan device");
        const bool unsupported = log_has(capture.log, "deferred rendering is not supported");
        capture.outcome = (no_device || unsupported) ? SampleOutcome::Skipped
                                                     : SampleOutcome::Failed;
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

// The sample logs the real reason when it cannot use the array. Only a missing descriptor-indexing
// feature (or a missing UMBRA feature) is a device skip; any other "--bindless ignored" reason
// would be a regression and must fail.
bool skipped_for_device(const SampleCapture& capture, bool needs_umbra) {
    if (capture.outcome != SampleOutcome::Ok) {
        return capture.outcome == SampleOutcome::Skipped;
    }
    if (log_has(capture.log, "--bindless ignored")) {
        return log_has(capture.log, "descriptor_indexing features are unavailable");
    }
    if (needs_umbra && log_has(capture.log, "--umbra ignored")) {
        return true;
    }
    return false;
}

void expect_parity(const golden::Image& reference, const golden::Image& actual,
                   const char* label) {
    REQUIRE(reference.valid());
    REQUIRE(actual.valid());
    REQUIRE(reference.width == actual.width);
    REQUIRE(reference.height == actual.height);

    golden::CompareOptions options;
    options.channel_tolerance = 0;
    options.max_bad_pixel_ratio = 0.0;
    options.min_ssim = 0.999999;
    options.max_ghost_ratio = 1.0;
    const golden::CompareResult result = golden::compare(reference, actual, options);
    std::printf("    %s parity: MAE %.9f, SSIM %.9f, max delta %u, bad pixels %llu\n", label,
                result.mae, result.ssim, result.max_channel_delta,
                static_cast<unsigned long long>(result.bad_pixels));
    CHECK(result.max_channel_delta == 0u);
    CHECK(result.bad_pixels == 0u);
    CHECK(result.mae <= 1.0e-9);
    CHECK(result.ssim >= 0.999999);
}

// One .kvtex fixture shared by the VTEX pairs inside a test.
struct VtexFixture {
    std::filesystem::path directory;
    std::filesystem::path product;
};

VtexFixture make_vtex_fixture(const char* prefix) {
    VtexFixture fixture;
    fixture.directory = make_temp_directory(prefix);
    const asset::VtexBuildResult built = build_vtex();
    fixture.product = fixture.directory / "surface.kvtex";
    (void)write_bytes(fixture.product, built.bytes);
    return fixture;
}

std::string vtex_args(const VtexFixture& fixture) {
    return "--vtex-file \"" + fixture.product.string() +
           "\" --vtex-budget-mb 8 --vtex-uploads 8 --frames 6 --deterministic "
           "--width 320 --height 180";
}

constexpr u32 kForwardPermutations = 32;
constexpr u32 kForwardFamilies = 8;
constexpr u32 kForwardModules = kForwardPermutations * kForwardFamilies;

std::filesystem::path sample_shader_directory() {
#if defined(WHALE_PBR_PATH)
    return test::absolute_path(WHALE_PBR_PATH).parent_path() / "shaders";
#else
    return {};
#endif
}

bool spirv_module_ok(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    std::array<u8, 4> magic{};
    file.read(reinterpret_cast<char*>(magic.data()), static_cast<std::streamsize>(magic.size()));
    return file.gcount() == static_cast<std::streamsize>(magic.size()) &&
           magic[0] == 0x03 && magic[1] == 0x02 && magic[2] == 0x23 && magic[3] == 0x07;
}

} // namespace

TEST_CASE(bindless_variant_selection_matrix) {
    rhi::DeviceCapabilities capabilities;
    capabilities.descriptor_indexing = true;
    capabilities.descriptor_indexing_nonuniform = true;
    capabilities.descriptor_indexing_partially_bound = true;
    capabilities.descriptor_indexing_update_after_bind = true;
    capabilities.max_bindless_textures = 64;

    const char* conflict = "stale";
    CHECK(renderer::select_material_path(true, capabilities, false, false, false, &conflict) ==
          renderer::MaterialPath::Bindless);
    CHECK(std::strcmp(conflict, "") == 0);
    CHECK(renderer::select_material_path(true, capabilities, true, false, false, &conflict) ==
          renderer::MaterialPath::Bindless);
    CHECK(renderer::select_material_path(true, capabilities, false, true, false, &conflict) ==
          renderer::MaterialPath::Bindless);
    CHECK(renderer::select_material_path(true, capabilities, true, true, false, &conflict) ==
          renderer::MaterialPath::Bindless);
    CHECK(renderer::select_material_path(true, capabilities, true, true, true, &conflict) ==
          renderer::MaterialPath::PerMaterialSets);
    CHECK(std::strstr(conflict, "skin cache") != nullptr);
}

TEST_CASE(bindless_shader_permutation_matrix) {
#if !defined(WHALE_PBR_PATH)
    test::count_gpu_skip();
    std::printf("    SKIP bindless_shader_permutation_matrix: sample path is not configured\n");
#else
    const std::filesystem::path shaders = sample_shader_directory();
    if (!std::filesystem::exists(shaders)) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_shader_permutation_matrix: shaders are not built\n");
        return;
    }

    struct Family {
        const char* directory;
        const char* prefix;
    };
    const Family families[] = {
        {"", "pbr"},                    // per-material forward
        {"umbra", "pbr"},               // per-material forward + UMBRA
        {"bindless", "pbr"},            // BINDLESS
        {"bindless_umbra", "pbr"},      // BINDLESS + UMBRA
        {"bindless_vtex", "pbr"},       // BINDLESS + VIRTUAL_TEXTURE
        {"bindless_vtex_umbra", "pbr"}, // BINDLESS + VIRTUAL_TEXTURE + UMBRA
        {"", "pbr_vtex"},               // VIRTUAL_TEXTURE
        {"", "pbr_vtex_umbra"},         // VIRTUAL_TEXTURE + UMBRA
    };

    u32 modules = 0;
    for (const Family& family : families) {
        const std::filesystem::path directory = shaders / family.directory;
        for (u32 permutation = 0; permutation < kForwardPermutations; ++permutation) {
            const std::filesystem::path module =
                directory / (std::string(family.prefix) + "." + std::to_string(permutation) +
                             ".frag.spv");
            const bool ok = std::filesystem::exists(module) && spirv_module_ok(module);
            CHECK(ok);
            if (ok) {
                ++modules;
            }
        }
    }
    std::printf("    forward PBR modules: %u/%u across %u families\n", modules, kForwardModules,
                kForwardFamilies);
    CHECK(modules == kForwardModules);

    // The deferred permutations add one module per bindless/texture combination. The bindless
    // VTEX module is the new GBuffer case; all four must carry the SPIR-V magic.
    const char* gbuffer_modules[] = {"gbuffer.frag.spv", "gbuffer_vtex.frag.spv",
                                     "gbuffer_bindless.frag.spv",
                                     "gbuffer_bindless_vtex.frag.spv"};
    u32 gbuffer_count = 0;
    for (const char* name : gbuffer_modules) {
        const bool ok = spirv_module_ok(shaders / name);
        CHECK(ok);
        if (ok) {
            ++gbuffer_count;
        }
    }
    std::printf("    GBuffer modules: %u/4\n", gbuffer_count);
    CHECK(gbuffer_count == 4u);
#endif
}

TEST_CASE(bindless_umbra_matches_umbra) {
    const std::filesystem::path directory = make_temp_directory("whale_bindless_umbra_");
    const std::string common =
        "--umbra --frames 8 --deterministic --width 320 --height 180";
    const SampleCapture reference = run_sample(directory, "umbra", common);
    if (skipped_for_device(reference, true)) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_umbra_matches_umbra: UMBRA/device unavailable\n");
        return;
    }
    REQUIRE(reference.outcome == SampleOutcome::Ok);
    REQUIRE(!log_has(reference.log, "--bindless ignored"));

    const SampleCapture bindless = run_sample(directory, "bindless_umbra", "--bindless " + common);
    if (skipped_for_device(bindless, true)) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_umbra_matches_umbra: bindless UMBRA unavailable\n");
        return;
    }
    REQUIRE(bindless.outcome == SampleOutcome::Ok);
    REQUIRE(log_has(bindless.log, "material path: bindless texture array"));
    REQUIRE(!log_has(bindless.log, "--umbra ignored"));
    expect_parity(reference.image, bindless.image, "--bindless --umbra");
}

TEST_CASE(bindless_vtex_matches_vtex) {
    const VtexFixture fixture = make_vtex_fixture("whale_bindless_vtex_");
    REQUIRE(!fixture.product.empty());
    const std::string common = vtex_args(fixture);
    const SampleCapture reference = run_sample(fixture.directory, "vtex", common);
    if (skipped_for_device(reference, false)) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_vtex_matches_vtex: device unavailable\n");
        return;
    }
    REQUIRE(reference.outcome == SampleOutcome::Ok);
    REQUIRE(log_has(reference.log, "virtual texturing:"));

    const SampleCapture bindless =
        run_sample(fixture.directory, "bindless_vtex", "--bindless " + common);
    if (skipped_for_device(bindless, false)) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_vtex_matches_vtex: bindless unavailable\n");
        return;
    }
    REQUIRE(bindless.outcome == SampleOutcome::Ok);
    REQUIRE(log_has(bindless.log, "material path: bindless texture array"));
    REQUIRE(log_has(bindless.log, "virtual texturing:"));
    expect_parity(reference.image, bindless.image, "--bindless --vtex");
}

TEST_CASE(bindless_vtex_deferred_matches_vtex_deferred) {
    const VtexFixture fixture = make_vtex_fixture("whale_bindless_vtex_deferred_");
    REQUIRE(!fixture.product.empty());
    const std::string common = "--deferred " + vtex_args(fixture);
    const SampleCapture reference = run_sample(fixture.directory, "vtex_deferred", common);
    if (skipped_for_device(reference, false)) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_vtex_deferred_matches_vtex_deferred: device unavailable\n");
        return;
    }
    REQUIRE(reference.outcome == SampleOutcome::Ok);
    REQUIRE(log_has(reference.log, "deferred GBuffer permutation"));

    const SampleCapture bindless =
        run_sample(fixture.directory, "bindless_vtex_deferred", "--bindless " + common);
    if (skipped_for_device(bindless, false)) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_vtex_deferred_matches_vtex_deferred: bindless unavailable\n");
        return;
    }
    REQUIRE(bindless.outcome == SampleOutcome::Ok);
    REQUIRE(log_has(bindless.log, "material path: bindless texture array"));
    REQUIRE(log_has(bindless.log, "deferred GBuffer permutation"));
    expect_parity(reference.image, bindless.image, "--deferred --bindless --vtex");
}

TEST_CASE(bindless_vtex_umbra_matches_vtex_umbra) {
    const VtexFixture fixture = make_vtex_fixture("whale_bindless_vtex_umbra_");
    REQUIRE(!fixture.product.empty());
    const std::string common = "--umbra " + vtex_args(fixture);
    const SampleCapture reference = run_sample(fixture.directory, "vtex_umbra", common);
    if (skipped_for_device(reference, true)) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_vtex_umbra_matches_vtex_umbra: UMBRA/device unavailable\n");
        return;
    }
    REQUIRE(reference.outcome == SampleOutcome::Ok);

    const SampleCapture bindless =
        run_sample(fixture.directory, "bindless_vtex_umbra", "--bindless " + common);
    if (skipped_for_device(bindless, true)) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_vtex_umbra_matches_vtex_umbra: bindless unavailable\n");
        return;
    }
    REQUIRE(bindless.outcome == SampleOutcome::Ok);
    REQUIRE(log_has(bindless.log, "material path: bindless texture array"));
    REQUIRE(log_has(bindless.log, "virtual texturing:"));
    REQUIRE(!log_has(bindless.log, "--umbra ignored"));
    expect_parity(reference.image, bindless.image, "--bindless --vtex --umbra");
}

TEST_CASE(bindless_gpu_skin_keeps_the_fallback) {
    const std::filesystem::path directory = make_temp_directory("whale_bindless_skin_");
    const SampleCapture capture = run_sample(
        directory, "bindless_skin",
        "--bindless --gpu-skin --frames 2 --deterministic --width 160 --height 90");
    if (skipped_for_device(capture, false)) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_gpu_skin_keeps_the_fallback: device unavailable\n");
        return;
    }
    REQUIRE(capture.outcome == SampleOutcome::Ok);
    // The GPU skin cache owns set 4, so the request keeps the per-material path and says why.
    CHECK(log_has(capture.log, "--bindless ignored"));
    CHECK(log_has(capture.log, "skin cache"));
    CHECK(log_has(capture.log, "per-material descriptor sets (fallback)"));
}
