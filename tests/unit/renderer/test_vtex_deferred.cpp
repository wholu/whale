#include "whale/asset/CookedTexture.h"
#include "whale/asset/VirtualTexture.h"
#include "whale/golden/Image.h"
#include "whale/renderer/VirtualTexture.h"
#include "whale/rhi/Device.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

using namespace whale;

namespace {

asset::CookedTexture make_bc7_texture(u32 width, u32 height, u32 seed) {
    asset::CookedTexture texture;
    texture.format = asset::TextureFormat::Bc7;
    texture.width = width;
    texture.height = height;
    texture.flags = asset::kTextureFlagSrgb;
    texture.alpha_mode = asset::TextureAlphaMode::Opaque;
    const u32 mips = asset::texture_mip_count(width, height);
    for (u32 level = 0; level < mips; ++level) {
        const u32 mip_width = std::max(1u, width >> level);
        const u32 mip_height = std::max(1u, height >> level);
        asset::CookedTextureMip mip;
        mip.width = mip_width;
        mip.height = mip_height;
        u64 size = 0;
        if (!asset::texture_mip_size(asset::TextureFormat::Bc7, mip_width, mip_height, size)) {
            return texture;
        }
        mip.row_pitch = static_cast<u32>(asset::texture_row_pitch(asset::TextureFormat::Bc7, mip_width));
        mip.bytes.resize(static_cast<usize>(size));
        for (usize index = 0; index < mip.bytes.size(); ++index) {
            seed = seed * 1664525u + 1013904223u;
            mip.bytes[index] = static_cast<u8>(seed >> 24);
        }
        texture.mips.push_back(std::move(mip));
    }
    return texture;
}

asset::CookedTexture make_astc_texture(u32 width, u32 height, u32 seed) {
    asset::CookedTexture texture;
    texture.format = asset::TextureFormat::Astc4x4;
    texture.width = width;
    texture.height = height;
    texture.flags = asset::kTextureFlagSrgb;
    texture.alpha_mode = asset::TextureAlphaMode::Opaque;
    const u32 mips = asset::texture_mip_count(width, height);
    for (u32 level = 0; level < mips; ++level) {
        const u32 mip_width = std::max(1u, width >> level);
        const u32 mip_height = std::max(1u, height >> level);
        asset::CookedTextureMip mip;
        mip.width = mip_width;
        mip.height = mip_height;
        u64 size = 0;
        if (!asset::texture_mip_size(asset::TextureFormat::Astc4x4, mip_width, mip_height, size)) {
            return texture;
        }
        mip.row_pitch =
            static_cast<u32>(asset::texture_row_pitch(asset::TextureFormat::Astc4x4, mip_width));
        mip.bytes.resize(static_cast<usize>(size));
        for (usize index = 0; index < mip.bytes.size(); ++index) {
            seed = seed * 1664525u + 1013904223u;
            mip.bytes[index] = static_cast<u8>(seed >> 24);
        }
        texture.mips.push_back(std::move(mip));
    }
    return texture;
}

asset::VtexBuildResult build(u32 width, u32 height, u32 seed = 0x12345678u) {
    const asset::CookedTexture source = make_bc7_texture(width, height, seed);
    asset::VtexBuildResult result;
    std::string error;
    if (!asset::build_virtual_texture(source, result, &error)) {
        CHECK(false);
    }
    return result;
}

asset::VtexBuildResult build_astc(u32 width, u32 height, u32 seed = 0x12345678u) {
    const asset::CookedTexture source = make_astc_texture(width, height, seed);
    asset::VtexBuildResult result;
    std::string error;
    if (!asset::build_virtual_texture(source, result, &error)) {
        CHECK(false);
    }
    return result;
}

std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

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
                                       (std::string(prefix) + std::to_string(static_cast<long long>(stamp)));
    std::filesystem::create_directories(path, error_code);
    return path;
}

bool write_bytes(const std::filesystem::path& path, const std::vector<u8>& bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        return false;
    }
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(file);
}

enum class SampleOutcome { Ok, Skipped, Failed };

struct SampleCapture {
    SampleOutcome outcome = SampleOutcome::Skipped;
    golden::Image image;
    std::string log;
    int exit_code = 0;
};

// Runs the PBR sample with an explicit .kvtex product. `deferred` adds
// `--deferred`; the caller passes `--vtex-file` in extra_args.
SampleCapture run_sample(const std::filesystem::path& directory, const std::string& name,
                         const std::string& extra_args, bool deferred) {
    SampleCapture capture;
#if !defined(WHALE_PBR_PATH)
    (void)directory;
    (void)name;
    (void)extra_args;
    (void)deferred;
    return capture;
#else
    if (!whale_gpu_test::ensure_gpu_test_lock()) {
        test::count_gpu_skip();
        std::printf("    SKIP vtex capture: GPU test lock unavailable\n");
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
    const std::string inner = "\"" + executable.string() + "\" --headless " +
                              (deferred ? "--deferred " : "") + extra_args + " --dump-frame \"" +
                              frame_path.string() + "\" > \"" + log_path.string() + "\" 2>&1";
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
        const bool unsupported = capture.log.find("deferred rendering is not supported") != std::string::npos;
        capture.outcome = (no_device || unsupported) ? SampleOutcome::Skipped : SampleOutcome::Failed;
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

u32 brightest_channel(const golden::Image& image) {
    u32 brightest = 0;
    for (usize index = 0; index + 3 < image.rgba.size(); index += 4) {
        brightest =
            std::max({brightest, static_cast<u32>(image.rgba[index]), static_cast<u32>(image.rgba[index + 1]),
                      static_cast<u32>(image.rgba[index + 2])});
    }
    return brightest;
}

// Parses the residency log line:
//   direct hit rate X% (A direct / B fallback / C miss)
// A non-zero A or B proves the CPU consumed at least one feedback request.
bool feedback_was_ingested(const std::string& log) {
    const std::string marker = "direct hit rate";
    const std::size_t at = log.rfind(marker);
    if (at == std::string::npos) {
        return false;
    }
    const std::size_t open = log.find('(', at);
    if (open == std::string::npos) {
        return false;
    }
    const char* cursor = log.c_str() + open + 1;
    const auto next_count = [&cursor]() {
        while (*cursor != '\0' && (*cursor < '0' || *cursor > '9')) {
            ++cursor;
        }
        unsigned long long value = 0;
        while (*cursor >= '0' && *cursor <= '9') {
            value = value * 10ull + static_cast<unsigned long long>(*cursor - '0');
            ++cursor;
        }
        return value;
    };
    const unsigned long long direct = next_count();
    const unsigned long long fallback = next_count();
    const unsigned long long miss = next_count();
    (void)miss;
    return direct + fallback > 0;
}

bool log_has(const std::string& log, const std::string& needle) {
    return log.find(needle) != std::string::npos;
}

std::size_t count_vuid(const std::string& log) {
    std::size_t count = 0;
    for (std::size_t at = log.find("VUID-"); at != std::string::npos; at = log.find("VUID-", at + 1)) {
        ++count;
    }
    return count;
}

bool images_identical(const golden::Image& a, const golden::Image& b) {
    return a.width == b.width && a.height == b.height && a.rgba == b.rgba;
}

// A 256x256 product has 4 pages at mip 0, one at mip 1, and a packed tail from
// mip 2. That keeps the CPU samples cheap and gives the GPU test a tail that is
// already resident at the mip its 64x64 derivative selects.
constexpr u32 kTestSize = 256;

} // namespace

TEST_CASE(vtex_deferred_mip_selection_and_cross_fade) {
    const asset::VtexBuildResult built = build(kTestSize, kTestSize);
    asset::VtexResidency residency;
    asset::VtexResidencyConfig config;
    config.atlas_slots = 8;
    config.budget_bytes = 8ull * asset::kVtexPageBytes;
    config.atlas_pages_x = 4;
    std::string error;
    REQUIRE(residency.create(built.asset, config, &error));
    REQUIRE(built.asset.tail_mip == 2u);

    const u32 parent = built.asset.page_table_index(1, 0, 0);
    const u32 tail = built.asset.page_table_index(built.asset.tail_mip, 0, 0);
    const u32 pages[] = {parent, tail};
    REQUIRE(residency.ingest_feedback(pages, 0) == 2u);
    std::vector<asset::VtexUpload> uploads;
    REQUIRE(residency.schedule(0, uploads));
    CHECK(uploads.size() == 2u);

    // rho = 256 * (2^lod / 256), so the continuous LOD is exactly `lod`.
    const auto derivative_for = [](f32 lod) { return std::exp2(lod) / static_cast<f32>(kTestSize); };

    const asset::VtexResidency::CpuTrilinearSample at_half = residency.sample_cpu_trilinear(
        0.3f, 0.3f, derivative_for(1.5f), 0.0f, 0.0f, derivative_for(1.5f), 0.0f);
    REQUIRE(at_half.valid);
    CHECK(at_half.mip_lower == 1u);
    CHECK(at_half.mip_upper == 2u);
    CHECK_NEAR(at_half.weight, 0.5f, 1.0e-4);
    CHECK(at_half.lower.valid);
    CHECK(at_half.upper.valid);
    // Mip 1 is a single direct page, so the lower half resolves it exactly.
    CHECK(at_half.lower.direct);
    CHECK(at_half.lower.page_index == parent);
    // Mip 2 is the packed tail.
    CHECK(at_half.upper.direct);
    CHECK(at_half.upper.entry.source_mip == built.asset.tail_mip);

    // On a mip boundary the blend weight is zero.
    const asset::VtexResidency::CpuTrilinearSample at_boundary = residency.sample_cpu_trilinear(
        0.3f, 0.3f, derivative_for(1.0f), 0.0f, 0.0f, derivative_for(1.0f), 0.0f);
    REQUIRE(at_boundary.valid);
    CHECK(at_boundary.mip_lower == 1u);
    CHECK(at_boundary.mip_upper == 2u);
    CHECK_NEAR(at_boundary.weight, 0.0f, 1.0e-4);

    // The derivative reduction is isotropic: the larger axis selects the
    // level, matching the shader's max(length(ddx), length(ddy)).
    const asset::VtexResidency::CpuTrilinearSample stretched = residency.sample_cpu_trilinear(
        0.3f, 0.3f, derivative_for(0.0f), 0.0f, 0.0f, derivative_for(2.0f), 0.0f);
    REQUIRE(stretched.valid);
    CHECK(stretched.mip_lower == 2u);
    CHECK_NEAR(stretched.lod, 2.0f, 1.0e-4);

    // At the bottom of mip 0 both taps collapse to one sample level.
    const asset::VtexResidency::CpuTrilinearSample finest = residency.sample_cpu_trilinear(
        0.75f, 0.75f, derivative_for(-4.0f), 0.0f, 0.0f, derivative_for(-4.0f), 0.0f);
    REQUIRE(finest.valid);
    CHECK(finest.mip_lower == 0u);
    CHECK(finest.mip_upper == 1u);
    CHECK_NEAR(finest.weight, 0.0f, 1.0e-4);
    // Page (1,1) of mip 0 has no direct page; the resident mip 1 parent serves
    // it through the ancestor sub-rectangle.
    CHECK(!finest.lower.direct);
    CHECK((finest.lower.entry.flags & asset::kVtexEntryValid) != 0);
    CHECK(finest.lower.entry.source_mip == 1u);
    CHECK(finest.lower.page_index == built.asset.page_table_index(0, 1, 1));
}

TEST_CASE(vtex_two_surfaces_do_not_alias) {
    const asset::VtexBuildResult built = build(kTestSize, kTestSize);
    asset::VtexResidencyConfig config;
    config.atlas_slots = 4;
    config.budget_bytes = 4ull * asset::kVtexPageBytes;
    config.atlas_pages_x = 2;
    std::string error;

    asset::VtexResidency first;
    asset::VtexResidency second;
    REQUIRE(first.create(built.asset, config, &error));
    REQUIRE(second.create(built.asset, config, &error));

    const u32 page_a = built.asset.page_table_index(1, 0, 0);
    const u32 page_b = built.asset.page_table_index(0, 1, 1);
    std::vector<asset::VtexUpload> uploads;
    REQUIRE(first.ingest_feedback(std::span<const u32>(&page_a, 1), 0) == 1u);
    REQUIRE(first.schedule(0, uploads));
    REQUIRE(second.ingest_feedback(std::span<const u32>(&page_b, 1), 0) == 1u);
    REQUIRE(second.schedule(0, uploads));

    // Independent residency: neither surface sees the other's page as direct.
    CHECK(first.resident(page_a));
    CHECK(!first.resident(page_b));
    CHECK(second.resident(page_b));
    CHECK(!second.resident(page_a));

    const u32 first_slot = first.slot_for(page_a);
    const u32 second_slot = second.slot_for(page_b);
    // Both allocators start from an empty atlas, but the entries are stored in
    // separate page tables; the important contract is that neither page table
    // claims the other surface's page as direct.
    asset::VtexPageTableEntry first_entry;
    asset::VtexPageTableEntry second_entry;
    REQUIRE(first.resolve(page_a, first_entry));
    REQUIRE(second.resolve(page_b, second_entry));
    CHECK((first_entry.flags & asset::kVtexEntryDirect) != 0);
    CHECK((second_entry.flags & asset::kVtexEntryDirect) != 0);
    CHECK(first_entry.slot == first_slot);
    CHECK(second_entry.slot == second_slot);

    // A page missing from one surface resolves through that surface's own
    // ancestor, never through the other surface's resident page.
    asset::VtexPageTableEntry fallback_entry;
    CHECK(first.resolve(page_b, fallback_entry));
    CHECK((fallback_entry.flags & asset::kVtexEntryDirect) == 0);
    CHECK(fallback_entry.source_mip > 0u);
    CHECK(!second.resolve(page_a, fallback_entry));
}

TEST_CASE(vtex_cpu_fallback_without_gpu) {
    // The CPU residency model and sampler are the fallback when no device is
    // available. A default-constructed runtime stays invalid and holds no
    // statistics; the product math still resolves from the tail page.
    renderer::VirtualTexture runtime;
    CHECK(!runtime.valid());
    CHECK(runtime.stats().resident_pages == 0u);
    CHECK(runtime.descriptor_set() == nullptr);

    const asset::VtexBuildResult built = build(128, 128);
    asset::VtexResidency residency;
    asset::VtexResidencyConfig config;
    config.atlas_slots = 1;
    config.budget_bytes = asset::kVtexPageBytes;
    std::string error;
    REQUIRE(residency.create(built.asset, config, &error));
    const u32 tail = built.asset.page_table_index(built.asset.tail_mip, 0, 0);
    REQUIRE(residency.ingest_feedback(std::span<const u32>(&tail, 1), 0) == 1u);
    std::vector<asset::VtexUpload> uploads;
    REQUIRE(residency.schedule(0, uploads));

    const asset::VtexResidency::CpuTrilinearSample sample =
        residency.sample_cpu_trilinear(0.5f, 0.5f, 1.0f / 128.0f, 0.0f, 0.0f, 1.0f / 128.0f, 0.0f);
    REQUIRE(sample.valid);
    CHECK(sample.lower.valid);
    CHECK(sample.lower.entry.source_mip >= built.asset.tail_mip);
}

TEST_CASE(vtex_deferred_gpu_sampling_uses_page_table) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("vtex_deferred_gpu_sampling_uses_page_table");
        return;
    }
    rhi::Device& device = gpu.device();

    const std::filesystem::path shader_dir = test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR);
    const std::vector<u8> vertex_code = whale_gpu_test::read_test_spirv("r0_fullscreen.vert.spv");
    const std::vector<u8> fragment_code = read_binary_file(shader_dir / "vtex_sample.frag.spv");
    if (vertex_code.empty() || fragment_code.empty() ||
        !std::filesystem::exists(shader_dir / "vtex_feedback.comp.spv")) {
        test::count_gpu_skip();
        std::printf("    SKIP vtex_deferred_gpu_sampling_uses_page_table: test shaders missing\n");
        return;
    }

    asset::VtexBuildResult built = build(kTestSize, kTestSize);
    // A colour that the random BC7 pages never produce, so a fallback sample is
    // trivially detectable.
    built.asset.fallback_color = {255, 0, 255, 255};

    renderer::VtexRuntimeOptions options;
    options.budget_bytes = 8ull * asset::kVtexPageBytes;
    options.max_uploads_per_frame = 8;
    renderer::VirtualTexture vtex;
    std::string error;
    REQUIRE(vtex.create(device, built.asset, options, shader_dir, &error));
    vtex.begin_frame(0);

    constexpr u32 kSize = 64;
    rhi::TextureDesc target_desc;
    target_desc.width = kSize;
    target_desc.height = kSize;
    target_desc.format = rhi::TextureFormat::Rgba8Unorm;
    target_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc;
    target_desc.name = "vtex_sample_target";
    auto target = device.create_texture(target_desc);
    REQUIRE(target != nullptr);

    rhi::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_spirv = vertex_code;
    pipeline_desc.fragment_spirv = fragment_code;
    const rhi::DescriptorSetLayout* layouts[] = {vtex.descriptor_set_layout()};
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.use_swapchain_format = false;
    pipeline_desc.color_format = rhi::TextureFormat::Rgba8Unorm;
    pipeline_desc.depth_attachment = false;
    pipeline_desc.depth_test = false;
    pipeline_desc.depth_write = false;
    pipeline_desc.cull_back_faces = false;
    auto pipeline = device.create_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u64 bytes = static_cast<u64>(kSize) * kSize * 4u;
    auto staging = device.create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);

    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        // Uploads the preloaded tail page and the page table before sampling.
        vtex.record_uploads(commands, 0);
        commands.transition(*target, rhi::TextureLayout::ColorAttachment);
        const rhi::ClearColor clear{0.0f, 0.0f, 0.0f, 1.0f};
        commands.begin_rendering(*target, nullptr, false, clear, false);
        commands.set_viewport(0.0f, 0.0f, static_cast<f32>(kSize), static_cast<f32>(kSize));
        commands.set_scissor(0, 0, kSize, kSize);
        commands.bind_pipeline(*pipeline);
        commands.bind_descriptor_set(0, *vtex.descriptor_set());
        commands.draw(3);
        commands.end_rendering();
        commands.transition(*target, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*target, *staging);
    });
    REQUIRE(submitted);

    std::vector<u8> pixels(static_cast<usize>(bytes));
    REQUIRE(staging->read(pixels.data(), bytes));
    usize magenta = 0;
    usize different = 0;
    u32 distinct_hash = 0;
    for (usize index = 0; index + 3 < pixels.size(); index += 4) {
        const bool is_fallback = pixels[index] == 255 && pixels[index + 1] == 0 && pixels[index + 2] == 255;
        if (is_fallback) {
            ++magenta;
        } else {
            ++different;
        }
        distinct_hash = distinct_hash * 16777619u ^ pixels[index];
        distinct_hash = distinct_hash * 16777619u ^ pixels[index + 1];
        distinct_hash = distinct_hash * 16777619u ^ pixels[index + 2];
    }
    // The virtual product is resident from creation (packed tail), so the whole
    // quad samples the page table and atlas, not the fallback colour.
    CHECK(different > 0u);
    CHECK(magenta == 0u);
    // Filtered BC7 output varies across the 64x64 quad (trilinear LOD 2).
    std::printf("    vtex GPU sample: %zu different pixels, hash %08x\n", different, distinct_hash);
    CHECK(distinct_hash != 0u);
}

TEST_CASE(vtex_astc_selection_and_bc7_fallback) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("vtex_astc_selection_and_bc7_fallback");
        return;
    }
    rhi::Device& device = gpu.device();
    const std::filesystem::path shader_dir = test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR);

    const asset::VtexBuildResult bc7 = build(kTestSize, kTestSize);
    const asset::VtexBuildResult astc = build_astc(kTestSize, kTestSize);
    REQUIRE(bc7.asset.format == asset::kVtexFormatBc7);
    REQUIRE(astc.asset.format == asset::kVtexFormatAstc4x4);
    CHECK(renderer::vtex_format_supported(device, bc7.asset));

    const bool astc_ok = renderer::vtex_format_supported(device, astc.asset);
    std::printf("    vtex ASTC 4x4 supported: %s\n", astc_ok ? "yes" : "no (BC7 fallback)");

    renderer::VtexRuntimeOptions options;
    options.budget_bytes = 8ull * asset::kVtexPageBytes;
    options.max_uploads_per_frame = 8;

    renderer::VirtualTexture bc7_runtime;
    std::string error;
    REQUIRE(bc7_runtime.create(device, bc7.asset, options, shader_dir, &error));

    renderer::VirtualTexture astc_runtime;
    error.clear();
    const bool astc_created = astc_runtime.create(device, astc.asset, options, shader_dir, &error);
    CHECK(astc_created == astc_ok);
    if (!astc_ok) {
        // The loader selects the BC7 sibling in this case; create() must reject
        // the unsupported product with a codec-specific message.
        CHECK(error.find("astc4x4") != std::string::npos);
    }
    CHECK(!error.empty() || astc_created);
}

TEST_CASE(vtex_aniso_tap_budget_selection) {
    const renderer::VtexAnisoBudget one = renderer::vtex_aniso_budget(0);
    CHECK(one.taps == 1u);
    CHECK(!one.enabled);
    CHECK_NEAR(one.max_aniso_log2, 0.0f, 1.0e-6);
    const renderer::VtexAnisoBudget two = renderer::vtex_aniso_budget(2);
    CHECK(two.taps == 2u);
    CHECK(two.enabled);
    CHECK_NEAR(two.max_aniso_log2, 1.0f, 1.0e-6);
    CHECK(renderer::vtex_aniso_budget(4).taps == 4u);
    CHECK_NEAR(renderer::vtex_aniso_budget(4).max_aniso_log2, 2.0f, 1.0e-6);
    CHECK(renderer::vtex_aniso_budget(8).taps == 8u);
    CHECK_NEAR(renderer::vtex_aniso_budget(8).max_aniso_log2, 3.0f, 1.0e-6);
    // The runtime never exceeds the shader's eight-tap array.
    CHECK(renderer::vtex_aniso_budget(64).taps == asset::kVtexMaxAnisoTaps);
}

TEST_CASE(vtex_deferred_umbra_bindless_parity) {
    const std::filesystem::path directory = make_temp_directory("whale_vtex_deferred_umbra_");
    const asset::VtexBuildResult built = build(kTestSize, kTestSize);
    const std::filesystem::path product = directory / "surface.kvtex";
    REQUIRE(write_bytes(product, built.bytes));

    const std::string common = "--umbra --vtex-file \"" + product.string() +
                               "\" --vtex-budget-mb 8 --vtex-uploads 8 --frames 6 "
                               "--deterministic --width 320 --height 180";
    const SampleCapture reference = run_sample(directory, "vtex_deferred_umbra", common, true);
    if (reference.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP vtex_deferred_umbra_bindless_parity: UMBRA/device unavailable\n");
        return;
    }
    REQUIRE(reference.outcome == SampleOutcome::Ok);
    CHECK(log_has(reference.log, "deferred GBuffer permutation"));
    CHECK(log_has(reference.log, "virtual texturing:"));
    CHECK(!log_has(reference.log, "--umbra ignored"));

    const SampleCapture bindless =
        run_sample(directory, "bindless_vtex_deferred_umbra", "--bindless " + common, true);
    if (bindless.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP vtex_deferred_umbra_bindless_parity: bindless unavailable\n");
        return;
    }
    REQUIRE(bindless.outcome == SampleOutcome::Ok);
    CHECK(log_has(bindless.log, "material path: bindless texture array"));
    CHECK(log_has(bindless.log, "virtual texturing:"));
    CHECK(!log_has(bindless.log, "--umbra ignored"));
    CHECK(count_vuid(reference.log) == 0u);
    CHECK(count_vuid(bindless.log) == 0u);
    if (!images_identical(reference.image, bindless.image)) {
        std::printf("    deferred+VTEX+Umbra bindless parity mismatch\n");
    }
    CHECK(images_identical(reference.image, bindless.image));
}

TEST_CASE(vtex_deferred_feedback_and_forward_still_work) {
    const std::filesystem::path directory = make_temp_directory("whale_vtex_deferred_");
    const asset::VtexBuildResult built = build(kTestSize, kTestSize);
    const std::filesystem::path product = directory / "surface.kvtex";
    REQUIRE(write_bytes(product, built.bytes));

    const std::string common = "--vtex-file \"" + product.string() +
                               "\" --vtex-budget-mb 8 --vtex-uploads 8 --frames 4 "
                               "--deterministic --width 320 --height 180";

    const SampleCapture deferred = run_sample(directory, "vtex_deferred", common, true);
    if (deferred.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP vtex_deferred_feedback_and_forward_still_work: no usable device\n");
        return;
    }
    REQUIRE(deferred.outcome == SampleOutcome::Ok);
    REQUIRE(deferred.image.valid());
    CHECK(brightest_channel(deferred.image) > 16);
    // The old forward-only warning must be gone.
    CHECK(!log_has(deferred.log, "--vtex uses the forward PBR path"));
    CHECK(!log_has(deferred.log, "deferred is ignored"));
    CHECK(log_has(deferred.log, "deferred GBuffer permutation"));
    CHECK(log_has(deferred.log, "deferred GBuffer path"));
    // Feedback ran through the deferred GBuffer depth and the CPU read it.
    CHECK(feedback_was_ingested(deferred.log));

    const SampleCapture forward = run_sample(directory, "vtex_forward", common, false);
    if (forward.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP vtex forward leg: no usable device\n");
        return;
    }
    REQUIRE(forward.outcome == SampleOutcome::Ok);
    REQUIRE(forward.image.valid());
    CHECK(brightest_channel(forward.image) > 16);
    CHECK(feedback_was_ingested(forward.log));
}

TEST_CASE(vtex_deferred_two_surfaces) {
    const std::filesystem::path directory = make_temp_directory("whale_vtex_two_surfaces_");
    const asset::VtexBuildResult built = build(kTestSize, kTestSize);
    const std::filesystem::path product = directory / "surface.kvtex";
    REQUIRE(write_bytes(product, built.bytes));

    const std::string args = "--vtex-file \"" + product.string() +
                             "\" --vtex-budget-mb 8 --vtex-uploads 8 --vtex-surfaces 2 "
                             "--frames 4 --deterministic --width 320 --height 180";
    const SampleCapture capture = run_sample(directory, "vtex_deferred_two", args, true);
    if (capture.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP vtex_deferred_two_surfaces: no usable device\n");
        return;
    }
    REQUIRE(capture.outcome == SampleOutcome::Ok);
    REQUIRE(capture.image.valid());
    CHECK(brightest_channel(capture.image) > 16);
    CHECK(log_has(capture.log, "virtual texturing: 2 surface(s), deferred GBuffer path"));
    // Both surfaces consume feedback independently.
    CHECK(feedback_was_ingested(capture.log));
}
