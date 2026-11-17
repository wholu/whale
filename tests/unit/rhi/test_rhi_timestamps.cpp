#include "whale/rhi/Device.h"
#include "gpu_test_context.h"
#include "test_framework.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>

using namespace whale;

TEST_CASE(rhi_query_pool_outlives_device) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_query_pool_outlives_device");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.timestamps_enabled()) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_query_pool_outlives_device: device has no timestamp support\n");
        return;
    }

    auto pool = device.create_query_pool(2);
    REQUIRE(pool != nullptr);
    CHECK(pool->count() == 2);

    // Destroying the Device detaches the pool's native handles. The pool object itself may still
    // be alive when its unique_ptr goes out of scope; its destructor must not touch freed state.
    device.destroy();
    CHECK(pool->count() == 2);
    pool.reset();
    CHECK(pool == nullptr);
}

TEST_CASE(rhi_timestamps_non_decreasing_and_non_blocking) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_timestamps_non_decreasing_and_non_blocking");
        return;
    }
    rhi::Device& device = gpu.device();
    const rhi::DeviceCapabilities capabilities = device.capabilities();
    CHECK(capabilities.timestamps == device.timestamps_enabled());

    if (!device.timestamps_enabled()) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_timestamps_non_decreasing: device has no timestamp support\n");
        return;
    }
    CHECK(device.timestamp_period_ns() > 0.0f);
    CHECK(device.create_query_pool(0) == nullptr);

    // Two timestamps per frame need two indices *per frame slot*: the device slices the pool across the
    // frames in flight, so a pool of exactly count()==2 hands out one index per slot and silently drops
    // the second timestamp (that is what made this test report `end=0`).
    constexpr u32 kTimestampsPerFrame = 2;
    constexpr u32 kSlotsUpperBound = 4;
    auto pool = device.create_query_pool(kTimestampsPerFrame * kSlotsUpperBound);
    REQUIRE(pool != nullptr);
    CHECK(pool->count() == kTimestampsPerFrame * kSlotsUpperBound);
    REQUIRE(pool->slot_capacity() >= kTimestampsPerFrame);

    for (u32 frame = 0; frame < 6; ++frame) {
        if (!device.begin_frame()) {
            continue;
        }
        rhi::CommandList& commands = device.command_list();
        commands.write_timestamp(*pool, 0);
        // The acquired image must end the frame in Present, even when the test does not draw.
        commands.transition(device.backbuffer(), rhi::TextureLayout::Present);
        commands.write_timestamp(*pool, 1);
        device.end_frame();
    }
    device.wait_idle();

    // begin_frame() retires the slot fence and publishes the copied results without a GPU wait.
    std::array<u64, kTimestampsPerFrame * kSlotsUpperBound> timestamps{};
    bool have_results = false;
    if (device.begin_frame()) {
        have_results = device.query_pool_results(*pool, timestamps);
        CHECK(device.query_pool_result_frame(*pool) != std::numeric_limits<u64>::max());
        device.command_list().transition(device.backbuffer(), rhi::TextureLayout::Present);
        device.end_frame();
    }
    device.wait_idle();

    REQUIRE(have_results);
    std::printf("    timestamps: begin=%llu end=%llu period=%.3f ns\n",
                static_cast<unsigned long long>(timestamps[0]),
                static_cast<unsigned long long>(timestamps[1]),
                static_cast<double>(device.timestamp_period_ns()));
    CHECK(timestamps[1] >= timestamps[0]);
}
