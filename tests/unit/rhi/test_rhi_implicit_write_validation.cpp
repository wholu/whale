// Host-side implicit GPU write validation. CPU-only cases exercise the tracker's fence
// arithmetic, subresource isolation and killswitch directly; GPU cases use GpuContext and the
// r0_compute_increment.comp.spv pattern from test_rhi_async_compute.cpp and skip cleanly when no
// Vulkan device or async compute ring is available.
//


#include "whale/rhi/Device.h"
#include "whale/rhi/ImplicitWriteTracker.h"
#include "gpu_test_context.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace whale;

namespace {

using rhi::ImplicitWritePipe;
using rhi::ImplicitSubresource;
using rhi::ImplicitWriteTracker;

constexpr u32 kImageSize = 8;
constexpr u32 kElementCount = 64;
constexpr u64 kImageBytes = static_cast<u64>(kImageSize) * kImageSize * 4u;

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
    desc.name = "implicit-write-increment";
    resources.pipeline = device.create_compute_pipeline(desc);
    return resources;
}

void record_increment(rhi::CommandList& commands, const IncrementResources& resources, u32 addend) {
    commands.bind_compute_pipeline(*resources.pipeline);
    commands.bind_compute_descriptor_set(0, *resources.descriptors);
    commands.push_compute_constants(&addend, sizeof(addend));
    commands.dispatch(1);
}

void prepare_present(rhi::Device& device) {
    device.command_list().transition(device.backbuffer(), rhi::TextureLayout::Present);
}

std::unique_ptr<rhi::Texture> make_upload_texture(rhi::Device& device, rhi::TextureUsage extra = {}) {
    rhi::TextureDesc desc;
    desc.width = kImageSize;
    desc.height = kImageSize;
    desc.format = rhi::TextureFormat::Rgba8Unorm;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst | extra;
    desc.name = "implicit-write-image";
    return device.create_texture(desc);
}

// Returns a copy: ImplicitWriteTracker::entries() returns the snapshot by value, so returning a
// pointer into the range-for's temporary handed every caller a dangling pointer into freed heap
// (the tests only passed because that memory was still intact - undefined behavior that could
// crash or silently change under a different allocator or an ASan build).
std::optional<rhi::ImplicitWriteEntry> find_entry(const ImplicitWriteTracker& tracker,
                                                  u64 texture_id, u32 mip,
                                                  ImplicitWritePipe pipe) {
    for (const rhi::ImplicitWriteEntry& entry : tracker.entries()) {
        if (entry.texture_id == texture_id && entry.mip == mip && entry.pipe == pipe) {
            return entry;
        }
    }
    return std::nullopt;
}

bool has_label(const std::string& value, const char* needle) {
    return value.find(needle) != std::string::npos;
}

} // namespace

// (0) Pure fence arithmetic and await bookkeeping. No device needed.
TEST_CASE(rhi_implicit_write_fence_arithmetic) {
    ImplicitWriteTracker tracker;
    CHECK(!tracker.enabled());
    tracker.set_enabled(true);

    const u64 graphics_fence = tracker.fence(ImplicitWritePipe::Graphics);
    const u64 compute_fence = tracker.fence(ImplicitWritePipe::Compute);
    CHECK(graphics_fence == 1);
    CHECK(compute_fence == 2);
    CHECK(compute_fence > graphics_fence);
    CHECK(tracker.current_fence(ImplicitWritePipe::Graphics) == graphics_fence);
    CHECK(tracker.global_fence() == compute_fence);

    // A graphics write is ordered before a compute access that awaited the fence it used.
    tracker.record_implicit_write(11, ImplicitSubresource::mip_level(0), "graphics-clear",
                                  ImplicitWritePipe::Graphics);
    const u64 graphics_write_fence = tracker.current_fence(ImplicitWritePipe::Graphics);
    tracker.note_await(ImplicitWritePipe::Compute, ImplicitWritePipe::Graphics, graphics_write_fence);
    CHECK(tracker.awaited_fence(ImplicitWritePipe::Compute, ImplicitWritePipe::Graphics) ==
          graphics_write_fence);
    tracker.record_access(11, ImplicitSubresource::mip_level(0), "compute-bind",
                          ImplicitWritePipe::Compute);
    CHECK(tracker.diagnostic_count() == 0);

    tracker.note_compute_completed();
    CHECK(tracker.awaited_fence(ImplicitWritePipe::Upload, ImplicitWritePipe::Compute) >=
          tracker.current_fence(ImplicitWritePipe::Compute));
    CHECK(tracker.awaited_fence(ImplicitWritePipe::Compute, ImplicitWritePipe::Graphics) == 0);
}

// (3) Writing mip 0 must not flag an access to mip 1; a whole-resource transition covers both.
TEST_CASE(rhi_implicit_write_subresource_isolation) {
    ImplicitWriteTracker tracker;
    tracker.set_enabled(true);
    constexpr u64 texture_id = 0x1234'5678ull;

    tracker.record_implicit_write(texture_id, ImplicitSubresource::mip_level(0),
                                  "compute-dispatch:mip0", ImplicitWritePipe::Compute);
    tracker.record_access(texture_id, ImplicitSubresource::mip_level(1), "graphics-bind:mip1",
                          ImplicitWritePipe::Graphics);
    CHECK(tracker.diagnostic_count() == 0);

    // The whole-resource transition reaches the mip 0 write and reports exactly one violation.
    tracker.record_access(texture_id, ImplicitSubresource::whole(), "graphics-whole-transition",
                          ImplicitWritePipe::Graphics);
    REQUIRE(tracker.diagnostic_count() == 1);
    const rhi::ImplicitWriteDiagnostic& diagnostic = tracker.diagnostics().front();
    CHECK(diagnostic.texture_id == texture_id);
    CHECK(diagnostic.mip == 0);
    CHECK(diagnostic.write_pipe == ImplicitWritePipe::Compute);
    CHECK(diagnostic.access_pipe == ImplicitWritePipe::Graphics);
    CHECK(diagnostic.write_fence < diagnostic.access_fence);
    CHECK(has_label(diagnostic.write_label, "compute-dispatch:mip0"));
    CHECK(has_label(diagnostic.access_label, "graphics-whole-transition"));

    // Last-operation labels and fence points are retained per pipe and subresource.
    const auto write = find_entry(tracker, texture_id, 0, ImplicitWritePipe::Compute);
    REQUIRE(write.has_value());
    CHECK(write->has_write);
    CHECK(write->last_write_fence == diagnostic.write_fence);
    CHECK(write->write_label == "compute-dispatch:mip0");
    const auto access = find_entry(tracker, texture_id, 1, ImplicitWritePipe::Graphics);
    REQUIRE(access.has_value());
    CHECK(access->has_access);
    CHECK(access->access_label == "graphics-bind:mip1");

    // The latch is per (write, access) pair: repeating the transition emits nothing new.
    tracker.record_access(texture_id, ImplicitSubresource::whole(), "graphics-whole-transition",
                          ImplicitWritePipe::Graphics);
    CHECK(tracker.diagnostic_count() == 1);
    CHECK(tracker.total_diagnostic_count() == 1);

    // GPU idle clears the history, so the same pair can be reported again afterwards.
    tracker.reset_history();
    CHECK(tracker.diagnostic_count() == 0);
    CHECK(tracker.entry_count() == 0);
    CHECK(tracker.total_diagnostic_count() == 1);
    tracker.record_implicit_write(texture_id, ImplicitSubresource::mip_level(0), "compute-dispatch:mip0",
                                  ImplicitWritePipe::Compute);
    tracker.record_access(texture_id, ImplicitSubresource::whole(), "graphics-whole-transition",
                          ImplicitWritePipe::Graphics);
    CHECK(tracker.diagnostic_count() == 1);
    CHECK(tracker.total_diagnostic_count() == 2);
}

// (1) Compute writes texture A; an upload of A before compute_frame_completed() is unordered.
TEST_CASE(rhi_implicit_write_unordered_cross_pipe_upload) {
    whale_gpu_test::GpuContext gpu(true);
    if (!gpu.valid()) {
        gpu.skip("rhi_implicit_write_unordered_cross_pipe_upload");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.async_compute_support().enabled) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_implicit_write_unordered_cross_pipe_upload: no async ring\n");
        return;
    }
    IncrementResources increment = make_increment(device);
    REQUIRE(increment.pipeline != nullptr);
    auto texture = make_upload_texture(device);
    REQUIRE(texture != nullptr);
    const u64 texture_id = rhi::implicit_texture_id(*texture);

    REQUIRE(device.begin_frame());
    const u64 frame = device.frame_index();
    rhi::CommandList& compute = device.compute_command_list();
    record_increment(compute, increment, 1);
    REQUIRE(device.submit_compute());

    ImplicitWriteTracker& tracker = device.implicit_write_tracker();
    CHECK(tracker.enabled());
    tracker.reset_history();
    // The dispatch's texture write is recorded on the Compute pipe; CommandList::dispatch has no
    // texture argument, so the host-side tracker is fed this label by the caller (see report).
    tracker.record_implicit_write(texture_id, ImplicitSubresource::mip_level(0),
                                  "compute-dispatch:increment", ImplicitWritePipe::Compute);
    const u64 compute_fence = tracker.current_fence(ImplicitWritePipe::Compute);

    std::array<u8, static_cast<usize>(kImageBytes)> pixels{};
    pixels[0] = 42;
    REQUIRE(device.upload_texture(*texture, pixels.data(), pixels.size()));

    REQUIRE(tracker.diagnostic_count() == 1);
    const rhi::ImplicitWriteDiagnostic& diagnostic = tracker.diagnostics().front();
    CHECK(diagnostic.texture_id == texture_id);
    CHECK(diagnostic.write_pipe == ImplicitWritePipe::Compute);
    CHECK(diagnostic.access_pipe == ImplicitWritePipe::Upload);
    CHECK(diagnostic.write_fence == compute_fence);
    CHECK(diagnostic.access_fence > compute_fence);
    CHECK(has_label(diagnostic.write_label, "compute-dispatch"));
    CHECK(has_label(diagnostic.access_label, "upload_texture"));

    // The violation is latched: a second identical upload does not duplicate it.
    REQUIRE(device.upload_texture(*texture, pixels.data(), pixels.size()));
    CHECK(tracker.diagnostic_count() == 1);
    CHECK(tracker.total_diagnostic_count() == 1);

    (void)device.compute_frame_completed(frame);
    prepare_present(device);
    device.end_frame();
    device.wait_idle();
    CHECK(tracker.diagnostic_count() == 0);
    CHECK(tracker.total_diagnostic_count() == 1);
}

// (2) Awaiting the compute fence before the upload orders the write; idle clears history.
TEST_CASE(rhi_implicit_write_ordered_path_is_clean) {
    whale_gpu_test::GpuContext gpu(true);
    if (!gpu.valid()) {
        gpu.skip("rhi_implicit_write_ordered_path_is_clean");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.async_compute_support().enabled) {
        test::count_gpu_skip();
        std::printf("    SKIP rhi_implicit_write_ordered_path_is_clean: no async ring\n");
        return;
    }
    IncrementResources increment = make_increment(device);
    REQUIRE(increment.pipeline != nullptr);
    auto texture = make_upload_texture(device);
    REQUIRE(texture != nullptr);
    const u64 texture_id = rhi::implicit_texture_id(*texture);

    REQUIRE(device.begin_frame());
    const u64 frame = device.frame_index();
    record_increment(device.compute_command_list(), increment, 2);
    REQUIRE(device.submit_compute());

    ImplicitWriteTracker& tracker = device.implicit_write_tracker();
    tracker.reset_history();
    tracker.record_implicit_write(texture_id, ImplicitSubresource::mip_level(0),
                                  "compute-dispatch:increment", ImplicitWritePipe::Compute);
    const u64 compute_fence = tracker.current_fence(ImplicitWritePipe::Compute);

    (void)device.compute_frame_completed(frame);
    CHECK(tracker.awaited_fence(ImplicitWritePipe::Upload, ImplicitWritePipe::Compute) >= compute_fence);

    std::array<u8, static_cast<usize>(kImageBytes)> pixels{};
    REQUIRE(device.upload_texture(*texture, pixels.data(), pixels.size()));
    CHECK(tracker.diagnostic_count() == 0);
    CHECK(tracker.total_diagnostic_count() == 0);

    prepare_present(device);
    device.end_frame();
    device.wait_idle();
    CHECK(tracker.diagnostic_count() == 0);
    CHECK(tracker.entry_count() == 0);
}

// (4) FrameGraph's clear/copy/transition calls land on Graphics; same-pipe access is clean,
// while a compute write still in flight during a graph transition is reported.
TEST_CASE(rhi_implicit_write_framegraph_operations_on_graphics) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_implicit_write_framegraph_operations_on_graphics");
        return;
    }
    rhi::Device& device = gpu.device();
    auto texture = make_upload_texture(device, rhi::TextureUsage::TransferSrc);
    REQUIRE(texture != nullptr);
    const u64 texture_id = rhi::implicit_texture_id(*texture);
    ImplicitWriteTracker& tracker = device.implicit_write_tracker();
    tracker.reset_history();

    REQUIRE(device.begin_frame());
    rhi::CommandList& commands = device.command_list();
    commands.transition(*texture, rhi::TextureLayout::TransferDst);
    commands.clear_color(*texture, rhi::ClearColor{});

    const auto clear = find_entry(tracker, texture_id, 0, ImplicitWritePipe::Graphics);
    REQUIRE(clear.has_value());
    CHECK(clear->has_write);
    CHECK(has_label(clear->write_label, "CommandList::clear_color"));

    // Reading the same texture on the same pipe needs no cross-pipe ordering.
    commands.transition(*texture, rhi::TextureLayout::ShaderRead);
    CHECK(tracker.diagnostic_count() == 0);

    // A compute write that has not been awaited by graphics races the graph's whole-resource
    // transition. The submit_compute() half of the ordering is present (compute waited on the
    // previous graphics submission), which is why the write itself is clean here.
    tracker.note_await(ImplicitWritePipe::Compute, ImplicitWritePipe::Graphics,
                       tracker.current_fence(ImplicitWritePipe::Graphics));
    tracker.record_implicit_write(texture_id, ImplicitSubresource::whole(),
                                  "compute-dispatch:storage-image", ImplicitWritePipe::Compute);
    CHECK(tracker.diagnostic_count() == 0);
    {
        rhi::ImplicitWriteLabelScope scope(&commands, "FrameGraph:ClearPass");
        commands.transition(*texture, rhi::TextureLayout::TransferSrc);
    }
    REQUIRE(tracker.diagnostic_count() == 1);
    const rhi::ImplicitWriteDiagnostic& diagnostic = tracker.diagnostics().front();
    CHECK(diagnostic.write_pipe == ImplicitWritePipe::Compute);
    CHECK(diagnostic.access_pipe == ImplicitWritePipe::Graphics);
    CHECK(has_label(diagnostic.write_label, "compute-dispatch"));
    CHECK(has_label(diagnostic.access_label, "FrameGraph:ClearPass"));
    CHECK(has_label(diagnostic.access_label, "transition"));

    prepare_present(device);
    device.end_frame();
    device.wait_idle();
}

// (5) submit_immediate's upload-context ops are replayed on Graphics before the submission.
TEST_CASE(rhi_implicit_write_submit_immediate_replays_to_graphics) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_implicit_write_submit_immediate_replays_to_graphics");
        return;
    }
    rhi::Device& device = gpu.device();
    auto texture = make_upload_texture(device);
    REQUIRE(texture != nullptr);
    const u64 texture_id = rhi::implicit_texture_id(*texture);
    ImplicitWriteTracker& tracker = device.implicit_write_tracker();
    tracker.reset_history();

    tracker.record_implicit_write(texture_id, ImplicitSubresource::mip_level(0),
                                  "compute-dispatch:early", ImplicitWritePipe::Compute);
    const bool ok = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*texture, rhi::TextureLayout::TransferDst);
        commands.clear_color(*texture, rhi::ClearColor{});
    });
    REQUIRE(ok);

    // The replayed transition (now a Graphics access) reports the unawaited compute write, and
    // the replayed clear_color is retained as a Graphics-pipe write.
    REQUIRE(tracker.diagnostic_count() == 1);
    const rhi::ImplicitWriteDiagnostic& diagnostic = tracker.diagnostics().front();
    CHECK(diagnostic.write_pipe == ImplicitWritePipe::Compute);
    CHECK(diagnostic.access_pipe == ImplicitWritePipe::Graphics);
    CHECK(has_label(diagnostic.access_label, "CommandList::"));
    const auto replayed = find_entry(tracker, texture_id, 0, ImplicitWritePipe::Graphics);
    REQUIRE(replayed.has_value());
    CHECK(replayed->has_write);
    CHECK(has_label(replayed->write_label, "clear_color"));
    CHECK(replayed->last_write_fence > diagnostic.access_fence);

    // A later same-pipe access does not add a second diagnostic.
    tracker.record_access(texture_id, ImplicitSubresource::mip_level(0), "graphics-sampled-bind",
                          ImplicitWritePipe::Graphics);
    CHECK(tracker.diagnostic_count() == 1);
    device.wait_idle();
}

// (5, killswitch) Disabled tracker records nothing; a real upload still produces identical bytes.
TEST_CASE(rhi_implicit_write_killswitch_is_a_noop) {
    ImplicitWriteTracker standalone;
    CHECK(!standalone.enabled());
    standalone.record_implicit_write(7, ImplicitSubresource::mip_level(0), "compute-write",
                                     ImplicitWritePipe::Compute);
    standalone.record_access(7, ImplicitSubresource::whole(), "graphics-access",
                             ImplicitWritePipe::Graphics);
    standalone.note_await(ImplicitWritePipe::Compute, ImplicitWritePipe::Graphics, 100);
    standalone.note_compute_completed();
    standalone.begin_upload_capture();
    standalone.end_upload_capture_and_replay();
    standalone.reset_history();
    CHECK(standalone.global_fence() == 0);
    CHECK(standalone.current_fence(ImplicitWritePipe::Graphics) == 0);
    CHECK(standalone.awaited_fence(ImplicitWritePipe::Compute, ImplicitWritePipe::Graphics) == 0);
    CHECK(standalone.entry_count() == 0);
    CHECK(standalone.diagnostic_count() == 0);
    standalone.set_enabled(true);
    CHECK(standalone.fence(ImplicitWritePipe::Graphics) == 1);

    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("rhi_implicit_write_killswitch_is_a_noop");
        return;
    }
    rhi::Device& device = gpu.device();
    ImplicitWriteTracker& tracker = device.implicit_write_tracker();
    CHECK(tracker.enabled() == device.validation_enabled());
    tracker.reset_history();
    tracker.set_enabled(false);

    auto texture = make_upload_texture(device, rhi::TextureUsage::TransferSrc);
    REQUIRE(texture != nullptr);
    std::array<u8, static_cast<usize>(kImageBytes)> pixels{};
    for (usize index = 0; index < pixels.size(); ++index) {
        pixels[index] = static_cast<u8>(index * 7u);
    }
    REQUIRE(device.upload_texture(*texture, pixels.data(), pixels.size()));
    CHECK(tracker.diagnostic_count() == 0);
    CHECK(tracker.entry_count() == 0);
    CHECK(tracker.global_fence() == 0);

    auto staging = device.create_buffer(nullptr, kImageBytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);
    REQUIRE(device.begin_frame());
    REQUIRE(device.capture_texture(*texture, *staging));
    prepare_present(device);
    device.end_frame();
    device.wait_idle();
    std::array<u8, static_cast<usize>(kImageBytes)> readback{};
    REQUIRE(staging->read(readback.data(), kImageBytes));
    CHECK(readback == pixels);
    CHECK(tracker.diagnostic_count() == 0);
}

// (9) Same-pipe writes coalesce into one record, but the record must carry the NEWEST fence
// point: an observer that awaited an earlier write has not seen the later one.
//
// MEASURED (before): graphics wrote the texture at fence 1 and again at fence 2; the record kept
// fence 1, a compute pipe awaited fence 1, and the compute access reported nothing although the
// fence-2 write is unordered against it - 0 diagnostics where 1 is owed. The same staleness hit
// the per-subresource path. Coalescing is still one record with one diagnostic per access label,
// as the header documents; it now advances the fence point (and op) instead of pinning the first.
TEST_CASE(rhi_implicit_write_coalesced_write_keeps_the_newest_fence) {
    constexpr u64 texture_id = 0x7777'0001ull;

    // Whole-resource writes.
    {
        ImplicitWriteTracker tracker;
        tracker.set_enabled(true);

        tracker.record_implicit_write(texture_id, ImplicitSubresource::whole(), "upload:first",
                                      ImplicitWritePipe::Graphics);
        const u64 first_fence = tracker.current_fence(ImplicitWritePipe::Graphics);
        tracker.note_await(ImplicitWritePipe::Compute, ImplicitWritePipe::Graphics, first_fence);
        tracker.record_implicit_write(texture_id, ImplicitSubresource::whole(), "upload:second",
                                      ImplicitWritePipe::Graphics);
        REQUIRE(tracker.current_fence(ImplicitWritePipe::Graphics) > first_fence);

        tracker.record_access(texture_id, ImplicitSubresource::whole(), "compute:dispatch",
                              ImplicitWritePipe::Compute);
        REQUIRE(tracker.diagnostic_count() == 1);
        const rhi::ImplicitWriteDiagnostic& diagnostic = tracker.diagnostics().front();
        CHECK(diagnostic.write_fence > first_fence);
        CHECK(diagnostic.write_fence < diagnostic.access_fence);
        CHECK(has_label(diagnostic.write_label, "upload:second")); // the most specific label wins
        CHECK(tracker.total_diagnostic_count() == 1);

        // Repeating the same access does not emit a second diagnostic for the same record.
        tracker.record_access(texture_id, ImplicitSubresource::whole(), "compute:dispatch",
                              ImplicitWritePipe::Compute);
        CHECK(tracker.diagnostic_count() == 1);
    }

    // Per-subresource writes.
    {
        ImplicitWriteTracker tracker;
        tracker.set_enabled(true);

        tracker.record_implicit_write(texture_id, ImplicitSubresource::mip_level(0), "upload:first",
                                      ImplicitWritePipe::Graphics);
        const u64 first_fence = tracker.current_fence(ImplicitWritePipe::Graphics);
        tracker.note_await(ImplicitWritePipe::Compute, ImplicitWritePipe::Graphics, first_fence);
        tracker.record_implicit_write(texture_id, ImplicitSubresource::mip_level(0), "upload:second",
                                      ImplicitWritePipe::Graphics);
        REQUIRE(tracker.current_fence(ImplicitWritePipe::Graphics) > first_fence);

        tracker.record_access(texture_id, ImplicitSubresource::mip_level(0), "compute:dispatch",
                              ImplicitWritePipe::Compute);
        REQUIRE(tracker.diagnostic_count() == 1);
        CHECK(tracker.diagnostics().front().write_fence > first_fence);
        CHECK(tracker.total_diagnostic_count() == 1);
    }

    // Ordered access after the newest write stays clean, and a coalesced entry reports the
    // newest fence point, not the first.
    {
        ImplicitWriteTracker tracker;
        tracker.set_enabled(true);

        tracker.record_implicit_write(texture_id, ImplicitSubresource::mip_level(0), "upload:first",
                                      ImplicitWritePipe::Graphics);
        tracker.record_implicit_write(texture_id, ImplicitSubresource::mip_level(0), "upload:second",
                                      ImplicitWritePipe::Graphics);
        const u64 newest_fence = tracker.current_fence(ImplicitWritePipe::Graphics);
        tracker.note_await(ImplicitWritePipe::Compute, ImplicitWritePipe::Graphics, newest_fence);
        tracker.record_access(texture_id, ImplicitSubresource::mip_level(0), "compute:dispatch",
                              ImplicitWritePipe::Compute);
        CHECK(tracker.diagnostic_count() == 0);

        const auto entry = find_entry(tracker, texture_id, 0, ImplicitWritePipe::Graphics);
        REQUIRE(entry.has_value());
        CHECK(entry->has_write);
        CHECK(entry->last_write_fence == newest_fence);
        CHECK(entry->write_label == "upload:second");
    }
}

// (10) A readback of a texture another pipe wrote is a cross-pipe access and must be recorded.
//
// MEASURED (before): transition() records its access, copy_texture() records its source, and
// copy_buffer_to_texture() records its destination, but copy_texture_to_buffer() recorded nothing
// at all - the one texture-reading operation on the list with no hook. A compute pipe writes a
// texture, graphics copies it to a staging buffer for readback (the async-compute readback path,
// e.g. VirtualTexture::record_readback()), and the tracker reported 0 violations however the two
// submissions were ordered, so the readback race validated clean. AFTER: exactly one diagnostic,
// written by Compute and accessed by Graphics, carrying the copy's own label.
TEST_CASE(rhi_implicit_write_readback_records_its_access) {
    whale_gpu_test::GpuContext gpu(true);
    if (!gpu.valid()) {
        gpu.skip("rhi_implicit_write_readback_records_its_access");
        return;
    }
    rhi::Device& device = gpu.device();
    auto texture = make_upload_texture(device, rhi::TextureUsage::TransferSrc);
    REQUIRE(texture != nullptr);
    const u64 texture_id = rhi::implicit_texture_id(*texture);
    auto staging = device.create_buffer(nullptr, kImageBytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);

    REQUIRE(device.begin_frame());
    const u64 frame = device.frame_index();
    rhi::CommandList& commands = device.command_list();
    ImplicitWriteTracker& tracker = device.implicit_write_tracker();
    tracker.reset_history();

    // Put the texture in the readback layout first, so the only access on Graphics after the
    // compute write is the copy itself.
    commands.transition(*texture, rhi::TextureLayout::TransferSrc);
    REQUIRE(tracker.diagnostic_count() == 0);

    // A compute pipe writes the texture; Graphics has not awaited that submission.
    tracker.record_implicit_write(texture_id, ImplicitSubresource::mip_level(0),
                                  "compute-dispatch:increment", ImplicitWritePipe::Compute);
    const u64 compute_fence = tracker.current_fence(ImplicitWritePipe::Compute);
    REQUIRE(tracker.diagnostic_count() == 0);

    commands.copy_texture_to_buffer(*texture, *staging, 0, 0, 0);

    REQUIRE(tracker.diagnostic_count() == 1);
    const rhi::ImplicitWriteDiagnostic& diagnostic = tracker.diagnostics().front();
    CHECK(diagnostic.texture_id == texture_id);
    CHECK(diagnostic.mip == 0u);
    CHECK(diagnostic.layer == 0u);
    CHECK(diagnostic.write_pipe == ImplicitWritePipe::Compute);
    CHECK(diagnostic.access_pipe == ImplicitWritePipe::Graphics);
    CHECK(diagnostic.write_fence == compute_fence);
    CHECK(diagnostic.access_fence > compute_fence);
    CHECK(has_label(diagnostic.write_label, "compute-dispatch"));
    CHECK(has_label(diagnostic.access_label, "copy_texture_to_buffer"));

    // Repeating the readback does not duplicate the pair; recording it once per copy is enough.
    commands.copy_texture_to_buffer(*texture, *staging, 0, 0, 0);
    CHECK(tracker.diagnostic_count() == 1);

    prepare_present(device);
    device.end_frame();
    device.wait_idle();
    (void)frame;
}
