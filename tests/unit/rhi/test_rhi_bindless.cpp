#include "whale/renderer/BindlessTextures.h"
#include "whale/rhi/Device.h"
#include "gpu_test_context.h"
#include "test_framework.h"

#include <array>
#include <cstddef>
#include <memory>
#include <vector>

using namespace whale;

namespace {

std::unique_ptr<rhi::Texture> make_solid(rhi::Device& device, std::array<u8, 4> rgba) {
    rhi::TextureDesc desc;
    desc.width = 1;
    desc.height = 1;
    desc.format = rhi::TextureFormat::Rgba8Unorm;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.name = "bindless-test-solid";
    auto texture = device.create_texture(desc);
    if (!texture || !device.upload_texture(*texture, rgba.data(), rgba.size())) {
        return nullptr;
    }
    return texture;
}

std::array<f32, 4> sample_slot(rhi::Device& device, rhi::Pipeline& pipeline,
                               rhi::DescriptorSet& array_set, rhi::DescriptorSet& output_set,
                               rhi::Buffer& output, u32 index, u32 capacity) {
    const std::array<u32, 2> push = {index, capacity};
    (void)device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(pipeline);
        commands.bind_compute_descriptor_set(0, array_set);
        commands.bind_compute_descriptor_set(1, output_set);
        commands.push_compute_constants(push.data(), static_cast<u32>(sizeof(push)));
        commands.dispatch(1, 1, 1);
        commands.buffer_barrier(output, rhi::BufferAccess::ShaderWrite, rhi::BufferAccess::HostRead);
    });

    std::array<f32, 4> color{};
    (void)output.read(color.data(), sizeof(color));
    return color;
}

void expect_rgba(const std::array<f32, 4>& actual, f32 red, f32 green, f32 blue) {
    CHECK(actual[0] > red - 0.02f && actual[0] < red + 0.02f);
    CHECK(actual[1] > green - 0.02f && actual[1] < green + 0.02f);
    CHECK(actual[2] > blue - 0.02f && actual[2] < blue + 0.02f);
    CHECK(actual[3] > 0.98f);
}

} // namespace

TEST_CASE(bindless_capability_gate_and_layout) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("bindless_capability_gate_and_layout");
        return;
    }
    rhi::Device& device = gpu.device();
    const rhi::DeviceCapabilities capabilities = device.capabilities();

    constexpr u32 kCapacity = 8;
    const rhi::DescriptorBinding array_binding{0, rhi::DescriptorType::CombinedImageSampler,
                                               rhi::ShaderStage::Compute, kCapacity, true, true};
    auto array_layout = device.create_descriptor_set_layout(
        std::span<const rhi::DescriptorBinding>(&array_binding, 1));

    if (!renderer::bindless_textures_supported(capabilities)) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_capability_gate_and_layout: descriptor_indexing unavailable\n");
        CHECK(array_layout == nullptr);
        return;
    }
    CHECK(capabilities.descriptor_indexing);
    CHECK(capabilities.descriptor_indexing_nonuniform);
    CHECK(capabilities.descriptor_indexing_partially_bound);
    CHECK(capabilities.descriptor_indexing_update_after_bind);
    CHECK(capabilities.max_bindless_textures >= kCapacity);
    REQUIRE(array_layout != nullptr);

    // A capacity beyond the device limit must fail cleanly instead of creating a broken layout.
    const rhi::DescriptorBinding oversized{0, rhi::DescriptorType::CombinedImageSampler,
                                           rhi::ShaderStage::Compute,
                                           capabilities.max_bindless_textures + 1, true, true};
    auto oversized_layout = device.create_descriptor_set_layout(
        std::span<const rhi::DescriptorBinding>(&oversized, 1));
    CHECK(oversized_layout == nullptr);

    // Array bindings without the feature gate would be rejected on unsupported devices; on this
    // device the feature is present, so the set must allocate from the update-after-bind pool.
    auto array_set = device.create_descriptor_set(*array_layout);
    REQUIRE(array_set != nullptr);
}

TEST_CASE(bindless_pool_grows_for_larger_layout) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("bindless_pool_grows_for_larger_layout");
        return;
    }
    rhi::Device& device = gpu.device();
    const rhi::DeviceCapabilities capabilities = device.capabilities();
    if (!renderer::bindless_textures_supported(capabilities)) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_pool_grows_for_larger_layout: descriptor_indexing unavailable\n");
        return;
    }

    // The first layout sizes the pool. A later layout that needs more descriptors per set than
    // the first pool provides must grow into a new pool instead of failing allocation.
    constexpr u32 kSmall = 1;
    constexpr u32 kLarge = 16;
    if (capabilities.max_bindless_textures < kLarge) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_pool_grows_for_larger_layout: bindless limit is %u\n",
                    capabilities.max_bindless_textures);
        return;
    }

    const rhi::DescriptorBinding small_binding{0, rhi::DescriptorType::CombinedImageSampler,
                                               rhi::ShaderStage::Compute, kSmall, true, true};
    auto small_layout = device.create_descriptor_set_layout(
        std::span<const rhi::DescriptorBinding>(&small_binding, 1));
    REQUIRE(small_layout != nullptr);
    auto small_set = device.create_descriptor_set(*small_layout);
    REQUIRE(small_set != nullptr);

    const rhi::DescriptorBinding large_binding{0, rhi::DescriptorType::CombinedImageSampler,
                                               rhi::ShaderStage::Compute, kLarge, true, true};
    auto large_layout = device.create_descriptor_set_layout(
        std::span<const rhi::DescriptorBinding>(&large_binding, 1));
    REQUIRE(large_layout != nullptr);
    auto large_set = device.create_descriptor_set(*large_layout);
    REQUIRE(large_set != nullptr);

    // The older set is still backed by the first pool, which must remain alive.
    auto texture = make_solid(device, {0, 255, 0, 255});
    REQUIRE(texture != nullptr);
    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = false;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    auto sampler = device.create_sampler(sampler_desc);
    REQUIRE(sampler != nullptr);
    const rhi::SampledImageBinding entry{texture.get(), sampler.get()};
    small_set->write_combined_image_sampler_array(
        0, 0, std::span<const rhi::SampledImageBinding>(&entry, 1));
}

TEST_CASE(bindless_pools_retire_and_reuse) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("bindless_pools_retire_and_reuse");
        return;
    }
    rhi::Device& device = gpu.device();
    const rhi::DeviceCapabilities capabilities = device.capabilities();
    if (!renderer::bindless_textures_supported(capabilities)) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_pools_retire_and_reuse: descriptor_indexing unavailable\n");
        return;
    }
    if (capabilities.max_bindless_textures < 8) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_pools_retire_and_reuse: bindless limit is %u\n",
                    capabilities.max_bindless_textures);
        return;
    }

    const auto run_frame = [&]() -> bool {
        if (!device.begin_frame()) {
            return false;
        }
        // Present requires the acquired image to be in PRESENT_SRC_KHR.
        device.command_list().transition(device.backbuffer(), rhi::TextureLayout::Present);
        device.end_frame();
        return true;
    };
    const auto make_layout = [&](u32 capacity) {
        const rhi::DescriptorBinding binding{0, rhi::DescriptorType::CombinedImageSampler,
                                             rhi::ShaderStage::Compute, capacity, true, true};
        return device.create_descriptor_set_layout(
            std::span<const rhi::DescriptorBinding>(&binding, 1));
    };

    const rhi::BindlessPoolStats initial = device.bindless_pool_stats();
    CHECK(initial.live_sets == 0);

    // Four layout generations of increasing size. Each set is released immediately; the pools
    // are retired when a larger layout supersedes them and become reclaimable after a frame.
    for (const u32 capacity : {1u, 2u, 4u, 8u}) {
        auto layout = make_layout(capacity);
        REQUIRE(layout != nullptr);
        auto set = device.create_descriptor_set(*layout);
        REQUIRE(set != nullptr);
        set.reset();
    }
    CHECK(device.bindless_pool_stats().live_sets == 0);

    // Two submissions plus wait_idle retire the growth frames, which is what makes the
    // superseded pools eligible for reuse.
    REQUIRE(run_frame());
    REQUIRE(run_frame());
    device.wait_idle();
    const rhi::BindlessPoolStats grown = device.bindless_pool_stats();
    CHECK(grown.pools_created >= initial.pools_created + 4);
    CHECK(grown.live_pools <= 8);
    CHECK(grown.live_sets == 0);

    // The small layout family must reuse an idle pool instead of creating another one.
    for (u32 iteration = 0; iteration < 4; ++iteration) {
        auto layout = make_layout(1);
        REQUIRE(layout != nullptr);
        auto set = device.create_descriptor_set(*layout);
        REQUIRE(set != nullptr);
        set.reset();
    }
    const rhi::BindlessPoolStats reused = device.bindless_pool_stats();
    CHECK(reused.pools_reused >= 1);
    CHECK(reused.pools_created == grown.pools_created);
    CHECK(reused.live_sets == 0);
    CHECK(reused.live_pools <= 8);

    // Repeated teardown and layout recreation must not grow the pool set or leak live sets.
    for (u32 iteration = 0; iteration < 16; ++iteration) {
        auto layout = make_layout(1);
        REQUIRE(layout != nullptr);
        auto set = device.create_descriptor_set(*layout);
        REQUIRE(set != nullptr);
        set.reset();
        if ((iteration % 4u) == 3u) {
            REQUIRE(run_frame());
        }
    }
    device.wait_idle();
    const rhi::BindlessPoolStats stable = device.bindless_pool_stats();
    CHECK(stable.pools_created == reused.pools_created);
    CHECK(stable.live_sets == 0);
    CHECK(stable.live_pools <= 8);
    std::printf("    bindless pools: created=%llu reused=%llu destroyed=%llu live=%u\n",
                static_cast<unsigned long long>(stable.pools_created),
                static_cast<unsigned long long>(stable.pools_reused),
                static_cast<unsigned long long>(stable.pools_destroyed), stable.live_pools);
}

TEST_CASE(bindless_pool_spans_multiple_pools_for_one_layout) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("bindless_pool_spans_multiple_pools_for_one_layout");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!renderer::bindless_textures_supported(device.capabilities())) {
        std::printf(
            "    SKIP bindless_pool_spans_multiple_pools_for_one_layout: descriptor_indexing "
            "unavailable\n");
        return;
    }
    if (device.capabilities().max_bindless_textures < 8) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_pool_spans_multiple_pools_for_one_layout: bindless limit "
                    "is %u\n",
                    device.capabilities().max_bindless_textures);
        return;
    }

    constexpr u32 kCapacity = 8;
    constexpr u32 kSets = 9; // One more than kBindlessPoolSets.
    const rhi::DescriptorBinding binding{0, rhi::DescriptorType::CombinedImageSampler,
                                         rhi::ShaderStage::Compute, kCapacity, true, true};
    auto layout = device.create_descriptor_set_layout(
        std::span<const rhi::DescriptorBinding>(&binding, 1));
    REQUIRE(layout != nullptr);

    // The first pool holds eight sets. The ninth must transparently acquire a second pool;
    // before the fix it handed vkAllocateDescriptorSets the full pool and returned null.
    std::vector<std::unique_ptr<rhi::DescriptorSet>> sets;
    for (u32 index = 0; index < kSets; ++index) {
        auto set = device.create_descriptor_set(*layout);
        REQUIRE(set != nullptr);
        sets.push_back(std::move(set));
    }
    const rhi::BindlessPoolStats stats = device.bindless_pool_stats();
    CHECK(stats.live_sets == kSets);
    CHECK(stats.live_pools >= 2);

    // The oldest (first pool) and newest (second pool) sets must both remain writable.
    auto texture = make_solid(device, {0, 255, 0, 255});
    REQUIRE(texture != nullptr);
    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = false;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    auto sampler = device.create_sampler(sampler_desc);
    REQUIRE(sampler != nullptr);
    const rhi::SampledImageBinding entry{texture.get(), sampler.get()};
    const std::span<const rhi::SampledImageBinding> entries(&entry, 1);
    sets.front()->write_combined_image_sampler_array(0, 0, entries);
    sets.back()->write_combined_image_sampler_array(0, 0, entries);

    sets.clear();
    CHECK(device.bindless_pool_stats().live_sets == 0);
}

TEST_CASE(bindless_texture_array_gpu_sampling) {

    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("bindless_texture_array_gpu_sampling");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!renderer::bindless_textures_supported(device.capabilities())) {
        test::count_gpu_skip();
        std::printf("    SKIP bindless_texture_array_gpu_sampling: descriptor_indexing unavailable\n");
        return;
    }

    constexpr u32 kCapacity = 8;
    auto red = make_solid(device, {255, 0, 0, 255});
    auto green = make_solid(device, {0, 255, 0, 255});
    auto blue = make_solid(device, {0, 0, 255, 255});
    REQUIRE(red != nullptr);
    REQUIRE(green != nullptr);
    REQUIRE(blue != nullptr);

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = false;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    auto sampler = device.create_sampler(sampler_desc);
    REQUIRE(sampler != nullptr);

    const rhi::DescriptorBinding array_binding{0, rhi::DescriptorType::CombinedImageSampler,
                                               rhi::ShaderStage::Compute, kCapacity, true, true};
    auto array_layout = device.create_descriptor_set_layout(
        std::span<const rhi::DescriptorBinding>(&array_binding, 1));
    REQUIRE(array_layout != nullptr);
    auto array_set = device.create_descriptor_set(*array_layout);
    REQUIRE(array_set != nullptr);

    // Slot 0 is the reserved fallback; slots 1 and 2 are real materials. Slot 3 stays unwritten
    // to exercise the partially-bound contract (the shader never samples it).
    const rhi::SampledImageBinding entries[] = {
        {red.get(), sampler.get()},
        {green.get(), sampler.get()},
        {blue.get(), sampler.get()},
    };
    array_set->write_combined_image_sampler_array(
        0, 0, std::span<const rhi::SampledImageBinding>(entries, 3));
    // An out-of-range array write is rejected without touching the set.
    array_set->write_combined_image_sampler_array(
        0, kCapacity, std::span<const rhi::SampledImageBinding>(entries, 3));

    const rhi::DescriptorBinding output_binding{0, rhi::DescriptorType::StorageBuffer,
                                                rhi::ShaderStage::Compute};
    auto output_layout = device.create_descriptor_set_layout(
        std::span<const rhi::DescriptorBinding>(&output_binding, 1));
    REQUIRE(output_layout != nullptr);
    auto output_set = device.create_descriptor_set(*output_layout);
    REQUIRE(output_set != nullptr);
    auto output = device.create_buffer(nullptr, sizeof(std::array<f32, 4>),
                                       rhi::BufferUsage::StorageDynamic);
    REQUIRE(output != nullptr);
    output_set->write_storage_buffer(0, *output, sizeof(std::array<f32, 4>));

    const std::vector<u8> code = whale_gpu_test::read_test_spirv("bindless_sample.comp.spv");
    REQUIRE(!code.empty());

    const rhi::DescriptorSetLayout* layouts[] = {array_layout.get(), output_layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = sizeof(std::array<u32, 2>);
    pipeline_desc.name = "bindless-sample";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    expect_rgba(sample_slot(device, *pipeline, *array_set, *output_set, *output, 1, kCapacity), 0.0f,
                1.0f, 0.0f);
    expect_rgba(sample_slot(device, *pipeline, *array_set, *output_set, *output, 2, kCapacity), 0.0f,
                0.0f, 1.0f);
    // Invalid index: the shader clamps to the reserved fallback slot (red).
    expect_rgba(sample_slot(device, *pipeline, *array_set, *output_set, *output, 99, kCapacity),
                1.0f, 0.0f, 0.0f);
}
