// Configurable submission ring: depth reporting, slot cycling, fence reuse, a per-slot history
// ring whose frame N reads N-1 and reuses a slot only after its fence retired, and resize.
// Every case runs with the validation layer enabled (GpuContext) and skips when no Vulkan device
// is available.

#include "whale/rhi/Device.h"
#include "gpu_test_context.h"
#include "test_framework.h"

#include <array>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <utility>
#include <vector>

using namespace whale;

namespace {

constexpr u32 kValueBytes = sizeof(u32);

// These tests do not build a FrameGraph, so nothing transitions the acquired swapchain image.
// Present requires VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; skipping it is a validation error.
void prepare_present(rhi::Device& device) {
    device.command_list().transition(device.backbuffer(), rhi::TextureLayout::Present);
}

// Runs `frames` frames on a device with `slots` frames in flight. Each frame N:
//   * copies N from a per-frame staging buffer into history[N % slots],
//   * copies history[(N-1) % slots] into a distinct readback buffer.
// After the loop every readback must contain N-1 (or the poison value for frame 0). The writes
// are GPU copies, not host writes: frame N reads the value frame N-1 produced, while the slot is
// reused R frames later. A host write to a slot that another frame is still reading would be a
// different (and invalid) pattern; the renderer's host-written rings are read by the frame that
// writes them, so their reuse distance is R, not R+1.
void run_history_ring(rhi::Device& device, u32 slots, u32 frames) {
    REQUIRE(device.frames_in_flight() == slots);

    std::array<std::unique_ptr<rhi::Buffer>, 3> history{};
    const u32 poison = 0xffffffffu;
    for (u32 slot = 0; slot < slots; ++slot) {
        history[slot] = device.create_buffer(&poison, kValueBytes, rhi::BufferUsage::Storage);
        REQUIRE(history[slot] != nullptr);
    }

    std::vector<std::unique_ptr<rhi::Buffer>> sources;
    std::vector<std::unique_ptr<rhi::Buffer>> readbacks;
    sources.reserve(frames);
    readbacks.reserve(frames);
    for (u32 frame = 0; frame < frames; ++frame) {
        auto source = device.create_buffer(nullptr, kValueBytes, rhi::BufferUsage::Staging);
        auto readback = device.create_buffer(nullptr, kValueBytes, rhi::BufferUsage::Staging);
        REQUIRE(source != nullptr);
        REQUIRE(readback != nullptr);
        sources.push_back(std::move(source));
        readbacks.push_back(std::move(readback));
    }

    for (u32 frame = 0; frame < frames; ++frame) {
        REQUIRE(device.begin_frame());
        const u32 slot = frame % device.frames_in_flight();
        const u32 previous_slot =
            (slot + device.frames_in_flight() - 1u) % device.frames_in_flight();

        REQUIRE(sources[frame]->write(&frame, sizeof(frame)));
        rhi::CommandList& commands = device.command_list();
        commands.buffer_barrier(*sources[frame], rhi::BufferAccess::HostWrite,
                                rhi::BufferAccess::TransferRead);
        commands.buffer_barrier(*history[slot], rhi::BufferAccess::TransferRead,
                                rhi::BufferAccess::TransferWrite);
        commands.copy_buffer(*sources[frame], *history[slot], kValueBytes);
        commands.buffer_barrier(*history[slot], rhi::BufferAccess::TransferWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*history[previous_slot], *readbacks[frame], kValueBytes);
        prepare_present(device);
        device.end_frame();
    }

    device.wait_idle();
    for (u32 frame = 0; frame < frames; ++frame) {
        u32 value = 0;
        REQUIRE(readbacks[frame]->read(&value, sizeof(value)));
        if (frame == 0) {
            CHECK(value == 0xffffffffu);
        } else {
            if (value != frame - 1u) {
                std::printf("    ring %u frame %u read %u (expected %u)\n", slots, frame, value,
                            frame - 1u);
            }
            CHECK(value == frame - 1u);
        }
    }
}

} // namespace

TEST_CASE(rhi_frames_in_flight_reports_requested_depth) {
    for (const u32 requested : {2u, 3u}) {
        whale_gpu_test::GpuContext gpu(false, requested);
        if (!gpu.valid()) {
            gpu.skip("rhi_frames_in_flight_reports_requested_depth");
            return;
        }
        CHECK(gpu.device().frames_in_flight() == requested);
        CHECK(gpu.device().validation_enabled());
    }
}

TEST_CASE(rhi_frames_in_flight_clamps_out_of_range) {
    // The public contract is [2, 3]: zero and 1 behave as two; anything above behaves as three.
    for (const auto [requested, expected] : {std::pair{0u, 2u}, std::pair{1u, 2u},
                                             std::pair{4u, 3u}, std::pair{99u, 3u}}) {
        whale_gpu_test::GpuContext gpu(false, requested);
        if (!gpu.valid()) {
            gpu.skip("rhi_frames_in_flight_clamps_out_of_range");
            return;
        }
        CHECK(gpu.device().frames_in_flight() == expected);
    }
}

TEST_CASE(rhi_frames_in_flight_slot_cycle_and_fence_reuse) {
    for (const u32 slots : {2u, 3u}) {
        whale_gpu_test::GpuContext gpu(false, slots);
        if (!gpu.valid()) {
            gpu.skip("rhi_frames_in_flight_slot_cycle_and_fence_reuse");
            return;
        }
        run_history_ring(gpu.device(), slots, slots * 3u);
    }
}

TEST_CASE(rhi_frames_in_flight_resize_keeps_the_ring) {
    whale_gpu_test::GpuContext gpu(false, 3);
    if (!gpu.valid()) {
        gpu.skip("rhi_frames_in_flight_resize_keeps_the_ring");
        return;
    }
    rhi::Device& device = gpu.device();
    REQUIRE(device.frames_in_flight() == 3);

    const auto run_frame = [&]() -> bool {
        if (!device.begin_frame()) {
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
    REQUIRE(run_frame());
    device.wait_idle();
    CHECK(device.width() > 0);
    CHECK(device.height() > 0);
    CHECK(device.frames_in_flight() == 3);
}

// (5) begin_frame() must refuse a second frame while one is open.
//
// MEASURED (before): a second begin_frame() returned true. It waits the slot fence again,
// acquires a second swapchain image, and re-submits image_available[slot] - a binary semaphore
// the still-unsubmitted command buffer already waits on. Signalling it twice before the wait is
// consumed is invalid, and the first acquired image is never presented, so the submit/present
// chain wedges. Every sibling misuse path is refused (end_frame() without a frame,
// submit_immediate() inside a frame, a second submit_compute()), so this one is now too.
TEST_CASE(rhi_frame_begin_rejects_a_second_open_frame) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_frame_begin_rejects_a_second_open_frame");
        return;
    }
    rhi::Device& device = gpu.device();

    REQUIRE(device.begin_frame());
    CHECK(!device.begin_frame());

    // The first frame is still usable: record and submit it normally so the fixture tears down
    // cleanly. (A second present/acquire pair is not attempted here: the hidden-window fixture on
    // this host never retires a presented image, so a re-acquire would block on
    // vkAcquireNextImage and hang the suite - every other case in this file submits one frame.)
    prepare_present(device);
    device.end_frame();
    device.wait_idle();
}
