// GPU-side capacity tests for the local fog splat pass. The v1 path must keep its 16-record /
// 4608-tile-word storage byte-for-byte; the opt-in path must be able to upload all 256
// records and 33-word-per-tile lists without truncation. Readback parity on a small scene proves
// widening the buffers does not change the splat result.


#include "gpu_test_context.h"
#include "test_framework.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/LocalFogSplatPass.h"
#include "whale/renderer/LocalFogVolume.h"

#include <cstring>
#include <vector>

using namespace whale;
using namespace whale::renderer;
using namespace whale::renderer::local_fog;

namespace {

const Vec3 kOrigin{0.0f, 0.0f, 0.0f};
const Vec3 kDirection{0.0f, 0.0f, -1.0f};
const Vec3 kSunColor{1.0f, 0.8f, 0.6f};
const Vec3 kLightDirection{0.0f, 1.0f, 0.0f};
constexpr f32 kAmbient = 0.25f;
constexpr f32 kMaxDistance = 100.0f;
constexpr f32 kGlobalStart = 0.0f;

Volume make_volume(Vec3 center, f32 radius = 0.4f) {
    Volume volume;
    volume.center = center;
    volume.scale = radius;
    volume.radial_extinction = 1.0f;
    // Radial-only volumes have zero coverage under the reference's combined rule
    // (1-Tr)*(1-Th), so give the fixture a height mode as well.
    volume.height_extinction = 0.4f;
    volume.height_falloff = 0.1f;
    return volume;
}

ViewCamera make_camera() {
    ViewCamera camera;
    camera.position = kOrigin;
    camera.forward = kDirection;
    camera.right = Vec3(1.0f, 0.0f, 0.0f);
    camera.up = Vec3(0.0f, 1.0f, 0.0f);
    camera.near_plane = 0.1f;
    return camera;
}

// A tight cluster in front of the camera so all volumes land in one tile.
std::vector<Volume> make_volumes(usize count) {
    std::vector<Volume> volumes;
    volumes.reserve(count);
    for (usize i = 0; i < count; ++i) {
        const f32 x = static_cast<f32>(i % 16u) * 0.15f - 1.125f;
        const f32 y = static_cast<f32>(i / 16u % 16u) * 0.15f - 1.125f;
        const f32 z = -10.0f - static_cast<f32>(i / 256u);
        volumes.push_back(make_volume(Vec3(x, y, z), 0.2f));
    }
    return volumes;
}

std::vector<u8> load_splat_spirv() {
    return whale_gpu_test::read_test_spirv("lfv_splat_test.comp.spv");
}

// Runs one frame-graph splat pass and reads back the RGBA16F target. Returns an empty vector on
// device/setup failure so callers can REQUIRE around it without duplicating the frame plumbing.
std::vector<u16> render_and_capture(rhi::Device& device, LocalFogSplatPass& pass, const View& view) {
    FrameGraph graph(device);
    const TextureHandle target =
        pass.add_pass(graph, view, kOrigin, kDirection, kSunColor, kLightDirection, kAmbient,
                      kMaxDistance, kGlobalStart);
    if (target == FrameGraph::kInvalid) {
        return {};
    }
    graph.add_side_effect(target);
    graph.compile();
    if (!device.begin_frame()) {
        return {};
    }
    graph.set_backbuffer(device.backbuffer());
    graph.execute(device.command_list());
    device.end_frame();
    device.wait_idle();

    const u64 bytes = static_cast<u64>(device.width()) * device.height() * 8u;
    auto staging = device.create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
    if (staging == nullptr || !device.begin_frame()) {
        return {};
    }
    const bool captured = device.capture_texture(*graph.texture(target), *staging);
    device.end_frame();
    device.wait_idle();
    if (!captured) {
        return {};
    }
    std::vector<u16> pixels(static_cast<usize>(bytes) / sizeof(u16));
    if (!staging->read(pixels.data(), bytes)) {
        return {};
    }
    return pixels;
}

RayLighting make_lighting() {
    RayLighting lighting;
    lighting.sun_color = kSunColor;
    lighting.to_light = kLightDirection;
    lighting.ambient = kAmbient;
    return lighting;
}

} // namespace

TEST_CASE(gpu_local_fog_splat_default_allocates_v1_storage) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_local_fog_splat_default_allocates_v1_storage");
        return;
    }
    rhi::Device& device = gpu.device();
    const std::vector<u8> spirv = load_splat_spirv();
    REQUIRE(!spirv.empty());

    LocalFogSplatPass pass;
    REQUIRE(pass.create(device, spirv));
    CHECK(!pass.high_capacity());
    REQUIRE(pass.records_buffer() != nullptr);
    REQUIRE(pass.tiles_buffer() != nullptr);
    CHECK(pass.records_buffer()->size() == static_cast<u64>(kMaxVolumes) * sizeof(Record));
    CHECK(pass.tiles_buffer()->size() ==
          static_cast<u64>(TileListBuffer::kLegacyWordCount) * sizeof(u32));
    // The two original allocations, spelled out so a constant drift is caught immediately.
    CHECK(pass.records_buffer()->size() == 1792u);
    CHECK(pass.tiles_buffer()->size() == 18432u);
}

TEST_CASE(gpu_local_fog_splat_high_capacity_allocates_storage) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_local_fog_splat_high_capacity_allocates_storage");
        return;
    }
    rhi::Device& device = gpu.device();
    const std::vector<u8> spirv = load_splat_spirv();
    REQUIRE(!spirv.empty());

    LocalFogSplatPass pass;
    REQUIRE(pass.create(device, spirv, true));
    CHECK(pass.high_capacity());
    REQUIRE(pass.records_buffer() != nullptr);
    REQUIRE(pass.tiles_buffer() != nullptr);
    CHECK(pass.records_buffer()->size() == static_cast<u64>(kHighCapacityMaxVolumes) * sizeof(Record));
    CHECK(pass.tiles_buffer()->size() ==
          static_cast<u64>(TileListBuffer::kStorageWordCount) * sizeof(u32));
    CHECK(pass.records_buffer()->size() == 28672u);
    CHECK(pass.tiles_buffer()->size() == 67584u);
    CHECK(pass.records_buffer()->size() > static_cast<u64>(kMaxVolumes) * sizeof(Record));
    CHECK(pass.tiles_buffer()->size() >
          static_cast<u64>(TileListBuffer::kLegacyWordCount) * sizeof(u32));
}

TEST_CASE(gpu_local_fog_splat_high_capacity_uploads_256_records_without_truncation) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_local_fog_splat_high_capacity_uploads_256_records_without_truncation");
        return;
    }
    rhi::Device& device = gpu.device();
    const std::vector<u8> spirv = load_splat_spirv();
    REQUIRE(!spirv.empty());

    const std::vector<Volume> volumes = make_volumes(256u);
    View view;
    build_view(volumes.data(), volumes.size(), make_camera(), device.width(), device.height(), 64u,
               kHighCapacityMaxPerTile, kHighCapacity, view);
    REQUIRE(view.record_count == kHighCapacityMaxVolumes);
    REQUIRE(view.max_per_tile == kHighCapacityMaxPerTile);
    REQUIRE(view.tiles.size() < view.tiles.storage_size()); // v1 upload count would truncate

    LocalFogSplatPass high;
    REQUIRE(high.create(device, spirv, true));
    FrameGraph graph(device);
    const TextureHandle target =
        high.add_pass(graph, view, kOrigin, kDirection, kSunColor, kLightDirection, kAmbient,
                      kMaxDistance, kGlobalStart);
    REQUIRE(target != FrameGraph::kInvalid);

    // The storage buffers are host-visible, so readback immediately after add_pass (which does
    // the upload synchronously on the CPU) is race-free without a device wait.
    const usize record_bytes = static_cast<usize>(view.record_count) * sizeof(Record);
    std::vector<u8> uploaded_records(record_bytes);
    REQUIRE(high.records_buffer()->read(uploaded_records.data(), record_bytes));
    CHECK(std::memcmp(uploaded_records.data(), view.records.data(), record_bytes) == 0);

    const usize tile_bytes = view.tiles.storage_size() * sizeof(u32);
    std::vector<u8> uploaded_tiles(tile_bytes);
    REQUIRE(high.tiles_buffer()->read(uploaded_tiles.data(), tile_bytes));
    CHECK(std::memcmp(uploaded_tiles.data(), view.tiles.data(), tile_bytes) == 0);

    // The legacy-sized pass must refuse the same view rather than overflowing its 16-record /
    // 4608-word storage.
    LocalFogSplatPass legacy;
    REQUIRE(legacy.create(device, spirv));
    FrameGraph legacy_graph(device);
    CHECK(legacy.add_pass(legacy_graph, view, kOrigin, kDirection, kSunColor, kLightDirection,
                          kAmbient, kMaxDistance, kGlobalStart) == FrameGraph::kInvalid);
}

TEST_CASE(gpu_local_fog_splat_small_scene_renders_identically_in_both_capacities) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_local_fog_splat_small_scene_renders_identically_in_both_capacities");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
        test::report_skip("gpu_local_fog_splat_small_scene_renders_identically_in_both_capacities",
                          "compute or RGBA16F unsupported");
        return;
    }
    const std::vector<u8> spirv = load_splat_spirv();
    REQUIRE(!spirv.empty());

    // The splat shader uses one fixed ray for the whole tile, so keep radii large enough that the
    // -Z ray through the origin actually intersects the volumes.
    const std::vector<Volume> volumes = {
        make_volume(Vec3(-1.0f, 0.0f, -8.0f), 1.5f), make_volume(Vec3(-1.0f, 0.0f, -10.0f), 1.5f),
        make_volume(Vec3(-1.0f, 0.0f, -12.0f), 1.5f), make_volume(Vec3(1.0f, 0.0f, -8.0f), 1.5f),
        make_volume(Vec3(1.0f, 0.0f, -10.0f), 1.5f),  make_volume(Vec3(1.0f, 0.0f, -12.0f), 1.5f),
    };
    View view;
    build_view(volumes.data(), volumes.size(), make_camera(), device.width(), device.height(), 64u,
               kMaxVolumesPerTile, kLegacyCapacity, view);
    REQUIRE(view.record_count == 6u);
    REQUIRE(view.tiles_x == 1u);
    REQUIRE(view.tiles_y == 1u);

    const RayResult expected =
        splat_pixel(volumes.data(), view, kOrigin, kDirection, kMaxDistance, make_lighting(), kGlobalStart,
                    0u, 0u);
    REQUIRE(1.0f - expected.transmittance > 0.01f);

    LocalFogSplatPass legacy;
    REQUIRE(legacy.create(device, spirv));
    const std::vector<u16> legacy_pixels = render_and_capture(device, legacy, view);
    REQUIRE(!legacy_pixels.empty());

    LocalFogSplatPass high;
    REQUIRE(high.create(device, spirv, true));
    const std::vector<u16> high_pixels = render_and_capture(device, high, view);
    REQUIRE(!high_pixels.empty());
    REQUIRE(high_pixels.size() == legacy_pixels.size());

    // Same shader, same params, same tile-list prefix: widening the backing storage must not
    // change a single output bit.
    CHECK(std::memcmp(legacy_pixels.data(), high_pixels.data(),
                      legacy_pixels.size() * sizeof(u16)) == 0);
}
