#include "gpu_test_context.h"
#include "test_framework.h"
#include "whale/profiling/Counters.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/LocalFogVolume.h"
#include "whale/rhi/Device.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <vector>

using namespace whale;

namespace {

constexpr u32 kElementCount = 64;
constexpr u32 kImageSize = 8;

std::unique_ptr<rhi::DescriptorSetLayout>
make_compute_layout(rhi::Device& device, std::span<const rhi::DescriptorBinding> bindings) {
    return device.create_descriptor_set_layout(bindings);
}

f32 half_to_float(u16 half) {
    const u32 sign = static_cast<u32>(half & 0x8000u) << 16u;
    const u32 exponent = (half >> 10u) & 0x1fu;
    const u32 mantissa = half & 0x03ffu;
    const u32 bits = [&] {
        if (exponent == 0u) {
            return sign | (mantissa << 13u);
        }
        if (exponent == 31u) {
            return sign | 0x7f800000u | (mantissa << 13u);
        }
        return sign | ((exponent + 112u) << 23u) | (mantissa << 13u);
    }();
    f32 value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

} // namespace

TEST_CASE(rhi_compute_storage_buffer_increment) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_compute_storage_buffer_increment");
        return;
    }
    rhi::Device& device = gpu.device();
    CHECK(device.capabilities().compute);

    std::array<u32, kElementCount> zeros{};
    auto storage = device.create_buffer(zeros.data(), sizeof(zeros), rhi::BufferUsage::Storage);
    REQUIRE(storage != nullptr);
    auto staging = device.create_buffer(nullptr, sizeof(zeros), rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);
    REQUIRE(staging->write(zeros.data(), sizeof(zeros)));

    const rhi::DescriptorBinding binding{0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute};
    auto layout = make_compute_layout(device, std::span<const rhi::DescriptorBinding>(&binding, 1));
    REQUIRE(layout != nullptr);
    auto descriptors = device.create_descriptor_set(*layout);
    REQUIRE(descriptors != nullptr);
    descriptors->write_storage_buffer(0, *storage);

    const std::vector<u8> code = whale_gpu_test::read_test_spirv("r0_compute_increment.comp.spv");
    REQUIRE(!code.empty());

    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = sizeof(u32);
    pipeline_desc.name = "r0-increment";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u32 addend = 3;
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *descriptors);
        commands.push_compute_constants(&addend, sizeof(addend));
        commands.dispatch(1);
        commands.buffer_barrier(*storage, rhi::BufferAccess::ShaderWrite, rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*storage, *staging, sizeof(zeros));
    }));

    std::array<u32, kElementCount> result{};
    REQUIRE(staging->read(result.data(), sizeof(result)));
    for (const u32 value : result) {
        CHECK(value == 3u);
    }
}

TEST_CASE(rhi_compute_storage_image_write) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_compute_storage_image_write");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_compute_storage_image_write: RGBA8 storage images unsupported\n");
        return;
    }

    rhi::TextureDesc texture_desc;
    texture_desc.width = kImageSize;
    texture_desc.height = kImageSize;
    texture_desc.format = rhi::TextureFormat::Rgba8Unorm;
    texture_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::TransferSrc;
    texture_desc.name = "r0-storage-image";
    auto texture = device.create_texture(texture_desc);
    REQUIRE(texture != nullptr);

    const u64 bytes = static_cast<u64>(kImageSize) * kImageSize * 4u;
    auto staging = device.create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);

    const rhi::DescriptorBinding binding{0, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute};
    auto layout = make_compute_layout(device, std::span<const rhi::DescriptorBinding>(&binding, 1));
    REQUIRE(layout != nullptr);
    auto descriptors = device.create_descriptor_set(*layout);
    REQUIRE(descriptors != nullptr);
    descriptors->write_storage_image(0, *texture);

    const std::vector<u8> code = whale_gpu_test::read_test_spirv("r0_storage_image.comp.spv");
    REQUIRE(!code.empty());

    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.name = "r0-storage-image";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*texture, rhi::TextureLayout::General);
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *descriptors);
        commands.dispatch(1, 1, 1);
        commands.transition(*texture, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*texture, *staging);
    }));

    std::vector<u8> pixels(static_cast<usize>(bytes));
    REQUIRE(staging->read(pixels.data(), bytes));
    const auto near = [](u8 actual, int expected) {
        return std::abs(static_cast<int>(actual) - expected) <= 1;
    };
    CHECK(near(pixels[0], 64));
    CHECK(near(pixels[1], 128));
    CHECK(near(pixels[2], 191));
    CHECK(pixels[3] == 255);
}

TEST_CASE(rhi_copy_buffer_to_texture_honours_row_pitch) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_copy_buffer_to_texture_honours_row_pitch");
        return;
    }
    rhi::Device& device = gpu.device();

    // RGBA16F texel = 8 bytes. Two texels per row need 16 bytes; the source rows are padded to
    // 32 bytes so a copy that ignores row_pitch reads the second row from the padding.
    constexpr u32 kWidth = 2;
    constexpr u32 kHeight = 2;
    constexpr u32 kTexelBytes = 8;
    constexpr u32 kPitch = kWidth * kTexelBytes + 16;
    constexpr u32 kRowU16 = kPitch / sizeof(u16);

    std::vector<u16> source(static_cast<usize>(kRowU16) * kHeight, 0);
    source[0] = 0x3c00;           // row 0, texel 0, R = 1.0
    source[4] = 0x4000;           // row 0, texel 1, R = 2.0
    source[kRowU16 + 0] = 0x4200; // row 1, texel 0, R = 3.0
    source[kRowU16 + 4] = 0x4400; // row 1, texel 1, R = 4.0

    rhi::TextureDesc desc;
    desc.width = kWidth;
    desc.height = kHeight;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst | rhi::TextureUsage::TransferSrc;
    desc.name = "r0-pitched-copy";
    auto texture = device.create_texture(desc);
    REQUIRE(texture != nullptr);

    auto upload = device.create_buffer(source.data(), source.size() * sizeof(u16), rhi::BufferUsage::Staging);
    auto readback = device.create_buffer(nullptr, kWidth * kHeight * kTexelBytes, rhi::BufferUsage::Staging);
    REQUIRE(upload != nullptr);
    REQUIRE(readback != nullptr);

    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*texture, rhi::TextureLayout::TransferDst);
        commands.copy_buffer_to_texture(*upload, *texture, 0, 0, 0, 0, kWidth, kHeight, kPitch);
        commands.transition(*texture, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*texture, *readback);
    }));

    std::array<u16, kWidth * kHeight * 4> pixels{};
    REQUIRE(readback->read(pixels.data(), pixels.size() * sizeof(u16)));
    CHECK(pixels[0] == 0x3c00);
    CHECK(pixels[4] == 0x4000);
    CHECK(pixels[8] == 0x4200);
    CHECK(pixels[12] == 0x4400);
}

TEST_CASE(rhi_upload_texture_uses_texel_size) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_upload_texture_uses_texel_size");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_upload_texture_uses_texel_size: RGBA16F unsupported\n");
        return;
    }

    // RGBA16F has 8-byte texels. The single-pointer overload used to assume 4 bytes and therefore
    // computed an 8-byte pitch for a two-texel row instead of 16.
    constexpr u32 kWidth = 2;
    constexpr u32 kHeight = 2;
    const std::array<u16, kWidth * kHeight * 4> source = {
        0x3c00, 0x0000, 0x0000, 0x3c00, 0x4000, 0x0000, 0x0000, 0x3c00,
        0x4200, 0x0000, 0x0000, 0x3c00, 0x4400, 0x0000, 0x0000, 0x3c00,
    };

    rhi::TextureDesc desc;
    desc.width = kWidth;
    desc.height = kHeight;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst | rhi::TextureUsage::TransferSrc;
    desc.name = "rhi-upload-texel-size";
    auto texture = device.create_texture(desc);
    REQUIRE(texture != nullptr);

    REQUIRE(device.upload_texture(*texture, source.data(), source.size() * sizeof(u16)));

    // A tightly packed RGBA16F image needs 32 bytes. A 24-byte payload must be rejected rather
    // than read past the caller's allocation.
    const std::array<u16, 12> short_source{};
    CHECK(!device.upload_texture(*texture, short_source.data(), short_source.size() * sizeof(u16)));

    auto readback = device.create_buffer(nullptr, source.size() * sizeof(u16), rhi::BufferUsage::Staging);
    REQUIRE(readback != nullptr);
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*texture, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*texture, *readback);
    }));

    std::array<u16, kWidth * kHeight * 4> pixels{};
    REQUIRE(readback->read(pixels.data(), pixels.size() * sizeof(u16)));
    for (usize index = 0; index < pixels.size(); ++index) {
        CHECK(pixels[index] == source[index]);
    }
}

TEST_CASE(rhi_upload_texture_multi_mip_honours_pitch) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_upload_texture_multi_mip_honours_pitch");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_upload_texture_multi_mip_honours_pitch: RGBA16F unsupported\n");
        return;
    }

    // Mip 0 is 2x2 RGBA16F: 16 bytes per row tight, padded to 32. Padding is filled with a
    // sentinel so a copy that ignores row_pitch reads it as row 1 and fails the value check.
    constexpr u32 kWidth = 2;
    constexpr u32 kHeight = 2;
    constexpr u32 kMip0Pitch = 32;
    constexpr u32 kMip1Pitch = 16;
    constexpr u32 kRowU16 = kMip0Pitch / sizeof(u16);
    std::vector<u16> mip0(static_cast<usize>(kRowU16) * kHeight, 0xdead);
    mip0[0] = 0x3c00;           // row 0, texel 0, R = 1.0
    mip0[4] = 0x4000;           // row 0, texel 1, R = 2.0
    mip0[kRowU16 + 0] = 0x4200; // row 1, texel 0, R = 3.0
    mip0[kRowU16 + 4] = 0x4400; // row 1, texel 1, R = 4.0

    std::vector<u16> mip1(kMip1Pitch / sizeof(u16), 0xbeef);
    mip1[0] = 0x4500; // 5.0

    rhi::TextureDesc desc;
    desc.width = kWidth;
    desc.height = kHeight;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.mip_levels = 2;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst | rhi::TextureUsage::TransferSrc;
    desc.name = "rhi-upload-padded-mips";
    auto texture = device.create_texture(desc);
    REQUIRE(texture != nullptr);

    const rhi::TextureUploadMip mips[2] = {
        {mip0.data(), mip0.size() * sizeof(u16), kWidth, kHeight, kMip0Pitch},
        {mip1.data(), mip1.size() * sizeof(u16), 1, 1, kMip1Pitch},
    };
    REQUIRE(device.upload_texture(*texture, std::span<const rhi::TextureUploadMip>(mips, 2)));

    // A pitch smaller than the tight row is rejected instead of silently truncating the row.
    const rhi::TextureUploadMip bad_mips[2] = {
        {mip0.data(), mip0.size() * sizeof(u16), kWidth, kHeight, 8},
        {mip1.data(), mip1.size() * sizeof(u16), 1, 1, kMip1Pitch},
    };
    CHECK(!device.upload_texture(*texture, std::span<const rhi::TextureUploadMip>(bad_mips, 2)));

    const u64 mip0_bytes = static_cast<u64>(kWidth) * kHeight * 8u;
    const u64 mip1_bytes = 8u;
    auto readback0 = device.create_buffer(nullptr, mip0_bytes, rhi::BufferUsage::Staging);
    auto readback1 = device.create_buffer(nullptr, mip1_bytes, rhi::BufferUsage::Staging);
    REQUIRE(readback0 != nullptr);
    REQUIRE(readback1 != nullptr);
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*texture, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*texture, *readback0, 0, 0, 0);
        commands.copy_texture_to_buffer(*texture, *readback1, 0, 1, 0);
    }));

    std::array<u16, 16> pixels0{};
    std::array<u16, 4> pixels1{};
    REQUIRE(readback0->read(pixels0.data(), mip0_bytes));
    REQUIRE(readback1->read(pixels1.data(), mip1_bytes));
    CHECK(pixels0[0] == 0x3c00);
    CHECK(pixels0[4] == 0x4000);
    CHECK(pixels0[8] == 0x4200);
    CHECK(pixels0[12] == 0x4400);
    CHECK(pixels1[0] == 0x4500);
}

TEST_CASE(rhi_blas_rejects_out_of_bounds_geometry) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_blas_rejects_out_of_bounds_geometry");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().ray_tracing) {
        test::report_skip("rhi_blas_rejects_out_of_bounds_geometry", "ray tracing unsupported");
        return;
    }

    const std::array<f32, 9> positions = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    const std::array<u32, 3> indices = {0, 1, 2};
    auto vertices =
        device.create_buffer(positions.data(), sizeof(positions), rhi::BufferUsage::AccelerationGeometry);
    auto triangle_indices =
        device.create_buffer(indices.data(), sizeof(indices), rhi::BufferUsage::AccelerationGeometry);
    REQUIRE(vertices != nullptr);
    REQUIRE(triangle_indices != nullptr);

    rhi::AccelerationGeometry geometry;
    geometry.vertex_buffer = vertices.get();
    geometry.vertex_count = 3;
    geometry.vertex_stride = 3 * sizeof(f32);
    geometry.index_buffer = triangle_indices.get();
    geometry.index_count = 3;
    geometry.indices_are_32_bit = true;

    rhi::AccelerationStructureDesc desc;
    desc.kind = rhi::AccelerationStructureKind::BottomLevel;
    desc.geometries = std::span<const rhi::AccelerationGeometry>(&geometry, 1);
    desc.name = "rhi-blas-bounds";
    REQUIRE(device.create_acceleration_structure(desc) != nullptr);

    rhi::AccelerationGeometry bad = geometry;
    bad.vertex_offset = vertices->size();
    desc.geometries = std::span<const rhi::AccelerationGeometry>(&bad, 1);
    CHECK(device.create_acceleration_structure(desc) == nullptr);

    bad = geometry;
    bad.index_offset = triangle_indices->size();
    desc.geometries = std::span<const rhi::AccelerationGeometry>(&bad, 1);
    CHECK(device.create_acceleration_structure(desc) == nullptr);

    // Three extra indices no longer fit the 12-byte index buffer.
    bad = geometry;
    bad.index_count = 6;
    desc.geometries = std::span<const rhi::AccelerationGeometry>(&bad, 1);
    CHECK(device.create_acceleration_structure(desc) == nullptr);

    // The vertex offset must leave room for the last vertex's three floats.
    bad = geometry;
    bad.vertex_offset = vertices->size() - 24;
    desc.geometries = std::span<const rhi::AccelerationGeometry>(&bad, 1);
    CHECK(device.create_acceleration_structure(desc) == nullptr);
}

TEST_CASE(rhi_framegraph_compute_pass_registration) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_framegraph_compute_pass_registration");
        return;
    }
    rhi::Device& device = gpu.device();

    rhi::TextureDesc texture_desc;
    texture_desc.width = kImageSize;
    texture_desc.height = kImageSize;
    texture_desc.format = rhi::TextureFormat::Rgba8Unorm;
    texture_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::TransferSrc;
    texture_desc.name = "r0-graph-storage";
    auto texture = device.create_texture(texture_desc);
    REQUIRE(texture != nullptr);

    renderer::FrameGraph graph(device);
    const renderer::TextureHandle handle = graph.import_texture(*texture);
    CHECK(handle != renderer::FrameGraph::kInvalid);

    const renderer::TextureHandle writes[] = {handle};
    graph.add_compute_pass("r0_compute", std::span<const renderer::TextureHandle>(),
                           std::span<const renderer::TextureHandle>(writes, 1), [](rhi::CommandList&) {});
    graph.add_side_effect(handle);
    graph.compile();

    CHECK(graph.pass_count() == 1);
    CHECK(graph.live_pass_count() == 1);

    // A buffer-only compute pass must stay alive through an explicit dependency even though it
    // writes no graph texture; the indirect raster pass consumes its buffer.
    renderer::FrameGraph graph2(device);
    CHECK(graph2.import_backbuffer() == renderer::FrameGraph::kBackbuffer);
    graph2.add_compute_pass("r0_cull", std::span<const renderer::TextureHandle>(),
                            std::span<const renderer::TextureHandle>(), [](rhi::CommandList&) {});
    renderer::FrameGraph::RasterTargets targets;
    targets.color = renderer::FrameGraph::kBackbuffer;
    targets.load_color = true;
    graph2.add_indirect_pass("r0_indirect", targets, [](rhi::CommandList&) {});
    graph2.add_pass_dependency("r0_indirect", "r0_cull");
    graph2.compile();

    CHECK(graph2.pass_count() == 2);
    CHECK(graph2.live_pass_count() == 2);
}

TEST_CASE(rhi_capture_texture_rgba16f_staging_size) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_capture_texture_rgba16f_staging_size");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
        test::report_skip("rhi_capture_texture_rgba16f_staging_size", "RGBA16F unsupported");
        return;
    }

    // 2x2 RGBA16F: the device writes 8 bytes per texel (32 bytes total). A destination sized
    // from the old fixed 4 B/texel assumption is only 16 bytes and would be overrun.
    constexpr u32 kWidth = 2;
    constexpr u32 kHeight = 2;
    constexpr u64 kBytes = static_cast<u64>(kWidth) * kHeight * 8u;
    const std::array<u16, kWidth * kHeight * 4> source = {
        0x3c00, 0x0000, 0x0000, 0x3c00, 0x4000, 0x0000, 0x0000, 0x3c00,
        0x4200, 0x0000, 0x0000, 0x3c00, 0x4400, 0x0000, 0x0000, 0x3c00,
    };

    rhi::TextureDesc desc;
    desc.width = kWidth;
    desc.height = kHeight;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst | rhi::TextureUsage::TransferSrc;
    desc.name = "rhi-capture-rgba16f";
    auto texture = device.create_texture(desc);
    REQUIRE(texture != nullptr);
    REQUIRE(device.upload_texture(*texture, source.data(), source.size() * sizeof(u16)));

    auto staging = device.create_buffer(nullptr, kBytes, rhi::BufferUsage::Staging);
    auto too_small = device.create_buffer(nullptr, kBytes - 8u, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);
    REQUIRE(too_small != nullptr);

    REQUIRE(device.begin_frame());
    rhi::CommandList& commands = device.command_list();
    // Rejection happens before any command is recorded, so the undersized buffer never reaches
    // vkCmdCopyImageToBuffer.
    CHECK(!device.capture_texture(*texture, *too_small));
    CHECK(device.capture_texture(*texture, *staging));
    commands.transition(device.backbuffer(), rhi::TextureLayout::Present);
    device.end_frame();
    device.wait_idle();

    std::array<u16, kWidth * kHeight * 4> pixels{};
    REQUIRE(staging->read(pixels.data(), pixels.size() * sizeof(u16)));
    for (usize index = 0; index < pixels.size(); ++index) {
        CHECK(pixels[index] == source[index]);
    }
}

TEST_CASE(rhi_rt_tracked_bytes_round_trip) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_rt_tracked_bytes_round_trip");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().ray_tracing) {
        test::report_skip("rhi_rt_tracked_bytes_round_trip", "ray tracing unsupported");
        return;
    }

    const u64 before = profiling::tracked_bytes();
    {
        const std::array<f32, 9> positions = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
        const std::array<u32, 3> indices = {0, 1, 2};
        auto vertices =
            device.create_buffer(positions.data(), sizeof(positions), rhi::BufferUsage::AccelerationGeometry);
        auto triangle_indices =
            device.create_buffer(indices.data(), sizeof(indices), rhi::BufferUsage::AccelerationGeometry);
        REQUIRE(vertices != nullptr);
        REQUIRE(triangle_indices != nullptr);

        rhi::AccelerationGeometry geometry;
        geometry.vertex_buffer = vertices.get();
        geometry.vertex_count = 3;
        geometry.vertex_stride = 3 * sizeof(f32);
        geometry.index_buffer = triangle_indices.get();
        geometry.index_count = 3;
        geometry.indices_are_32_bit = true;

        rhi::AccelerationStructureDesc blas_desc;
        blas_desc.kind = rhi::AccelerationStructureKind::BottomLevel;
        blas_desc.geometries = std::span<const rhi::AccelerationGeometry>(&geometry, 1);
        blas_desc.name = "tracked-blas";
        auto blas = device.create_acceleration_structure(blas_desc);
        REQUIRE(blas != nullptr);
        REQUIRE(device.build_acceleration_structure(*blas));

        // Build scratch is transient; the structure storage is not. Tracked bytes must include
        // the latter and must drop back exactly when the structure is destroyed.
        CHECK(profiling::tracked_bytes() > before);

        rhi::AccelerationStructureDesc tlas_desc;
        tlas_desc.kind = rhi::AccelerationStructureKind::TopLevel;
        tlas_desc.max_instances = 2;
        tlas_desc.name = "tracked-tlas";
        auto tlas = device.create_acceleration_structure(tlas_desc);
        REQUIRE(tlas != nullptr);

        rhi::AccelerationInstance instance;
        instance.source = blas.get();
        REQUIRE(device.build_acceleration_structure(*tlas, std::span(&instance, 1)));
        CHECK(tlas->built());
    }
    // No AS storage, scratch or instance table may remain tracked after the structures die.
    CHECK(profiling::tracked_bytes() == before);
}

TEST_CASE(gpu_local_fog_splat_matches_cpu_analytic_integral) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_local_fog_splat_matches_cpu_analytic_integral");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
        test::report_skip("gpu_local_fog_splat_matches_cpu_analytic_integral",
                          "compute or RGBA16F unsupported");
        return;
    }

    using namespace whale::renderer::local_fog;
    Volume volume;
    volume.center = Vec3(0.0f, 0.0f, -10.0f);
    volume.scale = 2.0f;
    volume.radial_extinction = 0.15f;
    volume.height_extinction = 0.08f;
    volume.height_falloff = 0.05f;
    volume.albedo = Vec3(1.0f, 0.9f, 0.8f);
    REQUIRE(valid(volume));
    const Vec3 origin{0.0f, 0.0f, 0.0f};
    const Vec3 direction{0.0f, 0.0f, -1.0f};

    ViewCamera camera;
    camera.position = origin;
    camera.forward = direction;
    camera.right = Vec3(1.0f, 0.0f, 0.0f);
    camera.up = Vec3(0.0f, 1.0f, 0.0f);
    const Volume volumes[] = {volume, volume};
    View view;
    build_view(volumes, 2u, camera, 8u, 8u, 64u, 8u, view);
    REQUIRE(view.record_count == 2u);

    auto record_buffer = device.create_buffer(
        view.records.data(), static_cast<u64>(view.record_count) * sizeof(Record), rhi::BufferUsage::Storage);
    REQUIRE(record_buffer != nullptr);
    auto tile_buffer = device.create_buffer(
        view.tiles.data(), static_cast<u64>(view.tiles.size()) * sizeof(u32), rhi::BufferUsage::Storage);
    REQUIRE(tile_buffer != nullptr);

    constexpr f32 kMaxDistance = 100.0f;
    std::array<f32, 24u> params{};
    params[0] = origin.x;
    params[1] = origin.y;
    params[2] = origin.z;
    params[4] = direction.x;
    params[5] = direction.y;
    params[6] = direction.z;
    params[8] = 1.0f;
    params[9] = 0.8f;
    params[10] = 0.6f;
    params[12] = kMaxDistance;
    params[13] = 0.0f; // global start
    params[14] = 0.25f;
    params[16] = static_cast<f32>(view.tiles_x);
    params[17] = static_cast<f32>(view.tiles_y);
    params[18] = static_cast<f32>(view.tile_pixel_size);
    params[19] = static_cast<f32>(view.max_per_tile);
    params[20] = 0.0f;
    params[21] = 1.0f;
    params[22] = 0.0f;
    auto param_buffer = device.create_buffer(params.data(), sizeof(params), rhi::BufferUsage::Storage);
    REQUIRE(param_buffer != nullptr);

    constexpr u32 kSize = 8;
    rhi::TextureDesc texture_desc;
    texture_desc.width = kSize;
    texture_desc.height = kSize;
    texture_desc.format = rhi::TextureFormat::Rgba16Float;
    texture_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::TransferSrc;
    texture_desc.name = "lfv-splat-parity";
    auto texture = device.create_texture(texture_desc);
    REQUIRE(texture != nullptr);
    auto staging =
        device.create_buffer(nullptr, static_cast<u64>(kSize) * kSize * 8u, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);

    const rhi::DescriptorBinding bindings[]{
        {0u, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1u, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2u, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3u, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    };
    auto layout = make_compute_layout(device, bindings);
    REQUIRE(layout != nullptr);
    auto descriptors = device.create_descriptor_set(*layout);
    REQUIRE(descriptors != nullptr);
    descriptors->write_storage_buffer(0, *record_buffer);
    descriptors->write_storage_buffer(1, *param_buffer);
    descriptors->write_storage_buffer(2, *tile_buffer);
    descriptors->write_storage_image(3, *texture);

    const std::vector<u8> code = whale_gpu_test::read_test_spirv("lfv_splat_test.comp.spv");
    REQUIRE(!code.empty());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.name = "lfv-splat";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*texture, rhi::TextureLayout::General);
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *descriptors);
        commands.dispatch(1, 1, 1);
        commands.transition(*texture, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*texture, *staging);
    }));

    std::array<u16, kSize * kSize * 4u> pixels{};
    REQUIRE(staging->read(pixels.data(), pixels.size() * sizeof(u16)));

    RayLighting lighting;
    lighting.sun_color = Vec3(1.0f, 0.8f, 0.6f);
    lighting.to_light = Vec3(0.0f, 1.0f, 0.0f);
    lighting.ambient = 0.25f;
    const RayResult expected =
        splat_pixel(volumes, view, origin, direction, kMaxDistance, lighting, 0.0f, 0u, 0u);
    const f32 expected_coverage = 1.0f - expected.transmittance;
    REQUIRE(expected_coverage > 0.01f);
    for (u32 pixel = 0; pixel < kSize * kSize; ++pixel) {
        const f32 gpu_coverage = half_to_float(pixels[pixel * 4u + 3u]);
        CHECK(std::abs(gpu_coverage - expected_coverage) < 3.0e-3f);
        const f32 gpu_r = half_to_float(pixels[pixel * 4u + 0u]);
        CHECK(std::abs(gpu_r - expected.in_scattering.x) < 3.0e-3f);
    }
}
