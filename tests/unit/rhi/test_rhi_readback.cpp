// Frame-gated capture readback. A ticket names the submission that produced the image-to-buffer
// copy, so the caller waits on that frame slot's existing graphics fence instead of
// end_frame() + wait_idle(). These cases run with validation enabled and skip without a device.

#include "whale/rhi/Device.h"
#include "gpu_test_context.h"
#include "test_framework.h"

#include <array>
#include <cstdio>
#include <memory>
#include <utility>
#include <vector>

using namespace whale;

namespace {

constexpr u32 kWidth = 2;
constexpr u32 kHeight = 2;
constexpr u64 kTexelBytes = 8; // RGBA16F
constexpr u64 kCaptureBytes = kWidth * kHeight * kTexelBytes;

using Pixels = std::array<u16, kWidth * kHeight * 4>;

// Four distinct finite half-float-ish texels. The exact bit patterns are what matters; the copy
// must not reinterpret them.
Pixels pattern(u32 seed) {
    Pixels pixels{};
    for (usize index = 0; index < pixels.size(); ++index) {
        pixels[index] = static_cast<u16>(0x3c00u + seed * 0x10u + static_cast<u32>(index));
    }
    return pixels;
}

// These cases do not build a FrameGraph, so nothing transitions the acquired swapchain image.
void prepare_present(rhi::Device& device) {
    device.command_list().transition(device.backbuffer(), rhi::TextureLayout::Present);
}

bool submit_empty_frame(rhi::Device& device) {
    if (!device.begin_frame()) {
        return false;
    }
    prepare_present(device);
    device.end_frame();
    return true;
}

std::unique_ptr<rhi::Texture> make_capture_texture(rhi::Device& device, const Pixels& pixels,
                                                   const char* name) {
    rhi::TextureDesc desc;
    desc.width = kWidth;
    desc.height = kHeight;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst | rhi::TextureUsage::TransferSrc;
    desc.name = name;
    auto texture = device.create_texture(desc);
    if (texture == nullptr) {
        return nullptr;
    }
    if (!device.upload_texture(*texture, pixels.data(), pixels.size() * sizeof(u16))) {
        return nullptr;
    }
    return texture;
}

void check_pixels(const Pixels& actual, const Pixels& expected, const char* label) {
    for (usize index = 0; index < actual.size(); ++index) {
        if (actual[index] != expected[index]) {
            std::printf("    %s texel %zu = 0x%04x (expected 0x%04x)\n", label, index,
                        static_cast<unsigned>(actual[index]), static_cast<unsigned>(expected[index]));
        }
        CHECK(actual[index] == expected[index]);
    }
}

} // namespace

// Frame N records the capture. Frames N+1 and N+2 are submitted without wait_idle(); the ticket
// then returns the exact image bytes. With two slots frame N+2 has already reused and waited the
// producing slot; with three slots the ticket's own fence is the one that blocks. Both are
// correct and neither idle-waits the device.
TEST_CASE(rhi_readback_ticket_survives_later_frames_without_wait_idle) {
    for (const u32 slots : {2u, 3u}) {
        whale_gpu_test::GpuContext gpu(false, slots);
        if (!gpu.valid()) {
            gpu.skip("rhi_readback_ticket_survives_later_frames_without_wait_idle");
            return;
        }
        rhi::Device& device = gpu.device();
        if (!device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
            test::report_skip("rhi_readback_ticket_survives_later_frames_without_wait_idle",
                              "RGBA16F unsupported");
            return;
        }
        REQUIRE(device.frames_in_flight() == slots);
        CHECK(device.validation_enabled());

        const Pixels expected = pattern(1);
        auto texture = make_capture_texture(device, expected, "rhi-readback-frame-gate");
        auto staging = device.create_buffer(nullptr, kCaptureBytes, rhi::BufferUsage::Staging);
        auto other = device.create_buffer(nullptr, kCaptureBytes, rhi::BufferUsage::Staging);
        REQUIRE(texture != nullptr);
        REQUIRE(staging != nullptr);
        REQUIRE(other != nullptr);

        rhi::ReadbackTicket ticket;
        REQUIRE(device.begin_frame());
        REQUIRE(device.capture_texture(*texture, *staging, 0, &ticket));
        CHECK(ticket.valid);
        CHECK(ticket.frame_index == device.frame_index());
        CHECK(ticket.slot == device.frame_index() % slots);
        CHECK(ticket.slot_count == slots);
        // Before end_frame() there is no submission to wait on. Neither query may block, and the
        // checked read must refuse rather than map the buffer.
        CHECK(device.readback_status(ticket) == rhi::ReadbackStatus::NotSubmitted);
        CHECK(device.wait_readback(ticket, 0) == rhi::ReadbackStatus::NotSubmitted);
        Pixels early{};
        CHECK(!device.read_buffer(*other, ticket, early.data(), sizeof(early)));

        prepare_present(device);
        device.end_frame();

        // Frames N+1 and N+2, with no wait_idle() and no frame_completed() polling.
        REQUIRE(submit_empty_frame(device));
        REQUIRE(submit_empty_frame(device));

        CHECK(device.wait_readback(ticket, rhi::kReadbackMaxTimeoutNs) == rhi::ReadbackStatus::Ok);

        Pixels actual{};
        REQUIRE(device.read_buffer(*staging, ticket, actual.data(), sizeof(actual)));
        check_pixels(actual, expected, "frame-gated");

        // A ticket may be waited twice; the second call is a no-op once retired.
        CHECK(device.readback_status(ticket) == rhi::ReadbackStatus::Ok);
        CHECK(device.wait_readback(ticket, 0) == rhi::ReadbackStatus::Ok);
        Pixels again{};
        REQUIRE(staging->read(again.data(), sizeof(again)));
        check_pixels(again, expected, "second wait");

        // read_buffer validates the ticket/buffer pairing instead of silently reading the wrong
        // staging allocation.
        CHECK(!device.read_buffer(*other, ticket, actual.data(), sizeof(actual)));
    }
}

// A ticket must keep naming its own submission after the slot is reused by a newer frame. The
// second capture uses the same slot as the first; waiting the first ticket after the second was
// submitted must still return the first image.
TEST_CASE(rhi_readback_ticket_survives_slot_wrap) {
    for (const u32 slots : {2u, 3u}) {
        whale_gpu_test::GpuContext gpu(false, slots);
        if (!gpu.valid()) {
            gpu.skip("rhi_readback_ticket_survives_slot_wrap");
            return;
        }
        rhi::Device& device = gpu.device();
        if (!device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
            test::report_skip("rhi_readback_ticket_survives_slot_wrap", "RGBA16F unsupported");
            return;
        }

        const Pixels first_expected = pattern(2);
        const Pixels second_expected = pattern(7);
        auto first_texture = make_capture_texture(device, first_expected, "rhi-readback-wrap-a");
        auto second_texture = make_capture_texture(device, second_expected, "rhi-readback-wrap-b");
        auto first_staging = device.create_buffer(nullptr, kCaptureBytes, rhi::BufferUsage::Staging);
        auto second_staging = device.create_buffer(nullptr, kCaptureBytes, rhi::BufferUsage::Staging);
        REQUIRE(first_texture != nullptr);
        REQUIRE(second_texture != nullptr);
        REQUIRE(first_staging != nullptr);
        REQUIRE(second_staging != nullptr);

        rhi::ReadbackTicket first_ticket;
        REQUIRE(device.begin_frame());
        const u64 first_frame = device.frame_index();
        REQUIRE(device.capture_texture(*first_texture, *first_staging, 0, &first_ticket));
        prepare_present(device);
        device.end_frame();

        // Advance to the frame that reuses the first ticket's slot: N + slots.
        for (u32 index = 0; index + 1u < slots; ++index) {
            REQUIRE(submit_empty_frame(device));
        }

        rhi::ReadbackTicket second_ticket;
        REQUIRE(device.begin_frame());
        CHECK(device.frame_index() == first_frame + slots);
        CHECK(device.frame_index() % slots == first_ticket.slot);
        REQUIRE(device.capture_texture(*second_texture, *second_staging, 0, &second_ticket));
        CHECK(second_ticket.slot == first_ticket.slot);
        CHECK(second_ticket.frame_index > first_ticket.frame_index);
        prepare_present(device);
        device.end_frame();

        // The newer submission owns the slot fence now. The older ticket is still exact and its
        // wait must resolve through the in-order retirement proof, not by returning a stale slot.
        CHECK(device.wait_readback(first_ticket, rhi::kReadbackMaxTimeoutNs) == rhi::ReadbackStatus::Ok);
        Pixels first_actual{};
        REQUIRE(device.read_buffer(*first_staging, first_ticket, first_actual.data(), sizeof(first_actual)));
        check_pixels(first_actual, first_expected, "pre-wrap");

        CHECK(device.wait_readback(second_ticket, rhi::kReadbackMaxTimeoutNs) == rhi::ReadbackStatus::Ok);
        Pixels second_actual{};
        REQUIRE(
            device.read_buffer(*second_staging, second_ticket, second_actual.data(), sizeof(second_actual)));
        check_pixels(second_actual, second_expected, "post-wrap");

        // The wrapped ticket remains readable after the newer one retired.
        CHECK(device.wait_readback(first_ticket, 0) == rhi::ReadbackStatus::Ok);
    }
}

// A bounded wait must not turn into a busy loop or a device-wide stall. Frame 0 queues a large
// transfer; frame 1 records the capture but cannot execute until frame 0 retires. A zero-budget
// wait therefore has to time out, and the ticket must stay usable afterwards.
TEST_CASE(rhi_readback_wait_timeout_is_bounded_and_recoverable) {
    whale_gpu_test::GpuContext gpu(false, 3);
    if (!gpu.valid()) {
        gpu.skip("rhi_readback_wait_timeout_is_bounded_and_recoverable");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
        test::report_skip("rhi_readback_wait_timeout_is_bounded_and_recoverable", "RGBA16F unsupported");
        return;
    }

    constexpr u64 kHeavyBytes = 4ull * 1024ull * 1024ull;
    constexpr u32 kHeavyCopies = 64; // 256 MiB of queued transfer work.
    auto heavy_source = device.create_buffer(nullptr, kHeavyBytes, rhi::BufferUsage::Storage);
    auto heavy_destination = device.create_buffer(nullptr, kHeavyBytes, rhi::BufferUsage::Storage);
    REQUIRE(heavy_source != nullptr);
    REQUIRE(heavy_destination != nullptr);

    // Frame 0: keep the graphics queue busy long enough that frame 1 cannot retire immediately.
    REQUIRE(device.begin_frame());
    for (u32 copy = 0; copy < kHeavyCopies; ++copy) {
        device.command_list().copy_buffer(*heavy_source, *heavy_destination, kHeavyBytes);
        device.command_list().buffer_barrier(*heavy_destination, rhi::BufferAccess::TransferWrite,
                                             rhi::BufferAccess::TransferWrite);
    }
    prepare_present(device);
    device.end_frame();

    const Pixels expected = pattern(3);
    auto texture = make_capture_texture(device, expected, "rhi-readback-timeout");
    auto staging = device.create_buffer(nullptr, kCaptureBytes, rhi::BufferUsage::Staging);
    REQUIRE(texture != nullptr);
    REQUIRE(staging != nullptr);

    rhi::ReadbackTicket ticket;
    REQUIRE(device.begin_frame());
    REQUIRE(device.capture_texture(*texture, *staging, 0, &ticket));
    prepare_present(device);
    device.end_frame();

    // At this point frame 0's transfers are still queued ahead of the capture. A zero-budget wait
    // must return promptly with Timeout (Ok is only possible if the device already retired both
    // frames, which the heavy workload makes practically impossible).
    const rhi::ReadbackStatus immediate = device.wait_readback(ticket, 0);
    std::printf("    zero-budget wait: %s\n", rhi::readback_status_name(immediate));
    CHECK((immediate == rhi::ReadbackStatus::Timeout || immediate == rhi::ReadbackStatus::Ok));
    if (immediate == rhi::ReadbackStatus::Timeout) {
        // The zero-budget wait may have timed out just before the fence signalled, so a
        // poll immediately afterwards is either Pending or already Ok. Both are valid;
        // the timeout contract only requires the ticket to stay usable.
        const rhi::ReadbackStatus polled = device.readback_status(ticket);
        CHECK((polled == rhi::ReadbackStatus::Pending || polled == rhi::ReadbackStatus::Ok));
        const rhi::ReadbackStatus recovered =
            polled == rhi::ReadbackStatus::Ok
                ? rhi::ReadbackStatus::Ok
                : device.wait_readback(ticket, rhi::kReadbackMaxTimeoutNs);
        std::printf("    bounded recovery wait: %s\n", rhi::readback_status_name(recovered));
        CHECK(recovered == rhi::ReadbackStatus::Ok);
    } else {
        CHECK(device.readback_status(ticket) == rhi::ReadbackStatus::Ok);
    }

    Pixels actual{};
    REQUIRE(device.read_buffer(*staging, ticket, actual.data(), sizeof(actual)));
    check_pixels(actual, expected, "timeout recovery");

    // Clamping is part of the contract: passing a value above the cap still waits only for the
    // (already retired) frame and returns immediately.
    CHECK(device.wait_readback(ticket, rhi::kReadbackMaxTimeoutNs * 4u) == rhi::ReadbackStatus::Ok);
}

// Malformed tickets are rejected without touching Vulkan or mapping memory.
TEST_CASE(rhi_readback_rejects_invalid_tickets) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_readback_rejects_invalid_tickets");
        return;
    }
    rhi::Device& device = gpu.device();
    const Pixels expected = pattern(4);
    auto texture = make_capture_texture(device, expected, "rhi-readback-invalid");
    auto staging = device.create_buffer(nullptr, kCaptureBytes, rhi::BufferUsage::Staging);
    REQUIRE(texture != nullptr);
    REQUIRE(staging != nullptr);

    rhi::ReadbackTicket empty;
    CHECK(device.readback_status(empty) == rhi::ReadbackStatus::InvalidTicket);
    CHECK(device.wait_readback(empty, 0) == rhi::ReadbackStatus::InvalidTicket);

    rhi::ReadbackTicket ticket;
    REQUIRE(device.begin_frame());
    REQUIRE(device.capture_texture(*texture, *staging, 0, &ticket));
    prepare_present(device);
    device.end_frame();
    REQUIRE(device.wait_readback(ticket, rhi::kReadbackMaxTimeoutNs) == rhi::ReadbackStatus::Ok);

    // A ticket from another device (or a destroyed/recreated one) must not resolve against this
    // device's fences.
    rhi::ReadbackTicket foreign = ticket;
    foreign.device_token += 1;
    CHECK(device.readback_status(foreign) == rhi::ReadbackStatus::InvalidTicket);
    CHECK(device.wait_readback(foreign, 0) == rhi::ReadbackStatus::InvalidTicket);

    rhi::ReadbackTicket wrong_ring = ticket;
    wrong_ring.slot_count = ticket.slot_count + 1;
    CHECK(device.wait_readback(wrong_ring, 0) == rhi::ReadbackStatus::InvalidTicket);

    rhi::ReadbackTicket wrong_slot = ticket;
    wrong_slot.slot = (ticket.slot + 1) % ticket.slot_count;
    CHECK(device.wait_readback(wrong_slot, 0) == rhi::ReadbackStatus::InvalidTicket);

    Pixels actual{};
    REQUIRE(device.read_buffer(*staging, ticket, actual.data(), sizeof(actual)));
    check_pixels(actual, expected, "valid after rejects");
}
