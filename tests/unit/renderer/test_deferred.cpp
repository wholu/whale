#include "whale/golden/Image.h"
#include "whale/renderer/DeferredLighting.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/GBuffer.h"
#include "whale/rhi/Device.h"
#include "unit/rhi/gpu_test_context.h"
#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace whale;

namespace {

bool has_usage(rhi::TextureUsage usage, rhi::TextureUsage bit) {
    return (static_cast<u32>(usage) & static_cast<u32>(bit)) != 0;
}

[[maybe_unused]] std::string read_text_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

} // namespace

TEST_CASE(gbuffer_format_contract) {
    using namespace renderer;

    CHECK(GBufferFormats::kColorTargetCount == 4);
    CHECK(GBufferFormats::kAlbedo == rhi::TextureFormat::Rgba8Srgb);
    CHECK(GBufferFormats::kNormal == rhi::TextureFormat::Rgba16Float);
    CHECK(GBufferFormats::kMaterial == rhi::TextureFormat::Rgba8Unorm);
    CHECK(GBufferFormats::kVelocity == rhi::TextureFormat::Rg16Float);
    CHECK(GBufferFormats::kDepth == rhi::TextureFormat::Depth32Float);

    const std::array<rhi::TextureFormat, 4> formats = GBufferFormats::color_formats();
    CHECK(formats[0] == GBufferFormats::kAlbedo);
    CHECK(formats[1] == GBufferFormats::kNormal);
    CHECK(formats[2] == GBufferFormats::kMaterial);
    CHECK(formats[3] == GBufferFormats::kVelocity);

    const GBufferTextureDescs descs = gbuffer_texture_descs(1280, 720);
    for (const rhi::TextureDesc* color : {&descs.albedo, &descs.normal, &descs.material,
                                          &descs.velocity}) {
        CHECK(color->width == 1280);
        CHECK(color->height == 720);
        CHECK(has_usage(color->usage, rhi::TextureUsage::ColorAttachment));
        CHECK(has_usage(color->usage, rhi::TextureUsage::Sampled));
        // GBuffer color targets are never transfer sources in the hot path.
        CHECK(!has_usage(color->usage, rhi::TextureUsage::DepthAttachment));
    }
    CHECK(has_usage(descs.depth.usage, rhi::TextureUsage::DepthAttachment));
    CHECK(has_usage(descs.depth.usage, rhi::TextureUsage::Sampled));
    CHECK(!has_usage(descs.depth.usage, rhi::TextureUsage::ColorAttachment));
}

TEST_CASE(deferred_pass_contract) {
    using namespace renderer;
    CHECK(DeferredLightingPass::kPassCount == 1);
    CHECK(DeferredLightingPass::kDescriptorSetCount == 9);
    CHECK(DeferredLightingPass::Bindings::kFrameSet == 0);
    CHECK(DeferredLightingPass::Bindings::kGBufferSet == 1);
    CHECK(DeferredLightingPass::Bindings::kIblSet == 2);
    CHECK(DeferredLightingPass::Bindings::kShadowSet == 3);
    CHECK(DeferredLightingPass::Bindings::kOutputSet == 4);
    CHECK(DeferredLightingPass::Bindings::kDecalSet == 5);
    CHECK(DeferredLightingPass::Bindings::kProbeSet == 6);
    CHECK(DeferredLightingPass::Bindings::kLayeredSet == 7);
    CHECK(DeferredLightingPass::Bindings::kAmbientSet == 8);
    // R1 consumes only the no-shadow bit from the GBuffer flags byte.
    CHECK(static_cast<u32>(GBufferMaterialFlag::NoShadow) == 1u);
}

TEST_CASE(frame_graph_mrt_attachment_contract) {
    using namespace renderer;

    // Valid prefixes: 1, 2, 3 and 4 color targets, with an optional depth attachment.
    FrameGraph::RasterTargets targets;
    targets.color = 10;
    CHECK(FrameGraph::validate_raster_targets(targets));
    targets.color1 = 11;
    CHECK(FrameGraph::validate_raster_targets(targets));
    targets.color2 = 12;
    CHECK(FrameGraph::validate_raster_targets(targets));
    targets.color3 = 13;
    CHECK(FrameGraph::validate_raster_targets(targets));
    targets.depth = 14;
    CHECK(FrameGraph::validate_raster_targets(targets));

    // A gap at color2: color2 is set while color1 is not.
    std::string error;
    FrameGraph::RasterTargets gap2;
    gap2.color = 10;
    gap2.color2 = 12;
    CHECK(!FrameGraph::validate_raster_targets(gap2, &error));
    CHECK(error.find("contiguous") != std::string::npos);
    error.clear();

    // A gap at color3: color3 is set while color2 (and therefore color1) is not.
    FrameGraph::RasterTargets gap3;
    gap3.color = 10;
    gap3.color1 = 11;
    gap3.color3 = 13;
    CHECK(!FrameGraph::validate_raster_targets(gap3, &error));
    CHECK(error.find("contiguous") != std::string::npos);
    error.clear();

    // The imported backbuffer is single-target.
    FrameGraph::RasterTargets backbuffer;
    backbuffer.color = FrameGraph::kBackbuffer;
    backbuffer.color1 = 11;
    CHECK(!FrameGraph::validate_raster_targets(backbuffer, &error));
    CHECK(error.find("single-target") != std::string::npos);
    error.clear();

    // A texture cannot be bound twice, including as both color and depth.
    FrameGraph::RasterTargets duplicate;
    duplicate.color = 10;
    duplicate.color1 = 10;
    CHECK(!FrameGraph::validate_raster_targets(duplicate, &error));
    CHECK(error.find("more than one attachment") != std::string::npos);
    error.clear();
    FrameGraph::RasterTargets color_depth;
    color_depth.color = 10;
    color_depth.depth = 10;
    CHECK(!FrameGraph::validate_raster_targets(color_depth, &error));
    CHECK(error.find("more than one attachment") != std::string::npos);
    error.clear();

    // The backbuffer may not appear as any extra color or depth attachment either.
    FrameGraph::RasterTargets backbuffer_extra;
    backbuffer_extra.color = 10;
    backbuffer_extra.color1 = FrameGraph::kBackbuffer;
    CHECK(!FrameGraph::validate_raster_targets(backbuffer_extra, &error));
    CHECK(error.find("backbuffer") != std::string::npos);
    error.clear();
    FrameGraph::RasterTargets backbuffer_depth;
    backbuffer_depth.color = 10;
    backbuffer_depth.depth = FrameGraph::kBackbuffer;
    CHECK(!FrameGraph::validate_raster_targets(backbuffer_depth, &error));
    CHECK(error.find("backbuffer") != std::string::npos);

    // A missing color target is rejected as well.
    CHECK(!FrameGraph::validate_raster_targets(FrameGraph::RasterTargets{}, nullptr));
}

TEST_CASE(rhi_mrt_four_color_attachments) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_mrt_four_color_attachments");
        return;
    }
    rhi::Device& device = gpu.device();

    constexpr u32 kSize = 16;
    rhi::TextureDesc target_desc;
    target_desc.width = kSize;
    target_desc.height = kSize;
    target_desc.format = rhi::TextureFormat::Rgba8Unorm;
    target_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc;
    std::array<std::unique_ptr<rhi::Texture>, 4> targets;
    for (u32 index = 0; index < 4; ++index) {
        target_desc.name = "r1-mrt";
        targets[index] = device.create_texture(target_desc);
        REQUIRE(targets[index] != nullptr);
    }

    const std::vector<u8> vertex_code = whale_gpu_test::read_test_spirv("r0_fullscreen.vert.spv");
    const std::vector<u8> fragment_code = whale_gpu_test::read_test_spirv("r0_solid.frag.spv");
    REQUIRE(!vertex_code.empty());
    REQUIRE(!fragment_code.empty());

    rhi::PipelineDesc desc;
    desc.vertex_spirv = vertex_code;
    desc.fragment_spirv = fragment_code;
    desc.use_swapchain_format = false;
    desc.color_format = rhi::TextureFormat::Rgba8Unorm;
    desc.color_format1 = rhi::TextureFormat::Rgba8Unorm;
    desc.color_format2 = rhi::TextureFormat::Rgba8Unorm;
    desc.color_format3 = rhi::TextureFormat::Rgba8Unorm;
    desc.color_attachment_count = 4;
    desc.depth_attachment = false;
    desc.depth_test = false;
    desc.depth_write = false;
    auto pipeline = device.create_pipeline(desc);
    REQUIRE(pipeline != nullptr);

    const u64 bytes = static_cast<u64>(kSize) * kSize * 4u;
    auto staging = device.create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);

    const rhi::ClearColor blue{0.0f, 0.0f, 1.0f, 1.0f};
    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        for (auto& target : targets) {
            commands.transition(*target, rhi::TextureLayout::ColorAttachment);
        }
        rhi::Texture* colors[4] = {targets[0].get(), targets[1].get(), targets[2].get(),
                                   targets[3].get()};
        commands.begin_rendering_mrt(std::span<rhi::Texture* const>(colors, 4), nullptr, false, blue,
                                     false);
        commands.set_viewport(0.0f, 0.0f, static_cast<f32>(kSize), static_cast<f32>(kSize));
        commands.set_scissor(0, 0, kSize, kSize);
        commands.bind_pipeline(*pipeline);
        commands.draw(3);
        commands.end_rendering();
        commands.transition(*targets[0], rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*targets[0], *staging);
    });
    REQUIRE(submitted);

    std::vector<u8> pixels(static_cast<usize>(bytes));
    REQUIRE(staging->read(pixels.data(), bytes));
    // The fullscreen triangle covers every pixel; the fragment writes opaque red.
    CHECK(pixels[0] == 255);
    CHECK(pixels[1] == 0);
    CHECK(pixels[2] == 0);
    CHECK(pixels[3] == 255);
}

TEST_CASE(deferred_graph_compiles) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("deferred_graph_compiles");
        return;
    }
    rhi::Device& device = gpu.device();

    renderer::FrameGraph graph(device);
    const renderer::GBufferTargets gbuffer = renderer::add_gbuffer_targets(graph, 64, 64);
    REQUIRE(gbuffer.valid());

    renderer::FrameGraph::RasterTargets targets;
    targets.color = gbuffer.albedo;
    targets.color1 = gbuffer.normal;
    targets.color2 = gbuffer.material;
    targets.color3 = gbuffer.velocity;
    targets.depth = gbuffer.depth;
    graph.add_raster_pass("gbuffer", targets, [](rhi::CommandList&) {});

    rhi::TextureDesc lit_desc;
    lit_desc.width = 64;
    lit_desc.height = 64;
    lit_desc.format = rhi::TextureFormat::Rgba16Float;
    lit_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    lit_desc.name = "test_deferred_lit";
    const renderer::TextureHandle lit = graph.create_texture(lit_desc);
    REQUIRE(lit != renderer::FrameGraph::kInvalid);

    const std::array<renderer::TextureHandle, 4> reads = {
        gbuffer.albedo, gbuffer.normal, gbuffer.material, gbuffer.depth};
    const std::array<renderer::TextureHandle, 1> writes = {lit};
    graph.add_compute_pass("deferred.lighting", reads, writes, [](rhi::CommandList&) {});
    graph.add_side_effect(lit);
    graph.compile();

    CHECK(graph.pass_count() == 2);
    // Both passes survive: lighting is an explicit side effect and the GBuffer feeds it.
    CHECK(graph.live_pass_count() == 2);
}

TEST_CASE(frame_graph_orders_a_first_pass_producer_before_its_reader) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("frame_graph_orders_a_first_pass_producer_before_its_reader");
        return;
    }
    rhi::Device& device = gpu.device();
    renderer::FrameGraph graph(device);

    const auto make_storage_texture = [&](const char* name) {
        rhi::TextureDesc desc;
        desc.width = 8;
        desc.height = 8;
        desc.format = rhi::TextureFormat::Rgba8Unorm;
        desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
        desc.name = name;
        return graph.create_texture(desc);
    };
    const renderer::TextureHandle a = make_storage_texture("first_pass_producer");
    const renderer::TextureHandle b = make_storage_texture("first_pass_consumer");
    const renderer::TextureHandle gate_target = make_storage_texture("first_pass_gate");
    REQUIRE(a != renderer::FrameGraph::kInvalid);
    REQUIRE(b != renderer::FrameGraph::kInvalid);
    REQUIRE(gate_target != renderer::FrameGraph::kInvalid);

    const std::array<renderer::TextureHandle, 0> no_reads{};
    const std::array<renderer::TextureHandle, 1> write_a{a};
    const std::array<renderer::TextureHandle, 1> read_a{a};
    const std::array<renderer::TextureHandle, 1> write_b{b};
    const std::array<renderer::TextureHandle, 1> write_gate{gate_target};
    graph.add_compute_pass("producer", no_reads, write_a, [](rhi::CommandList&) {});
    graph.add_compute_pass("consumer", read_a, write_b, [](rhi::CommandList&) {});
    graph.add_compute_pass("gate", no_reads, write_gate, [](rhi::CommandList&) {});
    // Give the producer a non-zero indegree so the priority queue cannot hide a missing RAW
    // edge by simply preferring the lowest index. `producer` is pass 0 and must still run
    // before `consumer` (pass 1).
    graph.add_pass_dependency("producer", "gate");
    graph.add_side_effect(b);
    graph.add_side_effect(gate_target);
    graph.compile();

    REQUIRE(graph.pass_count() == 3u);
    REQUIRE(graph.live_pass_count() == 3u);
    const std::span<const u32> order = graph.execution_order();
    const auto position = [&](u32 index) {
        return std::find(order.begin(), order.end(), index);
    };
    const auto producer = position(0u);
    const auto consumer = position(1u);
    const auto gate = position(2u);
    REQUIRE(producer != order.end());
    REQUIRE(consumer != order.end());
    REQUIRE(gate != order.end());
    // The producer writes `a`, the consumer reads it (RAW), and the gate was declared later.
    CHECK(gate < producer);
    CHECK(producer < consumer);

    // compile() is idempotent: a second call must not append the order again.
    graph.compile();
    CHECK(graph.live_pass_count() == 3u);
    CHECK(graph.execution_order().size() == 3u);
}

TEST_CASE(frame_graph_keeps_a_late_transient_producer_live_and_first) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("frame_graph_keeps_a_late_transient_producer_live_and_first");
        return;
    }
    rhi::Device& device = gpu.device();
    renderer::FrameGraph graph(device);
    const renderer::TextureHandle backbuffer = graph.import_backbuffer();
    REQUIRE(backbuffer == renderer::FrameGraph::kBackbuffer);

    rhi::TextureDesc desc;
    desc.width = 8;
    desc.height = 8;
    desc.format = rhi::TextureFormat::Rgba8Unorm;
    desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    desc.name = "late_transient_producer";
    const renderer::TextureHandle a = graph.create_texture(desc);
    REQUIRE(a != renderer::FrameGraph::kInvalid);

    // Pass 0 consumes A and presents through the imported backbuffer. Pass 1 produces A but is
    // declared afterwards, so the reverse liveness scan cannot see the consumer's read yet.
    graph.add_raster_pass("frame_graph.consumer", backbuffer, false, {0.0f, 0.0f, 0.0f, 1.0f},
                          [](rhi::CommandList&) {});
    graph.add_read("frame_graph.consumer", a);
    const std::array<renderer::TextureHandle, 0> no_reads{};
    const std::array<renderer::TextureHandle, 1> write_a{a};
    graph.add_compute_pass("frame_graph.producer", no_reads, write_a, [](rhi::CommandList&) {});

    graph.compile();

    REQUIRE(graph.pass_count() == 2u);
    REQUIRE(graph.live_pass_count() == 2u);
    const std::span<const u32> order = graph.execution_order();
    const auto position = [&](u32 index) {
        return std::find(order.begin(), order.end(), index);
    };
    const auto consumer = position(0u);
    const auto producer = position(1u);
    REQUIRE(producer != order.end());
    REQUIRE(consumer != order.end());
    // A is a transient with no previous-frame contents, so the late writer is the producer of
    // the value pass 0 reads: it must run first, not be treated as a WAR clobber after pass 0.
    CHECK(producer < consumer);
}

TEST_CASE(frame_graph_side_effect_keeps_a_history_writer_live) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("frame_graph_side_effect_keeps_a_history_writer_live");
        return;
    }
    rhi::Device& device = gpu.device();
    renderer::FrameGraph graph(device);

    const auto make_texture = [&](const char* name) {
        rhi::TextureDesc desc;
        desc.width = 8;
        desc.height = 8;
        desc.format = rhi::TextureFormat::Rgba16Float;
        desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
        desc.name = name;
        return graph.create_texture(desc);
    };
    const renderer::TextureHandle resolved = make_texture("history_resolved");
    const renderer::TextureHandle history = make_texture("history_copy");
    REQUIRE(resolved != renderer::FrameGraph::kInvalid);
    REQUIRE(history != renderer::FrameGraph::kInvalid);

    const std::array<renderer::TextureHandle, 0> no_reads{};
    const std::array<renderer::TextureHandle, 1> write_resolved{resolved};
    graph.add_compute_pass("frame_graph.resolve", no_reads, write_resolved,
                           [](rhi::CommandList&) {});
    graph.add_copy_pass("frame_graph.history", resolved, history);
    // The copy only feeds the next frame; no pass samples it in this graph.
    graph.add_side_effect(history);
    graph.compile();

    REQUIRE(graph.pass_count() == 2u);
    REQUIRE(graph.live_pass_count() == 2u);
    const std::span<const u32> order = graph.execution_order();
    const auto position = [&](u32 index) {
        return std::find(order.begin(), order.end(), index);
    };
    REQUIRE(position(0u) != order.end());
    REQUIRE(position(1u) != order.end());
    CHECK(position(0u) < position(1u));
}

TEST_CASE(frame_graph_rejects_non_contiguous_mrt) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("framegraph_rejects_non_contiguous_mrt");
        return;
    }
    rhi::Device& device = gpu.device();
    renderer::FrameGraph graph(device);
    renderer::TextureHandle backbuffer = graph.import_backbuffer();
    REQUIRE(backbuffer == renderer::FrameGraph::kBackbuffer);

    const auto make_target = [&](const char* name) {
        rhi::TextureDesc desc;
        desc.width = 16;
        desc.height = 16;
        desc.format = rhi::TextureFormat::Rgba8Unorm;
        desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        desc.name = name;
        return graph.create_texture(desc);
    };
    const renderer::TextureHandle c0 = make_target("fg_contract_c0");
    const renderer::TextureHandle c1 = make_target("fg_contract_c1");
    const renderer::TextureHandle c2 = make_target("fg_contract_c2");
    const renderer::TextureHandle c3 = make_target("fg_contract_c3");
    REQUIRE(c0 != renderer::FrameGraph::kInvalid);
    REQUIRE(c1 != renderer::FrameGraph::kInvalid);
    REQUIRE(c2 != renderer::FrameGraph::kInvalid);
    REQUIRE(c3 != renderer::FrameGraph::kInvalid);

    renderer::FrameGraph::RasterTargets valid;
    valid.color = c0;
    valid.color1 = c1;
    valid.color2 = c2;
    valid.color3 = c3;
    graph.add_raster_pass("mrt.valid", valid, [](rhi::CommandList&) {});
    graph.add_side_effect(c0);
    graph.add_side_effect(c1);
    graph.add_side_effect(c2);
    graph.add_side_effect(c3);
    CHECK(graph.pass_count() == 1);

    // Both gap shapes are rejected before a pass is added: the graph must never record
    // begin_rendering_mrt() with a null attachment in the middle of the chain.
    renderer::FrameGraph::RasterTargets gap2;
    gap2.color = c0;
    gap2.color2 = c2;
    graph.add_raster_pass("mrt.gap2", gap2, [](rhi::CommandList&) {});
    CHECK(graph.pass_count() == 1);

    renderer::FrameGraph::RasterTargets gap3;
    gap3.color = c0;
    gap3.color1 = c1;
    gap3.color3 = c3;
    graph.add_indirect_pass("mrt.gap3", gap3, [](rhi::CommandList&) {});
    CHECK(graph.pass_count() == 1);
    graph.compile();
    CHECK(graph.live_pass_count() == 1);

    // DOT debug output still names every attachment slot of a valid MRT pass.
    const std::filesystem::path dot_path =
        test::process_temp_directory("whale_framegraph_mrt_contract") / "graph.dot";
    graph.dump_dot(dot_path.string());
    const std::string dot = read_text_file(dot_path);
    std::filesystem::remove(dot_path);
    CHECK(dot.find("mrt.valid") != std::string::npos);
    CHECK(dot.find("write1") != std::string::npos);
    CHECK(dot.find("write2") != std::string::npos);
    CHECK(dot.find("write3") != std::string::npos);
}

// End-to-end smoke and parity tests. `whale_pbr --deferred` must produce a non-black frame and must
// match the forward path on the static PBR sample scene (same fixed camera, same post chain).
// Both skip when the sample cannot create a Vulkan device or the device lacks the GBuffer path.
namespace {

enum class SampleOutcome { Ok, Skipped, Failed };

struct SampleCapture {
    SampleOutcome outcome = SampleOutcome::Skipped;
    golden::Image image;
    std::string log;
    int exit_code = 0;
};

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
    // Sample subprocesses create their own Vulkan device. Take the suite-wide GPU lock so they
    // never overlap another whale_tests process's GPU section (see gpu_test_context.h).
    if (!whale_gpu_test::ensure_gpu_test_lock()) {
        test::count_gpu_skip();
        std::printf("    SKIP deferred capture: GPU test lock unavailable\n");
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
        const bool no_device = capture.log.find("failed to create the Vulkan device") !=
                               std::string::npos;
        const bool unsupported = capture.log.find("deferred rendering is not supported") !=
                                 std::string::npos;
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

std::filesystem::path make_temp_directory(const char* prefix) {
    std::error_code error_code;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path path =
        std::filesystem::temp_directory_path(error_code) /
        (std::string(prefix) + std::to_string(static_cast<long long>(stamp)));
    std::filesystem::create_directories(path, error_code);
    return path;
}

// 8x8 quantisation of red/green used by the lamina capture diversity check. Keep the helper
// and the array size together: an earlier version multiplied the red bucket by four, so
// r=255/g=255 produced index 35 in a 32-element array and tripped the STL bounds check.
constexpr u32 kLaminaColorBuckets = 64;
constexpr u32 lamina_color_bucket(u32 r, u32 g) {
    return (r / 32u) * 8u + (g / 32u);
}
static_assert(lamina_color_bucket(255u, 255u) == kLaminaColorBuckets - 1u);

// Left part of the frame, which contains only static scene content. The skinned character
// stands at world (3.2, 0, 8.2) and projects into the right third, so excluding it keeps the
// parity comparison independent of any animation-clock drift.
golden::Image crop_static_region(const golden::Image& source) {
    golden::Image cropped;
    if (!source.valid()) {
        return cropped;
    }
    const u32 columns = std::max(1u, (source.width * 3u) / 5u);
    cropped.width = columns;
    cropped.height = source.height;
    cropped.rgba.resize(static_cast<usize>(columns) * source.height * 4u);
    for (u32 row = 0; row < source.height; ++row) {
        const usize source_offset = static_cast<usize>(row) * source.width * 4u;
        const usize destination_offset = static_cast<usize>(row) * columns * 4u;
        std::copy_n(source.rgba.begin() + static_cast<std::ptrdiff_t>(source_offset),
                    static_cast<std::ptrdiff_t>(columns * 4u),
                    cropped.rgba.begin() + static_cast<std::ptrdiff_t>(destination_offset));
    }
    return cropped;
}

u32 brightest_channel(const golden::Image& image) {
    u32 brightest = 0;
    for (usize index = 0; index + 3 < image.rgba.size(); index += 4) {
        brightest = std::max({brightest, static_cast<u32>(image.rgba[index]),
                              static_cast<u32>(image.rgba[index + 1]),
                              static_cast<u32>(image.rgba[index + 2])});
    }
    return brightest;
}

} // namespace

TEST_CASE(deferred_sample_renders_non_black) {
    const std::filesystem::path directory = make_temp_directory("whale_r1_deferred_");
    const SampleCapture deferred =
        run_sample(directory, "deferred", "--frames 3 --deterministic", true);
    if (deferred.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP deferred_sample_renders_non_black: %s\n",
                    deferred.log.find("not supported") != std::string::npos ? "GBuffer unsupported"
                                                                           : "no Vulkan device");
        std::filesystem::remove_all(directory);
        return;
    }
    if (deferred.outcome == SampleOutcome::Failed) {
        std::printf("    deferred sample failed (exit %d):\n%s\n", deferred.exit_code,
                    deferred.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }
    REQUIRE(deferred.image.valid());
    u32 brightest = 0;
    for (usize index = 0; index + 3 < deferred.image.rgba.size(); index += 4) {
        brightest = std::max({brightest, static_cast<u32>(deferred.image.rgba[index]),
                              static_cast<u32>(deferred.image.rgba[index + 1]),
                              static_cast<u32>(deferred.image.rgba[index + 2])});
    }
    CHECK(brightest > 16);
    std::filesystem::remove_all(directory);
}

TEST_CASE(lamina_color_bucket_bounds) {
    // Regression: the capture-diversity histogram used a four-column stride with an 8x8
    // quantisation, so bright pixels (r=255, g=255) indexed element 35 of a 32-element array.
    CHECK(lamina_color_bucket(0, 0) == 0u);
    CHECK(lamina_color_bucket(255, 0) == 56u);
    CHECK(lamina_color_bucket(0, 255) == 7u);
    CHECK(lamina_color_bucket(255, 255) == kLaminaColorBuckets - 1u);
    u32 max_bucket = 0;
    for (u32 r = 0; r <= 255; ++r) {
        for (u32 g = 0; g <= 255; ++g) {
            const u32 bucket = lamina_color_bucket(r, g);
            REQUIRE(bucket < kLaminaColorBuckets);
            max_bucket = std::max(max_bucket, bucket);
        }
    }
    CHECK(max_bucket == kLaminaColorBuckets - 1u);
}

TEST_CASE(lamina_sample_renders_layered_scene) {
    const std::filesystem::path directory = make_temp_directory("whale_s1_lamina_");
    const SampleCapture lamina =
        run_sample(directory, "lamina", "--frames 3 --deterministic --lamina", false);
    const SampleCapture debug = run_sample(
        directory, "lamina_debug", "--frames 3 --deterministic --lamina --lamina-debug",
        false);
    if (lamina.outcome == SampleOutcome::Skipped || debug.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP lamina_sample_renders_layered_scene: no usable Vulkan device\n");
        std::filesystem::remove_all(directory);
        return;
    }
    if (lamina.outcome == SampleOutcome::Failed || debug.outcome == SampleOutcome::Failed) {
        std::printf("    lamina sample failed:\n%s\n%s\n", lamina.log.c_str(),
                    debug.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }
    REQUIRE(lamina.image.valid());
    REQUIRE(debug.image.valid());

    u32 brightest = 0;
    u32 distinct = 0;
    std::array<bool, kLaminaColorBuckets> buckets{};
    for (usize index = 0; index + 3 < lamina.image.rgba.size(); index += 4) {
        const u32 r = lamina.image.rgba[index];
        const u32 g = lamina.image.rgba[index + 1];
        const u32 b = lamina.image.rgba[index + 2];
        brightest = std::max({brightest, r, g, b});
        const u32 bucket = lamina_color_bucket(r, g);
        if (!buckets[bucket]) {
            buckets[bucket] = true;
            ++distinct;
        }
    }
    CHECK(brightest > 16);
    CHECK(distinct > 6);

    // The debug view splits the frame: layer count on the left, blend weights on the right.
    // Both halves must contain non-black pixels, proving the debug branches ran.
    const u32 width = debug.image.width;
    u32 left_max = 0;
    u32 right_max = 0;
    for (u32 y = 0; y < debug.image.height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const usize offset = (static_cast<usize>(y) * width + x) * 4u;
            const u32 value = std::max({debug.image.rgba[offset], debug.image.rgba[offset + 1],
                                        debug.image.rgba[offset + 2]});
            if (x < width / 2) {
                left_max = std::max(left_max, value);
            } else {
                right_max = std::max(right_max, value);
            }
        }
    }
    CHECK(left_max > 8);
    CHECK(right_max > 8);
    std::filesystem::remove_all(directory);
}

TEST_CASE(deferred_matches_forward_parity) {
    const std::filesystem::path directory = make_temp_directory("whale_r1_parity_");
    // --deterministic pins the hidden window, 60 Hz simulation step, TAA/auto-exposure,
    // input, and the per-frame animation clock; --frames fixes the captured frame index.
    const std::string args = "--frames 3 --deterministic";
    const SampleCapture forward = run_sample(directory, "forward", args, false);
    const SampleCapture deferred = run_sample(directory, "deferred", args, true);
    if (forward.outcome == SampleOutcome::Skipped || deferred.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP deferred_matches_forward_parity: no usable Vulkan device\n");
        std::filesystem::remove_all(directory);
        return;
    }
    if (forward.outcome == SampleOutcome::Failed || deferred.outcome == SampleOutcome::Failed) {
        std::printf("    parity sample failed:\n%s\n%s\n", forward.log.c_str(),
                    deferred.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }
    REQUIRE(forward.image.valid());
    REQUIRE(deferred.image.valid());

    golden::CompareOptions options;
    options.channel_tolerance = 2;
    options.max_bad_pixel_ratio = 0.005;
    options.min_ssim = 0.99;
    const golden::CompareResult result = golden::compare(forward.image, deferred.image, options);
    std::printf("    forward/deferred: %s\n",
                golden::format_report(result, options).c_str());

    // The static region excludes the animated character, so this check remains valid even if a
    // future capture mode advances animation from wall-clock time. It gets a tighter budget
    // because nothing in the crop should move between the two processes.
    golden::CompareOptions static_options;
    static_options.channel_tolerance = 2;
    static_options.max_bad_pixel_ratio = 0.001;
    static_options.min_ssim = 0.995;
    const golden::CompareResult static_result =
        golden::compare(crop_static_region(forward.image), crop_static_region(deferred.image),
                        static_options);
    std::printf("    static region:    %s\n",
                golden::format_report(static_result, static_options).c_str());

    CHECK(result.passed);
    CHECK(static_result.passed);
    std::filesystem::remove_all(directory);
}

// R11.1: Strata clusters run inside the deferred GBuffer pass. The courtyard is the parity scene
// from c384cdc (three submeshes, one culler per submesh). Both captures use the same deterministic
// clock so the skinned character pose and the static geometry match between paths.
TEST_CASE(strata_deferred_courtyard_matches_forward) {
    const std::filesystem::path directory = make_temp_directory("whale_r11_strata_deferred_");
    const std::string args = "--courtyard --strata --frames 3 --deterministic";
    const SampleCapture forward = run_sample(directory, "strata_forward", args, false);
    const SampleCapture deferred = run_sample(directory, "strata_deferred", args, true);
    if (forward.outcome == SampleOutcome::Skipped || deferred.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_deferred_courtyard_matches_forward: no usable Vulkan device\n");
        std::filesystem::remove_all(directory);
        return;
    }
    if (forward.outcome == SampleOutcome::Failed || deferred.outcome == SampleOutcome::Failed) {
        std::printf("    Strata courtyard sample failed:\n%s\n%s\n", forward.log.c_str(),
                    deferred.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }
    REQUIRE(forward.image.valid());
    REQUIRE(deferred.image.valid());

    // Both paths must actually render geometry; parity alone would also pass on two black frames.
    const u32 forward_brightest = brightest_channel(forward.image);
    const u32 deferred_brightest = brightest_channel(deferred.image);
    std::printf("    brightest channel: forward=%u deferred=%u\n", forward_brightest,
                deferred_brightest);
    CHECK(forward_brightest > 16);
    CHECK(deferred_brightest > 16);

    golden::CompareOptions options;
    options.channel_tolerance = 3;
    options.max_bad_pixel_ratio = 0.01;
    options.min_ssim = 0.98;
    const golden::CompareResult result = golden::compare(forward.image, deferred.image, options);
    std::printf("    courtyard Strata forward/deferred: %s\n",
                golden::format_report(result, options).c_str());

    // Same tighter static crop as the R1 parity gate (the character stands in the right third).
    golden::CompareOptions static_options;
    static_options.channel_tolerance = 3;
    static_options.max_bad_pixel_ratio = 0.002;
    static_options.min_ssim = 0.99;
    const golden::CompareResult static_result =
        golden::compare(crop_static_region(forward.image), crop_static_region(deferred.image),
                        static_options);
    std::printf("    courtyard Strata static region: %s\n",
                golden::format_report(static_result, static_options).c_str());

    CHECK(result.passed);
    CHECK(static_result.passed);
    std::filesystem::remove_all(directory);
}

// Lane gate: the forward clearcoat-IOR change must not disturb the deferred result. Both captures
// run at the required 1280x720 with the validation layer enabled and fail on any VUID. The deferred
// capture covers the unchanged GBuffer/closure path; the toon capture is the forward fixture that
// compiles pbr.frag with the same MaterialUniforms block.
TEST_CASE(clearcoat_deferred_courtyard_validation_clean_1280x720) {
    const std::filesystem::path directory = make_temp_directory("whale_clearcoat_deferred_");
    const SampleCapture capture =
        run_sample(directory, "clearcoat_deferred",
                   "--courtyard --frames 4 --deterministic --width 1280 --height 720 --validation",
                   true);
    if (capture.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP clearcoat_deferred_courtyard_validation_clean_1280x720: no Vulkan "
                    "device\n");
        std::filesystem::remove_all(directory);
        return;
    }
    if (capture.outcome == SampleOutcome::Failed) {
        std::printf("    deferred courtyard sample failed (exit %d):\n%s\n", capture.exit_code,
                    capture.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }
    CHECK(capture.log.find("Vulkan instance created (validation=true)") != std::string::npos);
    const std::size_t first_vuid = capture.log.find("VUID-");
    if (first_vuid != std::string::npos) {
        const std::size_t start = first_vuid > 400 ? first_vuid - 400 : 0;
        std::printf("    first validation failure near:\n%s\n",
                    capture.log.substr(start, 1400).c_str());
    }
    CHECK(first_vuid == std::string::npos);
    CHECK(capture.log.find("validation error") == std::string::npos);
    CHECK(capture.image.valid());
    CHECK(brightest_channel(capture.image) > 16);
    std::filesystem::remove_all(directory);
}

TEST_CASE(clearcoat_forward_toon_fixture_validation_clean_1280x720) {
    const std::filesystem::path directory = make_temp_directory("whale_clearcoat_toon_");
    const SampleCapture capture =
        run_sample(directory, "clearcoat_toon",
                   "--toon --frames 4 --deterministic --width 1280 --height 720 --validation",
                   false);
    if (capture.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP clearcoat_forward_toon_fixture_validation_clean_1280x720: no Vulkan "
                    "device\n");
        std::filesystem::remove_all(directory);
        return;
    }
    if (capture.outcome == SampleOutcome::Failed) {
        std::printf("    toon fixture sample failed (exit %d):\n%s\n", capture.exit_code,
                    capture.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }
    CHECK(capture.log.find("Vulkan instance created (validation=true)") != std::string::npos);
    const std::size_t first_vuid = capture.log.find("VUID-");
    if (first_vuid != std::string::npos) {
        const std::size_t start = first_vuid > 400 ? first_vuid - 400 : 0;
        std::printf("    first validation failure near:\n%s\n",
                    capture.log.substr(start, 1400).c_str());
    }
    CHECK(first_vuid == std::string::npos);
    CHECK(capture.log.find("validation error") == std::string::npos);
    CHECK(capture.image.valid());
    CHECK(brightest_channel(capture.image) > 16);
    std::filesystem::remove_all(directory);
}

// The same deferred frame must shade Strata and mesh pixels identically: both write the same
// GBuffer attributes, and deferred_light.comp samples only the GBuffer (Glint included). Any
// difference here means a Strata draw applied a transform or material value twice.
TEST_CASE(strata_deferred_matches_mesh_deferred) {
    const std::filesystem::path directory = make_temp_directory("whale_r11_strata_mesh_parity_");
    const std::string args = "--courtyard --frames 3 --deterministic";
    const SampleCapture mesh = run_sample(directory, "courtyard_mesh", args, true);
    const SampleCapture strata = run_sample(directory, "courtyard_strata", args + " --strata", true);
    if (mesh.outcome == SampleOutcome::Skipped || strata.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_deferred_matches_mesh_deferred: no usable Vulkan device\n");
        std::filesystem::remove_all(directory);
        return;
    }
    if (mesh.outcome == SampleOutcome::Failed || strata.outcome == SampleOutcome::Failed) {
        std::printf("    deferred courtyard sample failed:\n%s\n%s\n", mesh.log.c_str(),
                    strata.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }
    REQUIRE(mesh.image.valid());
    REQUIRE(strata.image.valid());

    golden::CompareOptions options;
    options.channel_tolerance = 1;
    options.max_bad_pixel_ratio = 0.001;
    options.min_ssim = 0.999;
    const golden::CompareResult result = golden::compare(mesh.image, strata.image, options);
    std::printf("    courtyard deferred mesh/Strata: %s\n",
                golden::format_report(result, options).c_str());
    CHECK(result.passed);
    std::filesystem::remove_all(directory);
}

// R11b: the HZB is a strict filter over the same cut. The courtyard cut is already
// frustum-tight at this cluster granularity, so enabling the pass rejects nothing and the frame
// must be pixel-identical; the log proves the build and cull path actually ran (not a silent
// fallback). A controlled GPU test in test_strata_hzb.cpp covers the rejecting case.
TEST_CASE(strata_hzb_active_is_a_subset_and_off_matches) {
    const std::filesystem::path directory = make_temp_directory("whale_r11_strata_hzb_");
    const std::string args = "--courtyard --strata --deferred --frames 6 --deterministic";
    const SampleCapture off = run_sample(directory, "strata_hzb_off", args, true);
    const SampleCapture on = run_sample(directory, "strata_hzb_on", args + " --strata-hzb", true);
    if (off.outcome == SampleOutcome::Skipped || on.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_hzb_active_is_a_subset_and_off_matches: no usable Vulkan "
                    "device\n");
        std::filesystem::remove_all(directory);
        return;
    }
    if (off.outcome == SampleOutcome::Failed || on.outcome == SampleOutcome::Failed) {
        std::printf("    Strata HZB sample failed:\n%s\n%s\n", off.log.c_str(), on.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }
    REQUIRE(off.image.valid());
    REQUIRE(on.image.valid());
    CHECK(on.log.find("HZB build pass recorded") != std::string::npos);
    CHECK(on.log.find("HZB occlusion active") != std::string::npos);
    CHECK(on.log.find("HZB build pass failed") == std::string::npos);

    golden::CompareOptions options;
    options.channel_tolerance = 0;
    options.max_bad_pixel_ratio = 0.0;
    options.min_ssim = 0.999999;
    const golden::CompareResult result = golden::compare(off.image, on.image, options);
    std::printf("    courtyard Strata HZB off/on: %s\n",
                golden::format_report(result, options).c_str());
    CHECK(result.passed);
    std::filesystem::remove_all(directory);
}

// The mesh/Strata parity above would also pass if the sample silently fell back to the mesh path
// (identical draws produce identical pixels). The synthetic scene is only built when a valid
// StrataCuller exists, and it logs the cluster count and the deferred routing, so this pins that
// the GBuffer really consumed a cluster cut rather than the fallback draw.
TEST_CASE(strata_deferred_synthetic_uses_cluster_cut) {
    const std::filesystem::path directory = make_temp_directory("whale_r11_strata_synthetic_");
    const SampleCapture capture =
        run_sample(directory, "deferred_strata_synthetic",
                   "--strata --strata-synthetic --frames 3 --width 640 --height 360", true);
    if (capture.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_deferred_synthetic_uses_cluster_cut: no usable Vulkan device\n");
        std::filesystem::remove_all(directory);
        return;
    }
    if (capture.outcome == SampleOutcome::Failed) {
        std::printf("    Strata synthetic sample failed:\n%s\n", capture.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }
    REQUIRE(capture.image.valid());
    CHECK(capture.log.find("Strata clusters fill the deferred GBuffer") != std::string::npos);
    CHECK(capture.log.find("Strata synthetic mesh:") != std::string::npos);
    CHECK(capture.log.find("could not build clusters") == std::string::npos);
    CHECK(capture.log.find("culler creation failed") == std::string::npos);
    CHECK(brightest_channel(capture.image) > 16);
    std::filesystem::remove_all(directory);
}

// Glint changes the ambient diffuse term inside deferred_light.comp (probe irradiance replaces the
// baked IBL, it never adds to it). Strata must therefore track the mesh path under --glint too.
TEST_CASE(strata_deferred_glint_matches_mesh_deferred) {
    const std::filesystem::path directory = make_temp_directory("whale_r11_strata_glint_parity_");
    const std::string args = "--courtyard --glint --glint-rays 32 --frames 8 --deterministic";
    const SampleCapture mesh = run_sample(directory, "glint_mesh", args, true);
    const SampleCapture strata = run_sample(directory, "glint_strata", args + " --strata", true);
    if (mesh.outcome == SampleOutcome::Skipped || strata.outcome == SampleOutcome::Skipped) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_deferred_glint_matches_mesh_deferred: no usable Vulkan device\n");
        std::filesystem::remove_all(directory);
        return;
    }
    if (mesh.outcome == SampleOutcome::Failed || strata.outcome == SampleOutcome::Failed) {
        std::printf("    Glint courtyard sample failed:\n%s\n%s\n", mesh.log.c_str(),
                    strata.log.c_str());
        CHECK(false);
        std::filesystem::remove_all(directory);
        return;
    }
    if (mesh.log.find("Glint is unavailable") != std::string::npos ||
        strata.log.find("Glint is unavailable") != std::string::npos) {
        test::count_gpu_skip();
        std::printf("    SKIP strata_deferred_glint_matches_mesh_deferred: Glint unavailable\n");
        std::filesystem::remove_all(directory);
        return;
    }
    REQUIRE(mesh.image.valid());
    REQUIRE(strata.image.valid());

    golden::CompareOptions options;
    options.channel_tolerance = 1;
    options.max_bad_pixel_ratio = 0.002;
    options.min_ssim = 0.998;
    const golden::CompareResult result = golden::compare(mesh.image, strata.image, options);
    std::printf("    courtyard Glint mesh/Strata: %s\n",
                golden::format_report(result, options).c_str());
    CHECK(result.passed);
    std::filesystem::remove_all(directory);
}

