// Vulkan API-version selection: DeviceDesc::max_api_version caps the core version the RHI uses.
// A 1.3 driver can run the same physical device with only 1.1 feature structs and commands, which
// is the only way to exercise a 1.1 device path without a 1.1-only machine. Every case enables the
// validation layer through GpuContext.

#include "whale/rhi/Device.h"
#include "gpu_test_context.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <vector>

using namespace whale;

namespace {

// VK_MAKE_API_VERSION-compatible packed values, kept local so the test does not include Vulkan.
constexpr u32 kApi11 = (1u << 22u) | (1u << 12u);
constexpr u32 kApi12 = (1u << 22u) | (2u << 12u);
constexpr u32 kApi13 = (1u << 22u) | (3u << 12u);

u32 api_major(u32 version) {
    return (version >> 22u) & 0x7fu;
}

u32 api_minor(u32 version) {
    return (version >> 12u) & 0x3ffu;
}

// Compute, transfer and graphics in one device. The shaders are the R0 test shaders compiled
// for vulkan1.2; a device whose physical version is below 1.2 cannot load them, so callers skip.
bool compute_smoke(rhi::Device& device) {
    constexpr u32 kElements = 64;
    std::array<u32, kElements> zeros{};
    auto storage = device.create_buffer(zeros.data(), sizeof(zeros), rhi::BufferUsage::Storage);
    auto staging = device.create_buffer(nullptr, sizeof(zeros), rhi::BufferUsage::Staging);
    if (!storage || !staging) {
        return false;
    }

    const rhi::DescriptorBinding binding{0, rhi::DescriptorType::StorageBuffer,
                                         rhi::ShaderStage::Compute};
    auto layout = device.create_descriptor_set_layout(
        std::span<const rhi::DescriptorBinding>(&binding, 1));
    if (!layout) {
        return false;
    }
    auto set = device.create_descriptor_set(*layout);
    if (!set) {
        return false;
    }
    set->write_storage_buffer(0, *storage);

    const std::vector<u8> code = whale_gpu_test::read_test_spirv("r0_compute_increment.comp.spv");
    if (code.empty()) {
        return false;
    }
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc desc;
    desc.spirv = code;
    desc.descriptor_layouts = layouts;
    desc.push_constant_size = sizeof(u32);
    auto pipeline = device.create_compute_pipeline(desc);
    if (!pipeline) {
        return false;
    }

    const u32 addend = 5;
    if (!device.submit_immediate([&](rhi::CommandList& commands) {
            commands.bind_compute_pipeline(*pipeline);
            commands.bind_compute_descriptor_set(0, *set);
            commands.push_compute_constants(&addend, sizeof(addend));
            commands.dispatch(1);
            commands.buffer_barrier(*storage, rhi::BufferAccess::ShaderWrite,
                                    rhi::BufferAccess::TransferRead);
            commands.copy_buffer(*storage, *staging, sizeof(zeros));
        })) {
        return false;
    }

    std::array<u32, kElements> result{};
    if (!staging->read(result.data(), sizeof(result))) {
        return false;
    }
    for (const u32 value : result) {
        if (value != 5) {
            return false;
        }
    }
    return true;
}

bool graphics_smoke(rhi::Device& device) {
    constexpr u32 kSize = 8;
    rhi::TextureDesc target_desc;
    target_desc.width = kSize;
    target_desc.height = kSize;
    target_desc.format = rhi::TextureFormat::Rgba8Unorm;
    target_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc |
                        rhi::TextureUsage::TransferDst;
    target_desc.name = "api-version-smoke";
    auto target = device.create_texture(target_desc);
    if (!target) {
        return false;
    }
    const u64 target_bytes = static_cast<u64>(kSize) * kSize * 4u;
    auto staging = device.create_buffer(nullptr, target_bytes, rhi::BufferUsage::Staging);
    if (!staging) {
        return false;
    }

    const std::vector<u8> vertex_code = whale_gpu_test::read_test_spirv("r0_fullscreen.vert.spv");
    const std::vector<u8> fragment_code = whale_gpu_test::read_test_spirv("r0_solid.frag.spv");
    if (vertex_code.empty() || fragment_code.empty()) {
        return false;
    }
    rhi::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_spirv = vertex_code;
    pipeline_desc.fragment_spirv = fragment_code;
    pipeline_desc.use_swapchain_format = false;
    pipeline_desc.color_format = rhi::TextureFormat::Rgba8Unorm;
    pipeline_desc.depth_attachment = false;
    pipeline_desc.depth_test = false;
    pipeline_desc.depth_write = false;
    auto pipeline = device.create_pipeline(pipeline_desc);
    if (!pipeline) {
        return false;
    }

    const rhi::ClearColor blue{0.0f, 0.0f, 1.0f, 1.0f};
    if (!device.submit_immediate([&](rhi::CommandList& commands) {
            commands.transition(*target, rhi::TextureLayout::TransferDst);
            commands.clear_color(*target, blue);
            commands.transition(*target, rhi::TextureLayout::ColorAttachment);
            commands.begin_rendering(*target, nullptr, true, blue, false);
            commands.set_viewport(0.0f, 0.0f, static_cast<f32>(kSize), static_cast<f32>(kSize));
            commands.set_scissor(0, 0, kSize, kSize);
            commands.bind_pipeline(*pipeline);
            commands.draw(3);
            commands.end_rendering();
            commands.transition(*target, rhi::TextureLayout::TransferSrc);
            commands.copy_texture_to_buffer(*target, *staging);
        })) {
        return false;
    }

    std::array<u8, 4> pixel{};
    if (!staging->read(pixel.data(), pixel.size())) {
        return false;
    }
    return pixel[0] == 255 && pixel[1] == 0 && pixel[2] == 0 && pixel[3] == 255;
}

} // namespace

TEST_CASE(rhi_api_version_1_1_gates_core_1_2_features) {
    whale_gpu_test::GpuContext gpu(rhi::ApiVersion::Vulkan11);
    if (!gpu.valid()) {
        gpu.skip("rhi_api_version_1_1_gates_core_1_2_features");
        return;
    }
    rhi::Device& device = gpu.device();
    const rhi::DeviceCapabilities capabilities = device.capabilities();

    CHECK(device.validation_enabled());
    CHECK(api_major(capabilities.api_version) == 1);
    CHECK(api_minor(capabilities.api_version) == 1);
    CHECK(capabilities.api_version == kApi11);
    CHECK(capabilities.physical_device_api_version >= capabilities.api_version);
    CHECK(device.api_version() == capabilities.api_version);
    CHECK(device.native_handles().api_version == capabilities.api_version);

    // Everything introduced by core 1.2 must stay off: descriptor indexing, draw indirect count
    // and the buffer-device-address based ray tracing path.
    CHECK(!capabilities.descriptor_indexing);
    CHECK(!capabilities.descriptor_indexing_partially_bound);
    CHECK(!capabilities.descriptor_indexing_update_after_bind);
    CHECK(!capabilities.indirect_draw_count);
    CHECK(!capabilities.ray_tracing);
    CHECK(!capabilities.ray_query);

    // A descriptor array is rejected before a 1.2 layout is created.
    const rhi::DescriptorBinding array_binding{0, rhi::DescriptorType::CombinedImageSampler,
                                               rhi::ShaderStage::Compute, 2, true, true};
    auto array_layout = device.create_descriptor_set_layout(
        std::span<const rhi::DescriptorBinding>(&array_binding, 1));
    CHECK(array_layout == nullptr);
}

TEST_CASE(rhi_api_version_1_1_runs_compute_graphics_transfer) {
    whale_gpu_test::GpuContext gpu(rhi::ApiVersion::Vulkan11);
    if (!gpu.valid()) {
        gpu.skip("rhi_api_version_1_1_runs_compute_graphics_transfer");
        return;
    }
    rhi::Device& device = gpu.device();
    const rhi::DeviceCapabilities capabilities = device.capabilities();
    if (capabilities.physical_device_api_version < kApi12) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_api_version_1_1_runs_compute_graphics_transfer: "
                    "physical device is %u.%u, test SPIR-V targets 1.2\n",
                    api_major(capabilities.physical_device_api_version),
                    api_minor(capabilities.physical_device_api_version));
        return;
    }

    CHECK(compute_smoke(device));
    CHECK(graphics_smoke(device));

    // drawIndirectCount is core 1.2. The command list must reject it rather than record a
    // command the capped device cannot execute (VUID-vkCmdDrawIndirectCount-None-04445).
    const u32 args[4] = {0, 0, 0, 0};
    const u32 zero_count = 0;
    auto arguments = device.create_buffer(args, sizeof(args), rhi::BufferUsage::Indirect);
    auto count = device.create_buffer(&zero_count, sizeof(zero_count), rhi::BufferUsage::Indirect);
    REQUIRE(arguments != nullptr);
    REQUIRE(count != nullptr);
    CHECK(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.draw_indirect_count(*arguments, 0, *count, 0, 1);
    }));
}

TEST_CASE(rhi_api_version_1_2_keeps_1_2_features) {
    rhi::DeviceCapabilities reference;
    {
        whale_gpu_test::GpuContext gpu;
        if (!gpu.valid()) {
            gpu.skip("rhi_api_version_1_2_keeps_1_2_features");
            return;
        }
        reference = gpu.device().capabilities();
    }
    if (reference.physical_device_api_version < kApi12) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_api_version_1_2_keeps_1_2_features: physical device is %u.%u\n",
                    api_major(reference.physical_device_api_version),
                    api_minor(reference.physical_device_api_version));
        return;
    }

    whale_gpu_test::GpuContext gpu(rhi::ApiVersion::Vulkan12);
    if (!gpu.valid()) {
        gpu.skip("rhi_api_version_1_2_keeps_1_2_features");
        return;
    }
    const rhi::DeviceCapabilities capabilities = gpu.device().capabilities();
    CHECK(api_minor(capabilities.api_version) == 2);
    CHECK(capabilities.api_version <= reference.physical_device_api_version);
    // The 1.2 cap must query the same core 1.2 feature bits as the uncapped path.
    CHECK(capabilities.descriptor_indexing == reference.descriptor_indexing);
    CHECK(capabilities.indirect_draw_count == reference.indirect_draw_count);
    CHECK(capabilities.ray_tracing == reference.ray_tracing);
    // multiDrawIndirect is core 1.0 and is not affected by the cap.
    CHECK(capabilities.multi_draw_indirect == reference.multi_draw_indirect);
    CHECK(capabilities.draw_indirect_first_instance ==
          reference.draw_indirect_first_instance);
}

TEST_CASE(rhi_api_version_latest_follows_physical_device) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_api_version_latest_follows_physical_device");
        return;
    }
    rhi::Device& device = gpu.device();
    const rhi::DeviceCapabilities capabilities = device.capabilities();
    CHECK(capabilities.api_version == capabilities.physical_device_api_version);
    CHECK(device.api_version() == capabilities.api_version);
    // The UI backend keeps its historical 1.2 ceiling on the default path.
    CHECK(device.native_handles().api_version ==
          std::min(capabilities.api_version, kApi12));

    if (capabilities.physical_device_api_version >= kApi13) {
        CHECK(api_minor(capabilities.api_version) >= 3);
        CHECK(device.dynamic_rendering_enabled());
    } else {
        std::printf("    physical device is %u.%u; no core 1.3 path to check\n",
                    api_major(capabilities.physical_device_api_version),
                    api_minor(capabilities.physical_device_api_version));
    }
}

TEST_CASE(rhi_api_version_1_3_cap_selects_core_1_3) {
    rhi::DeviceCapabilities reference;
    {
        whale_gpu_test::GpuContext gpu;
        if (!gpu.valid()) {
            gpu.skip("rhi_api_version_1_3_cap_selects_core_1_3");
            return;
        }
        reference = gpu.device().capabilities();
    }
    if (reference.physical_device_api_version < kApi13) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_api_version_1_3_cap_selects_core_1_3: physical device is %u.%u\n",
                    api_major(reference.physical_device_api_version),
                    api_minor(reference.physical_device_api_version));
        return;
    }

    whale_gpu_test::GpuContext gpu(rhi::ApiVersion::Vulkan13);
    if (!gpu.valid()) {
        gpu.skip("rhi_api_version_1_3_cap_selects_core_1_3");
        return;
    }
    const rhi::DeviceCapabilities capabilities = gpu.device().capabilities();
    CHECK(api_minor(capabilities.api_version) == 3);
    CHECK(capabilities.descriptor_indexing == reference.descriptor_indexing);
    CHECK(capabilities.indirect_draw_count == reference.indirect_draw_count);
    CHECK(gpu.device().dynamic_rendering_enabled());
}
