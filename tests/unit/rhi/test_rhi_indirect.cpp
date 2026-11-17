#include "whale/rhi/Device.h"
#include "gpu_test_context.h"
#include "test_framework.h"

#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <vector>

using namespace whale;

namespace {

constexpr u32 kElementCount = 64;
constexpr u32 kTargetSize = 8;

bool all_equal(const std::array<u32, kElementCount>& values, u32 expected) {
    for (const u32 value : values) {
        if (value != expected) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE(rhi_indirect_dispatch_reads_argument_buffer) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_indirect_dispatch_reads_argument_buffer");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().indirect_dispatch) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_indirect_dispatch_reads_argument_buffer: no compute queue\n");
        return;
    }

    std::array<u32, kElementCount> zeros{};
    auto storage = device.create_buffer(zeros.data(), sizeof(zeros), rhi::BufferUsage::Storage);
    auto staging = device.create_buffer(nullptr, sizeof(zeros), rhi::BufferUsage::Staging);
    REQUIRE(storage != nullptr);
    REQUIRE(staging != nullptr);
    REQUIRE(staging->write(zeros.data(), sizeof(zeros)));

    // VkDispatchIndirectCommand: one workgroup in X. The shader has 64 invocations, so one
    // dispatch touches exactly all kElementCount entries.
    const u32 dispatch_args[4] = {1, 1, 1, 0};
    auto arguments = device.create_buffer(dispatch_args, sizeof(dispatch_args), rhi::BufferUsage::Indirect);
    REQUIRE(arguments != nullptr);

    const rhi::DescriptorBinding binding{0, rhi::DescriptorType::StorageBuffer,
                                         rhi::ShaderStage::Compute};
    auto layout = device.create_descriptor_set_layout(
        std::span<const rhi::DescriptorBinding>(&binding, 1));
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
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u32 addend = 5;
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *descriptors);
        commands.push_compute_constants(&addend, sizeof(addend));
        commands.dispatch_indirect(*arguments);
        commands.buffer_barrier(*storage, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*storage, *staging, sizeof(zeros));
    }));

    std::array<u32, kElementCount> result{};
    REQUIRE(staging->read(result.data(), sizeof(result)));
    CHECK(all_equal(result, 5u));

    // A VkDispatchIndirectCommand needs 12 bytes at `offset`. An offset that leaves fewer than
    // that must reject the dispatch, so the destination stays zero.
    auto untouched = device.create_buffer(zeros.data(), sizeof(zeros), rhi::BufferUsage::Storage);
    auto untouched_staging = device.create_buffer(nullptr, sizeof(zeros), rhi::BufferUsage::Staging);
    REQUIRE(untouched != nullptr);
    REQUIRE(untouched_staging != nullptr);
    descriptors->write_storage_buffer(0, *untouched);
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *descriptors);
        commands.push_compute_constants(&addend, sizeof(addend));
        commands.dispatch_indirect(*arguments, arguments->size() - 4u);
        commands.buffer_barrier(*untouched, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*untouched, *untouched_staging, sizeof(zeros));
    }));

    std::array<u32, kElementCount> after_invalid{};
    REQUIRE(untouched_staging->read(after_invalid.data(), sizeof(after_invalid)));
    CHECK(all_equal(after_invalid, 0u));
}

TEST_CASE(rhi_indirect_draw_count_zero_draws_nothing) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_indirect_draw_count_zero_draws_nothing");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_indirect_draw_count_zero_draws_nothing: no compute queue\n");
        return;
    }
    if (!device.capabilities().indirect_draw_count) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_indirect_draw_count_zero_draws_nothing: drawIndirectCount unsupported\n");
        return;
    }

    rhi::TextureDesc target_desc;
    target_desc.width = kTargetSize;
    target_desc.height = kTargetSize;
    target_desc.format = rhi::TextureFormat::Rgba8Unorm;
    target_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc |
                        rhi::TextureUsage::TransferDst;
    target_desc.name = "r0-indirect-target";
    auto target = device.create_texture(target_desc);
    REQUIRE(target != nullptr);

    const u64 target_bytes = static_cast<u64>(kTargetSize) * kTargetSize * 4u;
    auto staging = device.create_buffer(nullptr, target_bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);

    const u32 zero_args[4] = {0, 0, 0, 0};
    auto argument_buffer = device.create_buffer(zero_args, sizeof(zero_args), rhi::BufferUsage::Indirect);
    const u32 zero_count = 0;
    auto count_buffer = device.create_buffer(&zero_count, sizeof(zero_count), rhi::BufferUsage::Indirect);
    REQUIRE(argument_buffer != nullptr);
    REQUIRE(count_buffer != nullptr);

    const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);
    auto descriptors = device.create_descriptor_set(*layout);
    REQUIRE(descriptors != nullptr);
    descriptors->write_storage_buffer(0, *argument_buffer);
    descriptors->write_storage_buffer(1, *count_buffer);

    const std::vector<u8> cull_code = whale_gpu_test::read_test_spirv("r0_cull_args.comp.spv");
    REQUIRE(!cull_code.empty());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc cull_desc;
    cull_desc.spirv = cull_code;
    cull_desc.descriptor_layouts = layouts;
    cull_desc.push_constant_size = sizeof(u32);
    auto cull_pipeline = device.create_compute_pipeline(cull_desc);
    REQUIRE(cull_pipeline != nullptr);

    const std::vector<u8> vertex_code = whale_gpu_test::read_test_spirv("r0_fullscreen.vert.spv");
    const std::vector<u8> fragment_code = whale_gpu_test::read_test_spirv("r0_solid.frag.spv");
    REQUIRE(!vertex_code.empty());
    REQUIRE(!fragment_code.empty());
    rhi::PipelineDesc raster_desc;
    raster_desc.vertex_spirv = vertex_code;
    raster_desc.fragment_spirv = fragment_code;
    raster_desc.use_swapchain_format = false;
    raster_desc.color_format = rhi::TextureFormat::Rgba8Unorm;
    raster_desc.depth_attachment = false;
    raster_desc.depth_test = false;
    raster_desc.depth_write = false;
    auto raster_pipeline = device.create_pipeline(raster_desc);
    REQUIRE(raster_pipeline != nullptr);

    const rhi::ClearColor blue{0.0f, 0.0f, 1.0f, 1.0f};
    const auto render_with_count = [&](u32 visible_count) -> std::vector<u8> {
        const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
            commands.bind_compute_pipeline(*cull_pipeline);
            commands.bind_compute_descriptor_set(0, *descriptors);
            commands.push_compute_constants(&visible_count, sizeof(visible_count));
            commands.dispatch(1);
            commands.compute_to_graphics_barrier();

            commands.transition(*target, rhi::TextureLayout::TransferDst);
            commands.clear_color(*target, blue);
            commands.transition(*target, rhi::TextureLayout::ColorAttachment);
            commands.begin_rendering(*target, nullptr, true, blue, false);
            commands.set_viewport(0.0f, 0.0f, static_cast<f32>(kTargetSize),
                                  static_cast<f32>(kTargetSize));
            commands.set_scissor(0, 0, kTargetSize, kTargetSize);
            commands.bind_pipeline(*raster_pipeline);
            commands.draw_indirect_count(*argument_buffer, 0, *count_buffer, 0, 1);
            commands.end_rendering();

            commands.transition(*target, rhi::TextureLayout::TransferSrc);
            commands.copy_texture_to_buffer(*target, *staging);
        });
        if (!submitted) {
            return {};
        }
        std::vector<u8> pixels(static_cast<usize>(target_bytes));
        if (!staging->read(pixels.data(), target_bytes)) {
            return {};
        }
        return pixels;
    };

    const std::vector<u8> zero_pixels = render_with_count(0);
    REQUIRE(zero_pixels.size() == target_bytes);
    CHECK(zero_pixels[0] == 0);
    CHECK(zero_pixels[1] == 0);
    CHECK(zero_pixels[2] == 255);
    CHECK(zero_pixels[3] == 255);

    const std::vector<u8> one_pixel = render_with_count(1);
    REQUIRE(one_pixel.size() == target_bytes);
    CHECK(one_pixel[0] == 255);
    CHECK(one_pixel[1] == 0);
    CHECK(one_pixel[2] == 0);
}

TEST_CASE(rhi_indirect_multi_draw_runs_every_record) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_indirect_multi_draw_runs_every_record");
        return;
    }
    rhi::Device& device = gpu.device();
    const rhi::DeviceCapabilities capabilities = device.capabilities();

    const std::vector<u8> vertex_code = whale_gpu_test::read_test_spirv("r0_fullscreen.vert.spv");
    const std::vector<u8> fragment_code = whale_gpu_test::read_test_spirv("r0_solid.frag.spv");
    REQUIRE(!vertex_code.empty());
    REQUIRE(!fragment_code.empty());

    rhi::TextureDesc target_desc;
    target_desc.width = kTargetSize;
    target_desc.height = kTargetSize;
    target_desc.format = rhi::TextureFormat::Rgba8Unorm;
    target_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc |
                        rhi::TextureUsage::TransferDst;
    auto target = device.create_texture(target_desc);
    REQUIRE(target != nullptr);
    const u64 target_bytes = static_cast<u64>(kTargetSize) * kTargetSize * 4u;
    auto staging = device.create_buffer(nullptr, target_bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);

    rhi::PipelineDesc raster_desc;
    raster_desc.vertex_spirv = vertex_code;
    raster_desc.fragment_spirv = fragment_code;
    raster_desc.use_swapchain_format = false;
    raster_desc.color_format = rhi::TextureFormat::Rgba8Unorm;
    raster_desc.depth_attachment = false;
    raster_desc.depth_test = false;
    raster_desc.depth_write = false;
    auto raster_pipeline = device.create_pipeline(raster_desc);
    REQUIRE(raster_pipeline != nullptr);

    const u32 indices[3] = {0, 1, 2};
    auto index_buffer = device.create_buffer(indices, sizeof(indices), rhi::BufferUsage::Index);
    REQUIRE(index_buffer != nullptr);

    const rhi::ClearColor blue{0.0f, 0.0f, 1.0f, 1.0f};
    const auto render = [&](rhi::Buffer& arguments, bool indexed, u32 count) -> std::vector<u8> {
        const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
            commands.transition(*target, rhi::TextureLayout::TransferDst);
            commands.clear_color(*target, blue);
            commands.transition(*target, rhi::TextureLayout::ColorAttachment);
            commands.begin_rendering(*target, nullptr, true, blue, false);
            commands.set_viewport(0.0f, 0.0f, static_cast<f32>(kTargetSize),
                                  static_cast<f32>(kTargetSize));
            commands.set_scissor(0, 0, kTargetSize, kTargetSize);
            commands.bind_pipeline(*raster_pipeline);
            if (indexed) {
                commands.bind_index_buffer(*index_buffer);
                commands.draw_indexed_indirect(arguments, 0, count);
            } else {
                commands.draw_indirect(arguments, 0, count);
            }
            commands.end_rendering();
            commands.transition(*target, rhi::TextureLayout::TransferSrc);
            commands.copy_texture_to_buffer(*target, *staging);
        });
        if (!submitted) {
            return {};
        }
        std::vector<u8> pixels(static_cast<usize>(target_bytes));
        if (!staging->read(pixels.data(), target_bytes)) {
            return {};
        }
        return pixels;
    };

    // Two VkDrawIndexedIndirectCommand records: the first draws nothing, the second covers the
    // target. A count > 1 that silently records only record 0 leaves the clear color.
    const u32 indexed_records[10] = {
        0, 1, 0, 0, 0, // indexCount, instanceCount, firstIndex, vertexOffset, firstInstance
        3, 1, 0, 0, 0,
    };
    auto indexed_args =
        device.create_buffer(indexed_records, sizeof(indexed_records), rhi::BufferUsage::Indirect);
    REQUIRE(indexed_args != nullptr);
    const std::vector<u8> indexed_pixels = render(*indexed_args, true, 2);
    REQUIRE(indexed_pixels.size() == target_bytes);
    CHECK(indexed_pixels[0] == 255);
    CHECK(indexed_pixels[1] == 0);
    CHECK(indexed_pixels[2] == 0);

    // Same shape for the non-indexed path.
    const u32 plain_records[8] = {
        0, 1, 0, 0, // vertexCount, instanceCount, firstVertex, firstInstance
        3, 1, 0, 0,
    };
    auto plain_args =
        device.create_buffer(plain_records, sizeof(plain_records), rhi::BufferUsage::Indirect);
    REQUIRE(plain_args != nullptr);
    const std::vector<u8> plain_pixels = render(*plain_args, false, 2);
    REQUIRE(plain_pixels.size() == target_bytes);
    CHECK(plain_pixels[0] == 255);
    CHECK(plain_pixels[1] == 0);
    CHECK(plain_pixels[2] == 0);

    std::printf("    multiDrawIndirect=%d maxDrawIndirectCount=%u drawIndirectFirstInstance=%d\n",
                capabilities.multi_draw_indirect ? 1 : 0, capabilities.max_draw_indirect_count,
                capabilities.draw_indirect_first_instance ? 1 : 0);
    if (!capabilities.multi_draw_indirect) {
        CHECK(capabilities.max_draw_indirect_count == 1);
    }
}

TEST_CASE(rhi_indirect_multi_draw_loop_fallback) {
    // force_multi_draw_loop keeps the per-record path covered on hardware that advertises the
    // feature. The capability report must describe the path that is actually recorded.
    whale_gpu_test::GpuContext gpu(rhi::ApiVersion::Latest, true);
    if (!gpu.valid()) {
        gpu.skip("rhi_indirect_multi_draw_loop_fallback");
        return;
    }
    rhi::Device& device = gpu.device();
    const rhi::DeviceCapabilities capabilities = device.capabilities();
    CHECK(!capabilities.multi_draw_indirect);
    CHECK(capabilities.max_draw_indirect_count == 1);

    const std::vector<u8> vertex_code = whale_gpu_test::read_test_spirv("r0_fullscreen.vert.spv");
    const std::vector<u8> fragment_code = whale_gpu_test::read_test_spirv("r0_solid.frag.spv");
    REQUIRE(!vertex_code.empty());
    REQUIRE(!fragment_code.empty());

    rhi::TextureDesc target_desc;
    target_desc.width = kTargetSize;
    target_desc.height = kTargetSize;
    target_desc.format = rhi::TextureFormat::Rgba8Unorm;
    target_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc |
                        rhi::TextureUsage::TransferDst;
    auto target = device.create_texture(target_desc);
    REQUIRE(target != nullptr);
    const u64 target_bytes = static_cast<u64>(kTargetSize) * kTargetSize * 4u;
    auto staging = device.create_buffer(nullptr, target_bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);

    rhi::PipelineDesc raster_desc;
    raster_desc.vertex_spirv = vertex_code;
    raster_desc.fragment_spirv = fragment_code;
    raster_desc.use_swapchain_format = false;
    raster_desc.color_format = rhi::TextureFormat::Rgba8Unorm;
    raster_desc.depth_attachment = false;
    raster_desc.depth_test = false;
    raster_desc.depth_write = false;
    auto raster_pipeline = device.create_pipeline(raster_desc);
    REQUIRE(raster_pipeline != nullptr);

    const u32 indices[3] = {0, 1, 2};
    auto index_buffer = device.create_buffer(indices, sizeof(indices), rhi::BufferUsage::Index);
    REQUIRE(index_buffer != nullptr);
    const u32 indexed_records[10] = {0, 1, 0, 0, 0, 3, 1, 0, 0, 0};
    auto arguments =
        device.create_buffer(indexed_records, sizeof(indexed_records), rhi::BufferUsage::Indirect);
    REQUIRE(arguments != nullptr);

    const rhi::ClearColor blue{0.0f, 0.0f, 1.0f, 1.0f};
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*target, rhi::TextureLayout::TransferDst);
        commands.clear_color(*target, blue);
        commands.transition(*target, rhi::TextureLayout::ColorAttachment);
        commands.begin_rendering(*target, nullptr, true, blue, false);
        commands.set_viewport(0.0f, 0.0f, static_cast<f32>(kTargetSize),
                              static_cast<f32>(kTargetSize));
        commands.set_scissor(0, 0, kTargetSize, kTargetSize);
        commands.bind_pipeline(*raster_pipeline);
        commands.bind_index_buffer(*index_buffer);
        commands.draw_indexed_indirect(*arguments, 0, 2);
        commands.end_rendering();
        commands.transition(*target, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*target, *staging);
    }));

    std::vector<u8> pixels(static_cast<usize>(target_bytes));
    REQUIRE(staging->read(pixels.data(), target_bytes));
    CHECK(pixels[0] == 255);
    CHECK(pixels[1] == 0);
    CHECK(pixels[2] == 0);
}

TEST_CASE(rhi_indirect_argument_and_count_bounds_are_validated) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_indirect_argument_and_count_bounds_are_validated");
        return;
    }
    rhi::Device& device = gpu.device();

    const std::vector<u8> vertex_code = whale_gpu_test::read_test_spirv("r0_fullscreen.vert.spv");
    const std::vector<u8> fragment_code = whale_gpu_test::read_test_spirv("r0_solid.frag.spv");
    REQUIRE(!vertex_code.empty());
    REQUIRE(!fragment_code.empty());

    rhi::TextureDesc target_desc;
    target_desc.width = kTargetSize;
    target_desc.height = kTargetSize;
    target_desc.format = rhi::TextureFormat::Rgba8Unorm;
    target_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc |
                        rhi::TextureUsage::TransferDst;
    auto target = device.create_texture(target_desc);
    REQUIRE(target != nullptr);
    const u64 target_bytes = static_cast<u64>(kTargetSize) * kTargetSize * 4u;
    auto staging = device.create_buffer(nullptr, target_bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);

    // Exactly one VkDrawIndirectCommand. A count larger than one must be clamped to the records
    // that physically fit instead of reading past the buffer.
    const u32 args[4] = {3, 1, 0, 0};
    auto arguments = device.create_buffer(args, sizeof(args), rhi::BufferUsage::Indirect);
    const u32 one = 1;
    auto count_buffer = device.create_buffer(&one, sizeof(one), rhi::BufferUsage::Indirect);
    REQUIRE(arguments != nullptr);
    REQUIRE(count_buffer != nullptr);

    rhi::PipelineDesc raster_desc;
    raster_desc.vertex_spirv = vertex_code;
    raster_desc.fragment_spirv = fragment_code;
    raster_desc.use_swapchain_format = false;
    raster_desc.color_format = rhi::TextureFormat::Rgba8Unorm;
    raster_desc.depth_attachment = false;
    raster_desc.depth_test = false;
    raster_desc.depth_write = false;
    auto raster_pipeline = device.create_pipeline(raster_desc);
    REQUIRE(raster_pipeline != nullptr);

    const rhi::ClearColor blue{0.0f, 0.0f, 1.0f, 1.0f};
    const auto render = [&](const auto& record) -> std::vector<u8> {
        const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
            commands.transition(*target, rhi::TextureLayout::TransferDst);
            commands.clear_color(*target, blue);
            commands.transition(*target, rhi::TextureLayout::ColorAttachment);
            commands.begin_rendering(*target, nullptr, true, blue, false);
            commands.set_viewport(0.0f, 0.0f, static_cast<f32>(kTargetSize),
                                  static_cast<f32>(kTargetSize));
            commands.set_scissor(0, 0, kTargetSize, kTargetSize);
            commands.bind_pipeline(*raster_pipeline);
            record(commands);
            commands.end_rendering();
            commands.transition(*target, rhi::TextureLayout::TransferSrc);
            commands.copy_texture_to_buffer(*target, *staging);
        });
        if (!submitted) {
            return {};
        }
        std::vector<u8> pixels(static_cast<usize>(target_bytes));
        if (!staging->read(pixels.data(), target_bytes)) {
            return {};
        }
        return pixels;
    };

    const auto expect_blue = [](const std::vector<u8>& pixels) {
        REQUIRE(pixels.size() == target_bytes);
        CHECK(pixels[0] == 0);
        CHECK(pixels[1] == 0);
        CHECK(pixels[2] == 255);
        CHECK(pixels[3] == 255);
    };
    const auto expect_red = [](const std::vector<u8>& pixels) {
        REQUIRE(pixels.size() == target_bytes);
        CHECK(pixels[0] == 255);
        CHECK(pixels[1] == 0);
        CHECK(pixels[2] == 0);
    };

    // Zero draws nothing.
    expect_blue(render([&](rhi::CommandList& commands) { commands.draw_indirect(*arguments, 0, 0); }));
    // drawCount <= 1 ignores the stride, so an odd stride still records one draw.
    expect_red(render([&](rhi::CommandList& commands) {
        commands.draw_indirect(*arguments, 0, 1, 3);
    }));
    // A huge count is clamped to the single record that fits and still draws once.
    expect_red(render([&](rhi::CommandList& commands) {
        commands.draw_indirect(*arguments, 0, std::numeric_limits<u32>::max());
    }));
    // offset == size with count 0 touches nothing and is accepted as a no-op.
    expect_blue(render([&](rhi::CommandList& commands) {
        commands.draw_indirect(*arguments, arguments->size(), 0);
    }));
    // A record that does not fit is rejected, not recorded against out-of-bounds memory.
    expect_blue(render([&](rhi::CommandList& commands) {
        commands.draw_indirect(*arguments, arguments->size(), 1);
    }));
    // Overflowing offset arithmetic is rejected before the Vulkan call.
    expect_blue(render([&](rhi::CommandList& commands) {
        commands.draw_indirect(*arguments, std::numeric_limits<u64>::max() - 4ull, 1);
    }));
    // A stride below the record size is invalid even when the caller asks for one record.
    expect_blue(render([&](rhi::CommandList& commands) {
        commands.draw_indirect_count(*arguments, 0, *count_buffer, 0, 1, 3);
    }));
    // The count buffer must contain the 4-byte count at count_offset.
    expect_blue(render([&](rhi::CommandList& commands) {
        commands.draw_indirect_count(*arguments, 0, *count_buffer, count_buffer->size(), 1);
    }));
}

TEST_CASE(rhi_indirect_draw_plain_record) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_indirect_draw_plain_record");
        return;
    }
    rhi::Device& device = gpu.device();

    const std::vector<u8> vertex_code = whale_gpu_test::read_test_spirv("r0_fullscreen.vert.spv");
    const std::vector<u8> fragment_code = whale_gpu_test::read_test_spirv("r0_solid.frag.spv");
    REQUIRE(!vertex_code.empty());
    REQUIRE(!fragment_code.empty());

    rhi::TextureDesc target_desc;
    target_desc.width = kTargetSize;
    target_desc.height = kTargetSize;
    target_desc.format = rhi::TextureFormat::Rgba8Unorm;
    target_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc |
                        rhi::TextureUsage::TransferDst;
    auto target = device.create_texture(target_desc);
    REQUIRE(target != nullptr);
    const u64 target_bytes = static_cast<u64>(kTargetSize) * kTargetSize * 4u;
    auto staging = device.create_buffer(nullptr, target_bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);

    // VkDrawIndirectCommand: 3 vertices, one instance.
    const u32 args[4] = {3, 1, 0, 0};
    auto arguments = device.create_buffer(args, sizeof(args), rhi::BufferUsage::Indirect);
    REQUIRE(arguments != nullptr);

    rhi::PipelineDesc raster_desc;
    raster_desc.vertex_spirv = vertex_code;
    raster_desc.fragment_spirv = fragment_code;
    raster_desc.use_swapchain_format = false;
    raster_desc.color_format = rhi::TextureFormat::Rgba8Unorm;
    raster_desc.depth_attachment = false;
    raster_desc.depth_test = false;
    raster_desc.depth_write = false;
    auto raster_pipeline = device.create_pipeline(raster_desc);
    REQUIRE(raster_pipeline != nullptr);

    const rhi::ClearColor blue{0.0f, 0.0f, 1.0f, 1.0f};
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*target, rhi::TextureLayout::TransferDst);
        commands.clear_color(*target, blue);
        commands.transition(*target, rhi::TextureLayout::ColorAttachment);
        commands.begin_rendering(*target, nullptr, true, blue, false);
        commands.set_viewport(0.0f, 0.0f, static_cast<f32>(kTargetSize),
                              static_cast<f32>(kTargetSize));
        commands.set_scissor(0, 0, kTargetSize, kTargetSize);
        commands.bind_pipeline(*raster_pipeline);
        commands.draw_indirect(*arguments);
        commands.end_rendering();
        commands.transition(*target, rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*target, *staging);
    }));

    std::vector<u8> pixels(static_cast<usize>(target_bytes));
    REQUIRE(staging->read(pixels.data(), target_bytes));
    CHECK(pixels[0] == 255);
    CHECK(pixels[2] == 0);
}
