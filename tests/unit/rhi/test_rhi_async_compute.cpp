// Asynchronous compute ring: capability gate, queue selection, submit/semaphore smoke, N-frame
// output parity against the graphics queue, ownership-transfer bookkeeping, fence reuse and
// resize. Every case runs with the validation layer enabled (GpuContext) and skips when no
// Vulkan device is available.

#include "whale/rhi/Device.h"
#include "gpu_test_context.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <vector>

using namespace whale;

namespace {

constexpr u32 kElementCount = 64;
constexpr u32 kImageSize = 8;
constexpr u64 kElementBytes = static_cast<u64>(kElementCount) * sizeof(u32);

struct IncrementResources {
    std::unique_ptr<rhi::Buffer> storage;
    std::unique_ptr<rhi::Buffer> staging;
    std::unique_ptr<rhi::DescriptorSetLayout> layout;
    std::unique_ptr<rhi::DescriptorSet> descriptors;
    std::unique_ptr<rhi::Pipeline> pipeline;
};

IncrementResources make_increment(rhi::Device& device) {
    IncrementResources resources;
    std::array<u32, kElementCount> zeros{};
    resources.storage = device.create_buffer(zeros.data(), sizeof(zeros), rhi::BufferUsage::Storage);
    resources.staging = device.create_buffer(nullptr, sizeof(zeros), rhi::BufferUsage::Staging);
    if (!resources.storage || !resources.staging) {
        return resources;
    }
    (void)resources.staging->write(zeros.data(), sizeof(zeros));

    const rhi::DescriptorBinding binding{0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute};
    resources.layout =
        device.create_descriptor_set_layout(std::span<const rhi::DescriptorBinding>(&binding, 1));
    if (!resources.layout) {
        return resources;
    }
    resources.descriptors = device.create_descriptor_set(*resources.layout);
    if (!resources.descriptors) {
        return resources;
    }
    resources.descriptors->write_storage_buffer(0, *resources.storage);

    const std::vector<u8> code = whale_gpu_test::read_test_spirv("r0_compute_increment.comp.spv");
    if (code.empty()) {
        return resources;
    }
    const rhi::DescriptorSetLayout* layouts[] = {resources.layout.get()};
    rhi::ComputePipelineDesc desc;
    desc.spirv = code;
    desc.descriptor_layouts = layouts;
    desc.push_constant_size = sizeof(u32);
    desc.name = "async-increment";
    resources.pipeline = device.create_compute_pipeline(desc);
    return resources;
}

// Records one increment dispatch on the supplied list and returns the addend used.
void record_increment(rhi::CommandList& commands, const IncrementResources& resources, u32 addend) {
    commands.bind_compute_pipeline(*resources.pipeline);
    commands.bind_compute_descriptor_set(0, *resources.descriptors);
    commands.push_compute_constants(&addend, sizeof(addend));
    commands.dispatch(1);
}

// These tests do not build a FrameGraph, so nothing transitions the acquired swapchain image.
// Present requires VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; the graph's final transition normally does
// this, and skipping it is a validation error, not a harmless shortcut.
void prepare_present(rhi::Device& device) {
    device.command_list().transition(device.backbuffer(), rhi::TextureLayout::Present);
}

// Runs `frames` increment dispatches, on the async ring when `async` is true and on the graphics
// list otherwise, then returns the storage buffer contents. Both paths execute the same command
// stream; only the queue differs.
std::vector<u32> run_increment_frames(rhi::Device& device, bool async, u32 frames) {
    std::vector<u32> result(kElementCount, 0u);
    IncrementResources resources = make_increment(device);
    if (!resources.pipeline || !resources.staging) {
        return result;
    }
    const u32 addend = 3;
    for (u32 frame = 0; frame < frames; ++frame) {
        if (!device.begin_frame()) {
            return result;
        }
        rhi::CommandList& commands = async ? device.compute_command_list() : device.command_list();
        if (async) {
            record_increment(commands, resources, addend);
            commands.buffer_barrier(*resources.storage, rhi::BufferAccess::ShaderWrite,
                                    rhi::BufferAccess::TransferRead);
            commands.copy_buffer(*resources.storage, *resources.staging, kElementBytes);
            if (!device.submit_compute()) {
                return result;
            }
        } else {
            record_increment(commands, resources, addend);
            commands.buffer_barrier(*resources.storage, rhi::BufferAccess::ShaderWrite,
                                    rhi::BufferAccess::TransferRead);
            commands.copy_buffer(*resources.storage, *resources.staging, kElementBytes);
        }
        prepare_present(device);
        device.end_frame();
    }
    device.wait_idle();
    if (!resources.staging->read(result.data(), kElementBytes)) {
        std::fill(result.begin(), result.end(), 0u);
    }
    return result;
}

} // namespace

TEST_CASE(rhi_async_compute_capability_gate_is_clean_when_not_requested) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_async_compute_capability_gate_is_clean_when_not_requested");
        return;
    }
    rhi::Device& device = gpu.device();
    CHECK(device.validation_enabled());

    const rhi::AsyncComputeSupport support = device.async_compute_support();
    CHECK(!support.enabled);
    CHECK(support.mode == rhi::AsyncComputeMode::Disabled);
    CHECK(!support.overlaps);
    // The reason names the situation instead of leaving the caller to guess.
    CHECK(support.reason != nullptr);
    CHECK(support.reason[0] != '\0');
    // Without the ring every queue query resolves to the graphics family, so a caller that ignores
    // the support flag still records on a valid queue.
    CHECK(device.compute_queue_family() == device.graphics_queue_family());
    CHECK(!device.compute_submitted());
}

TEST_CASE(rhi_async_compute_queue_selection) {
    whale_gpu_test::GpuContext gpu(true);
    if (!gpu.valid()) {
        gpu.skip("rhi_async_compute_queue_selection");
        return;
    }
    rhi::Device& device = gpu.device();
    const rhi::AsyncComputeSupport support = device.async_compute_support();

    CHECK(support.enabled);
    CHECK(support.mode != rhi::AsyncComputeMode::Disabled);
    // `available` means a compute-only family exists, and only that configuration can select it.
    CHECK(support.available == (support.mode == rhi::AsyncComputeMode::Dedicated));
    CHECK(support.overlaps == (support.mode == rhi::AsyncComputeMode::Dedicated));
    if (support.available) {
        CHECK(support.queue_family != device.graphics_queue_family());
        CHECK(device.compute_queue_family() == support.queue_family);
    } else {
        // Overlay: the ring reuses the graphics family, so no ownership transfer is required.
        CHECK(support.queue_family == device.graphics_queue_family());
        CHECK(device.compute_queue_family() == device.graphics_queue_family());
    }
    CHECK(support.reason == nullptr || support.reason[0] == '\0');
}

TEST_CASE(rhi_async_compute_submit_semaphore_smoke) {
    whale_gpu_test::GpuContext gpu(true);
    if (!gpu.valid()) {
        gpu.skip("rhi_async_compute_submit_semaphore_smoke");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.async_compute_support().enabled) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_async_compute_submit_semaphore_smoke: no async ring\n");
        return;
    }

    IncrementResources resources = make_increment(device);
    REQUIRE(resources.pipeline != nullptr);
    REQUIRE(resources.staging != nullptr);

    REQUIRE(device.begin_frame());
    const u64 frame = device.frame_index();
    CHECK(!device.compute_submitted());
    rhi::CommandList& compute = device.compute_command_list();
    const u32 addend = 7;
    record_increment(compute, resources, addend);
    compute.buffer_barrier(*resources.storage, rhi::BufferAccess::ShaderWrite,
                           rhi::BufferAccess::TransferRead);
    compute.copy_buffer(*resources.storage, *resources.staging, kElementBytes);
    CHECK(device.submit_compute());
    CHECK(device.compute_submitted());
    // A second submit in the same frame is rejected instead of corrupting the ring.
    CHECK(!device.submit_compute());
    prepare_present(device);
    device.end_frame();

    device.wait_idle();
    CHECK(device.compute_frame_completed(frame));
    std::array<u32, kElementCount> result{};
    REQUIRE(resources.staging->read(result.data(), sizeof(result)));
    for (const u32 value : result) {
        CHECK(value == addend);
    }
}

TEST_CASE(rhi_async_compute_output_parity_over_frames) {
    constexpr u32 kFrames = 6;
    std::vector<u32> async_result;
    std::vector<u32> sync_result;
    {
        whale_gpu_test::GpuContext gpu(true);
        if (!gpu.valid() || !gpu.device().async_compute_support().enabled) {
            gpu.skip("rhi_async_compute_output_parity_over_frames");
            return;
        }
        async_result = run_increment_frames(gpu.device(), true, kFrames);
    }
    {
        whale_gpu_test::GpuContext gpu;
        if (!gpu.valid()) {
            gpu.skip("rhi_async_compute_output_parity_over_frames");
            return;
        }
        sync_result = run_increment_frames(gpu.device(), false, kFrames);
    }
    REQUIRE(async_result.size() == sync_result.size());
    CHECK(async_result == sync_result);
    // Every frame added `addend`; a dropped or double-submitted frame shows up here.
    for (const u32 value : async_result) {
        CHECK(value == 3u * kFrames);
    }
}

TEST_CASE(rhi_async_compute_ownership_transfer_bookkeeping) {
    whale_gpu_test::GpuContext gpu(true);
    if (!gpu.valid()) {
        gpu.skip("rhi_async_compute_ownership_transfer_bookkeeping");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.async_compute_support().enabled) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_async_compute_ownership_transfer_bookkeeping: no async ring\n");
        return;
    }
    if (!device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_async_compute_ownership_transfer_bookkeeping: no storage image\n");
        return;
    }

    rhi::TextureDesc texture_desc;
    texture_desc.width = kImageSize;
    texture_desc.height = kImageSize;
    texture_desc.format = rhi::TextureFormat::Rgba8Unorm;
    texture_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::TransferSrc;
    texture_desc.name = "async-ownership-image";
    auto texture = device.create_texture(texture_desc);
    REQUIRE(texture != nullptr);

    const u64 bytes = static_cast<u64>(kImageSize) * kImageSize * 4u;
    auto staging = device.create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);

    const rhi::DescriptorBinding binding{0, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute};
    auto layout = device.create_descriptor_set_layout(std::span<const rhi::DescriptorBinding>(&binding, 1));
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
    pipeline_desc.name = "async-storage-image";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u32 graphics_family = device.graphics_queue_family();
    const u32 compute_family = device.compute_queue_family();

    // One frame, two submissions. The async ring writes the image; the graphics submission then
    // reads it on the TRANSFER stage to copy it into the staging buffer. The copy must wait for
    // the compute semaphore: a mask of only FRAGMENT|COMPUTE lets the copy run before the compute
    // dispatch finishes, so this is the workload that exposes the missing TRANSFER wait.
    REQUIRE(device.begin_frame());
    rhi::CommandList& compute = device.compute_command_list();
    compute.acquire_texture(*texture, graphics_family, rhi::TextureLayout::General);
    CHECK(texture->layout() == rhi::TextureLayout::General);
    compute.bind_compute_pipeline(*pipeline);
    compute.bind_compute_descriptor_set(0, *descriptors);
    compute.dispatch(1, 1, 1);
    compute.release_texture(*texture, graphics_family);
    // A release never changes the layout; the receiving family applies the transition.
    CHECK(texture->layout() == rhi::TextureLayout::General);
    REQUIRE(device.submit_compute());

    rhi::CommandList& graphics = device.command_list();
    graphics.acquire_texture(*texture, compute_family, rhi::TextureLayout::TransferSrc);
    CHECK(texture->layout() == rhi::TextureLayout::TransferSrc);
    graphics.copy_texture_to_buffer(*texture, *staging);
    graphics.release_texture(*texture, compute_family);
    prepare_present(device);
    device.end_frame();
    device.wait_idle();

    std::vector<u8> pixels(static_cast<usize>(bytes), 0u);
    REQUIRE(staging->read(pixels.data(), bytes));
    const auto near = [](u8 actual, int expected) {
        return std::abs(static_cast<int>(actual) - expected) <= 1;
    };
    CHECK(near(pixels[0], 64));
    CHECK(near(pixels[1], 128));
    CHECK(near(pixels[2], 191));
    CHECK(pixels[3] == 255);
}

TEST_CASE(rhi_async_compute_fence_reuse) {
    whale_gpu_test::GpuContext gpu(true);
    if (!gpu.valid() || !gpu.device().async_compute_support().enabled) {
        gpu.skip("rhi_async_compute_fence_reuse");
        return;
    }
    rhi::Device& device = gpu.device();
    IncrementResources resources = make_increment(device);
    REQUIRE(resources.pipeline != nullptr);
    REQUIRE(resources.staging != nullptr);

    // More frames than slots in flight: every slot fence and command pool is reused at least twice
    // without the CPU waiting on the GPU between submissions.
    constexpr u32 kFrames = 5;
    std::vector<u64> frame_indices;
    for (u32 frame = 0; frame < kFrames; ++frame) {
        REQUIRE(device.begin_frame());
        frame_indices.push_back(device.frame_index());
        rhi::CommandList& compute = device.compute_command_list();
        record_increment(compute, resources, 1);
        compute.buffer_barrier(*resources.storage, rhi::BufferAccess::ShaderWrite,
                               rhi::BufferAccess::TransferRead);
        compute.copy_buffer(*resources.storage, *resources.staging, kElementBytes);
        REQUIRE(device.submit_compute());
        prepare_present(device);
        device.end_frame();
        // The query is non-blocking: it may report either state, but it must never read a fence
        // that the ring has not submitted yet.
        (void)device.compute_frame_completed(frame_indices.back());
    }

    // begin_frame() waits on the slot fence, so at least the older frames are complete before the
    // device goes idle.
    device.wait_idle();
    for (const u64 frame : frame_indices) {
        CHECK(device.compute_frame_completed(frame));
    }
    std::array<u32, kElementCount> result{};
    REQUIRE(resources.staging->read(result.data(), sizeof(result)));
    for (const u32 value : result) {
        CHECK(value == kFrames);
    }
}

TEST_CASE(rhi_async_compute_three_frame_ring) {
    constexpr u32 kFrames = 9;
    std::vector<u32> async_result;
    std::vector<u32> sync_result;
    {
        whale_gpu_test::GpuContext gpu(true, 3);
        if (!gpu.valid() || !gpu.device().async_compute_support().enabled) {
            gpu.skip("rhi_async_compute_three_frame_ring");
            return;
        }
        CHECK(gpu.device().frames_in_flight() == 3);
        async_result = run_increment_frames(gpu.device(), true, kFrames);
    }
    {
        whale_gpu_test::GpuContext gpu(false, 3);
        if (!gpu.valid()) {
            gpu.skip("rhi_async_compute_three_frame_ring");
            return;
        }
        CHECK(gpu.device().frames_in_flight() == 3);
        sync_result = run_increment_frames(gpu.device(), false, kFrames);
    }
    REQUIRE(async_result.size() == sync_result.size());
    CHECK(async_result == sync_result);
    for (const u32 value : async_result) {
        CHECK(value == 3u * kFrames);
    }
}

TEST_CASE(rhi_async_compute_resize) {
    whale_gpu_test::GpuContext gpu(true);
    if (!gpu.valid() || !gpu.device().async_compute_support().enabled) {
        gpu.skip("rhi_async_compute_resize");
        return;
    }
    rhi::Device& device = gpu.device();
    IncrementResources resources = make_increment(device);
    REQUIRE(resources.pipeline != nullptr);
    REQUIRE(resources.staging != nullptr);

    const auto run_frame = [&]() -> bool {
        if (!device.begin_frame()) {
            return false;
        }
        rhi::CommandList& compute = device.compute_command_list();
        record_increment(compute, resources, 2);
        compute.buffer_barrier(*resources.storage, rhi::BufferAccess::ShaderWrite,
                               rhi::BufferAccess::TransferRead);
        compute.copy_buffer(*resources.storage, *resources.staging, kElementBytes);
        if (!device.submit_compute()) {
            return false;
        }
        prepare_present(device);
        device.end_frame();
        return true;
    };

    REQUIRE(run_frame());
    REQUIRE(run_frame());
    device.resize(96, 80);
    REQUIRE(run_frame());
    REQUIRE(run_frame());
    device.wait_idle();
    // A hidden SDL window reports a fixed surface extent, so the request can be clamped; what this
    // case proves is that a swapchain rebuild does not strand the compute ring.
    CHECK(device.width() > 0);
    CHECK(device.height() > 0);
    std::array<u32, kElementCount> result{};
    REQUIRE(resources.staging->read(result.data(), sizeof(result)));
    for (const u32 value : result) {
        CHECK(value == 8u);
    }
}
