#include "whale/core/Log.h"
#include "whale/golden/Image.h"
#include "whale/math/Frustum.h"
#include "whale/math/Mat4.h"
#include "whale/math/Math.h"
#include "whale/platform/Window.h"
#include "whale/renderer/Camera.h"
#include "whale/renderer/Foliage.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Landscape.h"
#include "whale/renderer/CloudShadow.h"
#include "whale/renderer/Shadow.h"
#include "whale/renderer/ember/Ember.h"
#include "whale/rhi/Device.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace whale;

constexpr u32 kFramesInFlight = 2;

struct Options {
    u32 frames = 3;
    u32 width = 1280;
    u32 height = 720;
    bool validation = kDebugBuild;
    std::string dump_frame;
    std::string page_dir;
    f32 spawn_density = 1.0f;
    bool foliage = true;
    bool water = true;
    bool shadows = true;
    bool particles = true;
    // Opt-in: build the mesh-SDF collision narrow band on the GPU instead of
    // authoring it on the CPU. Default off, so the shipped capture is unchanged.
    bool ember_sdf_gpu_build = false;
    std::optional<Vec3> camera;
    std::optional<Vec3> look;
};

Options parse_options(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        if (std::strcmp(argv[index], "--frames") == 0 && index + 1 < argc) {
            options.frames = static_cast<u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--width") == 0 && index + 1 < argc) {
            options.width = static_cast<u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--height") == 0 && index + 1 < argc) {
            options.height = static_cast<u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--dump-frame") == 0 && index + 1 < argc) {
            options.dump_frame = argv[++index];
        } else if (std::strcmp(argv[index], "--page-dir") == 0 && index + 1 < argc) {
            options.page_dir = argv[++index];
        } else if (std::strcmp(argv[index], "--density") == 0 && index + 1 < argc) {
            options.spawn_density = static_cast<f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(argv[index], "--no-foliage") == 0) {
            options.foliage = false;
        } else if (std::strcmp(argv[index], "--no-water") == 0) {
            options.water = false;
        } else if (std::strcmp(argv[index], "--no-shadows") == 0) {
            options.shadows = false;
        } else if (std::strcmp(argv[index], "--no-particles") == 0) {
            options.particles = false;
        } else if (std::strcmp(argv[index], "--ember-sdf-gpu-build") == 0) {
            // Production caller for the GPU narrow-band build: the pass builds the
            // mesh-SDF collision band on the device for the emitters that supply a
            // source mesh. Off by default so nothing changes without the flag.
            options.ember_sdf_gpu_build = true;
        } else if (std::strcmp(argv[index], "--camera") == 0 && index + 6 < argc) {
            options.camera = Vec3{static_cast<f32>(std::strtod(argv[++index], nullptr)),
                                  static_cast<f32>(std::strtod(argv[++index], nullptr)),
                                  static_cast<f32>(std::strtod(argv[++index], nullptr))};
            // --look shares the six-number window: x y z x y z.
            options.look = Vec3{static_cast<f32>(std::strtod(argv[++index], nullptr)),
                                static_cast<f32>(std::strtod(argv[++index], nullptr)),
                                static_cast<f32>(std::strtod(argv[++index], nullptr))};
        } else if (std::strcmp(argv[index], "--no-validation") == 0) {
            options.validation = false;
        } else if (std::strcmp(argv[index], "--validation") == 0) {
            options.validation = true;
        } else if (std::strcmp(argv[index], "--help") == 0) {
            std::printf("usage: whale_landscape [--frames N] [--width W] [--height H] "
                        "[--dump-frame out.png] [--page-dir dir] [--density 0..1] [--no-foliage] "
                        "[--no-water] [--camera x y z look-x look-y look-z] "
                        "[--validation|--no-validation] [--ember-sdf-gpu-build]\n");
        }
    }
    return options;
}

struct CameraUniforms {
    alignas(16) Mat4 view;
    alignas(16) Mat4 projection;
    alignas(16) Mat4 view_projection;
    alignas(16) Vec4 position_exposure;
};
static_assert(sizeof(CameraUniforms) == 208);

struct LightingUniforms {
    alignas(16) Vec4 direction;
    alignas(16) Vec4 color;
    alignas(16) Vec4 ambient;
    alignas(16) Vec4 time_params; // x = seconds since start (cloud march/wind), yzw reserved
};
static_assert(sizeof(LightingUniforms) == 64);

struct FoliagePushConstants {
    f32 time = 0.0f;
    f32 wind_scale = 1.0f;
    f32 padding0 = 0.0f;
    f32 padding1 = 0.0f;
};
static_assert(sizeof(FoliagePushConstants) == 16);

// Gerstner water surface (docs/water-waves.md). The wave table is uploaded once as
// packed vec4 words — two words per wave, exactly the layout the CPU mirror and the
// GPU parity test pin — and every frame resolves from (position, time, buffer) alone.
struct WaterPushConstants {
    f32 time = 0.0f;
    u32 vertex_waves = 0; // waves the vertex stage displaces with (wavelength >= grid cell)
    u32 detail_waves = 0; // sub-grid waves the fragment stage adds to the normal only
    f32 fade_end = 1400.0f;
};
static_assert(sizeof(WaterPushConstants) == 16);

// Sky pass camera basis. right/up/forward are the view matrix's world-space axes; the tan terms
// come from the vertical fov and the frame aspect, so the fragment rebuilds the per-pixel ray
// without any matrix inversion.
struct SkyPushConstants {
    Vec4 right;
    Vec4 up;
    Vec4 forward;
};
static_assert(sizeof(SkyPushConstants) == 48);

// Final composite: radial chromatic aberration + vignette strengths.
struct PostPushConstants {
    Vec4 aberration; // x = fringe strength in uv units at the frame edge
    Vec4 vignette;   // x intensity, y softness
};
static_assert(sizeof(PostPushConstants) == 32);

struct WaterVertex {
    Vec3 position; // y = the plane level; the vertex shader adds the wave WPO
    f32 depth;     // baked water-column depth (metres) driving the shore attenuation
    f32 padding;   // the RHI vertex formats come in 2/3/4-float sizes; depth rides a Float2
};
static_assert(sizeof(WaterVertex) == 20);

struct WaterWaveDef {
    Vec2 direction;
    f32 wavelength;
    f32 amplitude;
    f32 steepness;
    u32 band; // 0 low, 1 middle, 2 high
};

// Twelve waves ordered low -> middle -> high. The first eight keep their wavelength
// above the ~5.3 m grid cell (2 km / 384) so vertex displacement does not alias; the
// last four are sub-grid chop the vertex stage must ignore and the fragment stage
// adds to the normal per pixel, where there is no sampling grid to alias.
constexpr u32 kWaterVertexWaves = 8;
constexpr u32 kWaterDetailWaves = 4;
constexpr WaterWaveDef kWaterWaves[] = {
    {{1.0f, 0.0f}, 24.0f, 0.50f, 0.55f, 0},
    {{0.7f, 0.7f}, 18.0f, 0.36f, 0.50f, 0},
    {{-0.6f, 0.8f}, 14.0f, 0.24f, 0.45f, 0},
    {{0.9f, -0.44f}, 11.0f, 0.16f, 0.40f, 1},
    {{-0.8f, -0.6f}, 10.0f, 0.11f, 0.35f, 1},
    {{0.55f, 0.84f}, 9.5f, 0.08f, 0.30f, 2},
    {{-0.95f, 0.3f}, 9.0f, 0.06f, 0.25f, 2},
    {{0.3f, -0.95f}, 8.5f, 0.05f, 0.20f, 2},
    {{0.8f, 0.6f}, 2.6f, 0.045f, 0.15f, 2},
    {{-0.4f, 0.92f}, 2.1f, 0.035f, 0.15f, 2},
    {{0.95f, -0.3f}, 1.7f, 0.025f, 0.10f, 2},
    {{-0.2f, -0.98f}, 1.3f, 0.018f, 0.10f, 2},
};

// Packs the wave table into the buffer layout water.glsl reads (word w*2 = direction
// xy, wavelength, amplitude; word w*2+1 = steepness, band, 0, 0). Directions are
// normalised here so the shader's normalize() guard is a no-op.
std::vector<Vec4> pack_water_waves() {
    std::vector<Vec4> words;
    words.reserve(std::size(kWaterWaves) * 2u);
    for (const WaterWaveDef& wave : kWaterWaves) {
        const f32 length = std::sqrt(wave.direction.x * wave.direction.x +
                                     wave.direction.y * wave.direction.y);
        words.push_back(Vec4{wave.direction.x / length, wave.direction.y / length,
                             wave.wavelength, wave.amplitude});
        words.push_back(Vec4{wave.steepness, static_cast<f32>(wave.band), 0.0f, 0.0f});
    }
    return words;
}

// Builds the water grid over the landscape footprint. The level is the height
// percentile that floods the low valleys (a one-time setup read of the heightfield;
// the waves are fully GPU-resident per frame).
struct WaterSurface {
    std::vector<WaterVertex> vertices;
    std::vector<u32> indices;
    f32 level = 0.0f;
};

WaterSurface build_water_surface(const renderer::Landscape& landscape) {
    WaterSurface surface;
    const renderer::LandscapeDesc desc = landscape.desc();
    const Vec3 min_corner = desc.origin;
    const f32 extent_x = static_cast<f32>(desc.chunks_x) * desc.chunk_size;
    const f32 extent_z = static_cast<f32>(desc.chunks_z) * desc.chunk_size;

    // Level = the height 6% of a coarse heightfield sweep falls below, so the water
    // fills the low basins instead of flooding half the map.
    constexpr u32 kSweep = 96;
    std::vector<f32> heights;
    heights.reserve(kSweep * kSweep);
    for (u32 z = 0; z < kSweep; ++z) {
        for (u32 x = 0; x < kSweep; ++x) {
            heights.push_back(landscape.height_at(
                min_corner.x + (static_cast<f32>(x) + 0.5f) * extent_x / static_cast<f32>(kSweep),
                min_corner.z + (static_cast<f32>(z) + 0.5f) * extent_z / static_cast<f32>(kSweep)));
        }
    }
    std::sort(heights.begin(), heights.end());
    const usize level_index = heights.empty() ? 0u : static_cast<usize>(0.06f * static_cast<f32>(heights.size() - 1));
    surface.level = heights.empty() ? 0.0f : heights[level_index];

    // Grid: 384x384 quads. Each vertex bakes the column depth (level - terrain), which
    // the depth attenuation turns into the shoreline fade; land columns (depth <= 0)
    // attenuate to zero, so the surface vanishes on land without alpha geometry.
    constexpr u32 kGrid = 384;
    surface.vertices.reserve((kGrid + 1u) * (kGrid + 1u));
    surface.indices.reserve(static_cast<usize>(kGrid) * kGrid * 6u);
    const f32 step_x = extent_x / static_cast<f32>(kGrid);
    const f32 step_z = extent_z / static_cast<f32>(kGrid);
    for (u32 z = 0; z <= kGrid; ++z) {
        for (u32 x = 0; x <= kGrid; ++x) {
            const f32 world_x = min_corner.x + static_cast<f32>(x) * step_x;
            const f32 world_z = min_corner.z + static_cast<f32>(z) * step_z;
            const f32 column = surface.level - landscape.height_at(world_x, world_z);
            WaterVertex vertex;
            vertex.position = Vec3{world_x, surface.level, world_z};
            vertex.depth = std::max(column, 0.0f);
            surface.vertices.push_back(vertex);
        }
    }
    const u32 stride = kGrid + 1u;
    for (u32 z = 0; z < kGrid; ++z) {
        for (u32 x = 0; x < kGrid; ++x) {
            const u32 row = z * stride + x;
            surface.indices.insert(surface.indices.end(),
                                   {row, row + stride, row + 1u, row + 1u, row + stride,
                                    row + stride + 1u});
        }
    }
    return surface;
}

std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

u32 hash_u32(u32 value) {
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    value ^= value >> 16u;
    return value;
}

f32 hash_unit(u32 value) {
    return static_cast<f32>(value & 0x00ffffffu) / 16777216.0f;
}

// Procedural replacement for the four cooked layer textures. Each texture is mostly luminance
// detail; LandscapeLayer::color supplies the hue.
std::vector<u8> make_layer_texture(u32 layer, u32 size) {
    std::vector<u8> pixels(static_cast<usize>(size) * size * 4);
    for (u32 y = 0; y < size; ++y) {
        for (u32 x = 0; x < size; ++x) {
            const u32 h = hash_u32(x * 1973u + y * 9277u + layer * 26699u);
            const f32 n0 = hash_unit(h);
            const f32 n1 = hash_unit(hash_u32(h + 17u));
            const f32 wave =
                0.5f + 0.5f * std::sin(static_cast<f32>(x) * 0.31f + static_cast<f32>(y) * 0.47f + layer);
            f32 r = 0.72f + n0 * 0.28f;
            f32 g = 0.72f + n0 * 0.28f;
            f32 b = 0.72f + n0 * 0.28f;
            if (layer == 0) { // grass blades
                g = 0.70f + n1 * 0.30f;
                r = 0.55f + n0 * 0.30f;
                b = 0.42f + n1 * 0.20f;
            } else if (layer == 1) { // rock cracks
                const f32 crack = std::fabs(wave - 0.5f) < 0.06f ? 0.45f : 1.0f;
                r = g = b = (0.62f + n0 * 0.38f) * crack;
            } else if (layer == 2) { // dirt speckles
                r = 0.58f + n0 * 0.35f;
                g = 0.45f + n1 * 0.28f;
                b = 0.30f + n0 * 0.20f;
            } else { // snow
                r = 0.84f + n0 * 0.16f;
                g = 0.88f + n1 * 0.12f;
                b = 0.94f + n0 * 0.06f;
            }
            const usize offset = (static_cast<usize>(y) * size + x) * 4;
            pixels[offset + 0] = static_cast<u8>(clamp(r, 0.0f, 1.0f) * 255.0f + 0.5f);
            pixels[offset + 1] = static_cast<u8>(clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f);
            pixels[offset + 2] = static_cast<u8>(clamp(b, 0.0f, 1.0f) * 255.0f + 0.5f);
            pixels[offset + 3] = 255;
        }
    }
    return pixels;
}

bool is_bgra(rhi::TextureFormat format) {
    return format == rhi::TextureFormat::Bgra8Srgb || format == rhi::TextureFormat::Bgra8Unorm;
}

// Vulkan captures are bottom-up; convert to the canonical top-down RGBA8 image used by the
// golden writer, swapping BGRA to RGBA when the swapchain format requires it.
golden::Image capture_to_image(std::span<const u8> pixels, u32 width, u32 height, bool bgra) {
    golden::Image image;
    image.width = width;
    image.height = height;
    image.rgba.resize(static_cast<usize>(width) * height * 4);
    for (u32 row = 0; row < height; ++row) {
        // Staging reads already come back top-to-bottom.
        for (u32 x = 0; x < width; ++x) {
            const usize source = (static_cast<usize>(row) * width + x) * 4;
            const usize destination = (static_cast<usize>(row) * width + x) * 4;
            const u8* texel = pixels.data() + source;
            image.rgba[destination + 0] = bgra ? texel[2] : texel[0];
            image.rgba[destination + 1] = texel[1];
            image.rgba[destination + 2] = bgra ? texel[0] : texel[2];
            image.rgba[destination + 3] = 255;
        }
    }
    return image;
}

struct GpuTerrainChunk {
    std::unique_ptr<rhi::Buffer> vertices;
    std::unique_ptr<rhi::Buffer> indices;
    u32 index_count = 0;
    u32 triangle_count = 0;
};

bool upload_terrain_chunk(rhi::Device& device, const renderer::TerrainMesh& mesh, GpuTerrainChunk& out) {
    if (mesh.vertices.empty() || mesh.indices.empty()) {
        return false;
    }
    out.vertices =
        device.create_buffer(mesh.vertices.data(), mesh.vertices.size() * sizeof(renderer::TerrainVertex),
                             rhi::BufferUsage::Vertex);
    out.indices =
        device.create_buffer(mesh.indices.data(), mesh.indices.size() * sizeof(u32), rhi::BufferUsage::Index);
    out.index_count = static_cast<u32>(mesh.indices.size());
    out.triangle_count = mesh.triangle_count();
    return out.vertices != nullptr && out.indices != nullptr;
}

} // namespace

int main(int argc, char** argv) {
    using namespace whale;

    log_init("whale-landscape", LogLevel::Info);
    const Options options = parse_options(argc, argv);

    if (!platform::Window::initialize()) {
        WHALE_LOG_ERROR("app", "failed to initialize the platform layer");
        return 1;
    }

    platform::Window window;
    platform::WindowDesc window_desc;
    window_desc.title = "whale - landscape + foliage";
    window_desc.width = options.width;
    window_desc.height = options.height;
    if (!window.create(window_desc)) {
        WHALE_LOG_ERROR("app", "failed to create the window");
        platform::Window::shutdown();
        return 1;
    }

    rhi::Device device;
    rhi::DeviceDesc device_desc;
    device_desc.window_handle = window.native_handle();
    device_desc.width = window.width();
    device_desc.height = window.height();
    device_desc.enable_validation = options.validation;
    device_desc.application_name = "whale-landscape";
    if (!device.create(device_desc)) {
        WHALE_LOG_ERROR("app", "failed to create the Vulkan device");
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    // The sample exercises a world-scale 2 km terrain so the quadtree has to choose between
    // fine near pages and coarser far pages on the same frame.
    renderer::LandscapeDesc landscape_desc = renderer::default_landscape_desc();
    landscape_desc.chunks_x = 32;
    landscape_desc.chunks_z = 32;
    landscape_desc.origin = Vec3{-1024.0f, 0.0f, -1024.0f};
    renderer::Landscape landscape;
    if (!landscape.create(landscape_desc)) {
        WHALE_LOG_ERROR("app", "failed to create the landscape");
        return 1;
    }
    landscape.generate_demo(1337);

    // Optional asynchronous page provider. The demo pages are first written through the
    // deterministic file layout, then re-read through the provider so the capture exercises
    // the worker queue instead of the in-memory table.
    std::shared_ptr<terrain::FileSystemPageProvider> page_provider;
    if (!options.page_dir.empty()) {
        page_provider = std::make_shared<terrain::FileSystemPageProvider>(options.page_dir);
        std::string provider_error;
        if (!page_provider->initialize(&provider_error)) {
            WHALE_LOG_ERROR("app", "page provider: {}", provider_error);
            return 1;
        }
        u32 written = 0;
        bool write_failed = false;
        for (;;) {
            const u32 batch = landscape.heightfield().write_all_pages(*page_provider, 4096u,
                                                                      &write_failed);
            if (batch == 0u) {
                break;
            }
            written += batch;
        }
        // A zero batch means either a completed sweep or a failed write; compare against the
        // stored page count and the explicit failure flag so a partial save cannot silently
        // attach a provider that renders flat terrain.
        const u32 expected_pages = landscape.heightfield().stored_page_count();
        if (write_failed || written < expected_pages) {
            WHALE_LOG_ERROR("app",
                          "page save wrote {} of {} pages; refusing to attach a partial provider",
                          written, expected_pages);
            return 1;
        }
        terrain::PageStreamConfig stream_config;
        stream_config.worker_count = 2;
        stream_config.max_in_flight = 64;
        stream_config.max_request_budget = 96;
        stream_config.max_commit_budget = 16;
        if (!landscape.set_page_provider(page_provider, true, stream_config)) {
            WHALE_LOG_ERROR("app", "failed to attach the page provider");
            return 1;
        }
        WHALE_LOG_INFO("app", "page provider '{}': {} pages written, async stream {} workers",
                     options.page_dir, written, stream_config.worker_count);
    }

    renderer::FoliageSettings foliage_settings = renderer::default_foliage_settings();
    foliage_settings.density_scale = clamp(options.spawn_density, 0.0f, 1.0f);
    if (foliage_settings.density_scale < 1.0f) {
        foliage_settings.target_instances = 0;
    }
    renderer::FoliageField foliage;
    if (options.foliage && !foliage.create(landscape, foliage_settings)) {
        WHALE_LOG_WARN("app", "foliage scatter produced no instances");
    }

    // Quadtree page meshes are uploaded lazily. The CPU selection walks the page hierarchy
    // each frame; a node that survives selection reuses its cached GPU buffers. Every mesh is
    // built from the shared paged sampler, so collision and navigation heights match the
    // positions the GPU draws.
    using NodeKey = std::array<u32, 3>; // level, page_x, page_z
    std::map<NodeKey, GpuTerrainChunk> node_cache;
    std::vector<renderer::LandscapeNode> active_nodes;
    std::vector<GpuTerrainChunk*> frame_chunks;
    u32 active_terrain_triangles = 0;
    u32 total_terrain_triangles = 0;
    auto ensure_node_mesh = [&](const renderer::LandscapeNode& node) -> GpuTerrainChunk* {
        const NodeKey key{node.level, node.page_x, node.page_z};
        auto found = node_cache.find(key);
        if (found != node_cache.end()) {
            return &found->second;
        }
        const renderer::TerrainMesh mesh =
            landscape.build_page_mesh(node.level, node.page_x, node.page_z);
        GpuTerrainChunk chunk;
        if (!upload_terrain_chunk(device, mesh, chunk)) {
            WHALE_LOG_ERROR("app", "failed to upload terrain page {},{} level {}", node.page_x,
                          node.page_z, node.level);
            return nullptr;
        }
        total_terrain_triangles += chunk.triangle_count;
        auto [inserted, _] = node_cache.emplace(key, std::move(chunk));
        return &inserted->second;
    };

    // Foliage primitive and the static instance store. One storage buffer holds every instance;
    // a draw's firstInstance selects a contiguous cell range chosen by the CPU cull.
    renderer::FoliageMesh foliage_mesh = renderer::build_foliage_quad_mesh();
    auto foliage_vertices = device.create_buffer(
        foliage_mesh.vertices.data(), foliage_mesh.vertices.size() * sizeof(renderer::FoliageVertex),
        rhi::BufferUsage::Vertex);
    auto foliage_indices = device.create_buffer(
        foliage_mesh.indices.data(), foliage_mesh.indices.size() * sizeof(u32), rhi::BufferUsage::Index);
    std::unique_ptr<rhi::Buffer> foliage_instances;
    if (foliage.valid()) {
        foliage_instances = device.create_buffer(
            foliage.instances().data(), foliage.instances().size() * sizeof(renderer::FoliageInstance),
            rhi::BufferUsage::Storage);
    }
    if (!foliage_vertices || !foliage_indices) {
        WHALE_LOG_ERROR("app", "failed to upload the foliage primitive");
        return 1;
    }

    auto sampler = device.create_sampler({true, true});
    if (!sampler) {
        WHALE_LOG_ERROR("app", "failed to create the sampler");
        return 1;
    }

    // Shadow receiver set 3 layout: created before the scene pipelines, which reference it as
    // their third descriptor set (include/shadow.glsl contract — bindings 0-2 cascades, 4-5 the
    // cloud-shadow receiver in its disabled state: a 1x1 white map and a zeroed strength block).
    const rhi::DescriptorBinding shadow_receiver_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
    };
    auto shadow_receiver_layout = device.create_descriptor_set_layout(shadow_receiver_bindings);
    // The scene shaders use sets 0, 1 and 3 (shadow.glsl owns set 3); set 2 is an empty padding
    // layout so the pipeline-layout array stays dense up to the shadow set.
    auto scene_padding_layout = device.create_descriptor_set_layout({});
    auto scene_padding_set = device.create_descriptor_set(*scene_padding_layout);
    rhi::TextureDesc white_desc;
    white_desc.width = 1u;
    white_desc.height = 1u;
    white_desc.format = rhi::TextureFormat::Rgba8Unorm;
    white_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    white_desc.name = "landscape_white";
    auto white_texture = device.create_texture(white_desc);
    std::vector<u8> white_pixel = {255u, 255u, 255u, 255u};
    auto cloud_shadow_block =
        device.create_buffer(nullptr, sizeof(renderer::CloudShadowUniforms), rhi::BufferUsage::Uniform);
    if (!shadow_receiver_layout || !scene_padding_layout || !scene_padding_set || !white_texture ||
        !device.upload_texture(*white_texture, white_pixel.data(), white_pixel.size()) ||
        !cloud_shadow_block) {
        WHALE_LOG_ERROR("app", "failed to create the cloud-shadow disabled resources");
        return 1;
    }

    std::vector<std::unique_ptr<rhi::Texture>> layer_textures;
    for (u32 layer = 0; layer < renderer::kLandscapeLayerCount; ++layer) {
        const u32 texture_size = 128;
        const std::vector<u8> pixels = make_layer_texture(layer, texture_size);
        rhi::TextureDesc desc;
        desc.width = texture_size;
        desc.height = texture_size;
        desc.format = rhi::TextureFormat::Rgba8Srgb;
        desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        desc.name = "landscape-layer";
        auto texture = device.create_texture(desc);
        if (!texture || !device.upload_texture(*texture, pixels.data(), pixels.size())) {
            WHALE_LOG_ERROR("app", "failed to create landscape layer texture {}", layer);
            return 1;
        }
        layer_textures.push_back(std::move(texture));
    }

    const rhi::DescriptorBinding camera_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
    };
    const rhi::DescriptorBinding landscape_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    const rhi::DescriptorBinding foliage_bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex},
    };

    auto camera_layout = device.create_descriptor_set_layout(camera_bindings);
    auto landscape_layout = device.create_descriptor_set_layout(landscape_bindings);
    auto foliage_layout = device.create_descriptor_set_layout(foliage_bindings);
    if (!camera_layout || !landscape_layout || !foliage_layout) {
        WHALE_LOG_ERROR("app", "failed to create descriptor set layouts");
        return 1;
    }

    std::vector<std::unique_ptr<rhi::Buffer>> camera_uniforms;
    std::vector<std::unique_ptr<rhi::Buffer>> lighting_uniforms;
    std::vector<std::unique_ptr<rhi::DescriptorSet>> camera_sets;
    for (u32 frame = 0; frame < kFramesInFlight; ++frame) {
        camera_uniforms.push_back(
            device.create_buffer(nullptr, sizeof(CameraUniforms), rhi::BufferUsage::Uniform));
        lighting_uniforms.push_back(
            device.create_buffer(nullptr, sizeof(LightingUniforms), rhi::BufferUsage::Uniform));
        auto set = device.create_descriptor_set(*camera_layout);
        if (!camera_uniforms.back() || !lighting_uniforms.back() || !set) {
            WHALE_LOG_ERROR("app", "failed to create camera uniforms");
            return 1;
        }
        set->write_uniform_buffer(0, *camera_uniforms.back(), sizeof(CameraUniforms));
        set->write_uniform_buffer(1, *lighting_uniforms.back(), sizeof(LightingUniforms));
        camera_sets.push_back(std::move(set));
    }

    const renderer::LandscapeMaterialUniforms material_data =
        renderer::make_landscape_material(landscape.desc());
    auto landscape_uniforms = device.create_buffer(nullptr, sizeof(material_data), rhi::BufferUsage::Uniform);
    auto landscape_set = device.create_descriptor_set(*landscape_layout);
    if (!landscape_uniforms || !landscape_uniforms->write(&material_data, sizeof(material_data)) ||
        !landscape_set) {
        WHALE_LOG_ERROR("app", "failed to create the landscape material");
        return 1;
    }
    landscape_set->write_uniform_buffer(0, *landscape_uniforms, sizeof(material_data));
    for (u32 layer = 0; layer < renderer::kLandscapeLayerCount; ++layer) {
        landscape_set->write_combined_image_sampler(1 + layer, *layer_textures[layer], *sampler);
    }

    std::unique_ptr<rhi::DescriptorSet> foliage_set;
    if (foliage_instances) {
        foliage_set = device.create_descriptor_set(*foliage_layout);
        if (!foliage_set) {
            WHALE_LOG_ERROR("app", "failed to create the foliage descriptor set");
            return 1;
        }
        foliage_set->write_storage_buffer(0, *foliage_instances);
    }

    const std::filesystem::path shader_directory =
#if defined(WHALE_LANDSCAPE_SHADER_DIR)
        WHALE_LANDSCAPE_SHADER_DIR;
#else
        std::filesystem::path(argv[0]).parent_path() / "shaders";
#endif

    const auto load_pipeline = [&device, &shader_directory, &camera_layout, &scene_padding_layout,
                                &shadow_receiver_layout](const char* vertex_name, const char* fragment_name,
                                                const rhi::DescriptorSetLayout& material_layout,
                                                std::span<const rhi::VertexAttribute> attributes, u32 stride,
                                                bool depth_write, bool push_constants,
                                                std::unique_ptr<rhi::Pipeline>& out) -> bool {
        const std::vector<u8> vertex_code = read_binary_file(shader_directory / vertex_name);
        const std::vector<u8> fragment_code = read_binary_file(shader_directory / fragment_name);
        if (vertex_code.empty() || fragment_code.empty()) {
            WHALE_LOG_ERROR("app", "failed to read shader bytecode from {}", shader_directory.string());
            return false;
        }
        const rhi::DescriptorSetLayout* layouts[] = {camera_layout.get(), &material_layout,
                                                     scene_padding_layout.get(),
                                                     shadow_receiver_layout.get()};
        rhi::PipelineDesc desc;
        desc.vertex_spirv = std::span<const u8>(vertex_code.data(), vertex_code.size());
        desc.fragment_spirv = std::span<const u8>(fragment_code.data(), fragment_code.size());
        desc.attributes = attributes;
        desc.descriptor_layouts = layouts;
        desc.vertex_stride = stride;
        // The scene renders into the offscreen Rgba8 target; the composite pass writes the
        // swapchain-format backbuffer.
        desc.use_swapchain_format = false;
        desc.color_format = rhi::TextureFormat::Rgba16Float;
        desc.depth_test = true;
        desc.depth_write = depth_write;
        desc.cull_back_faces = false;
        desc.front_face_clockwise = true; // negative viewport height flips clip-space Y
        desc.push_constant_size = push_constants ? static_cast<u32>(sizeof(FoliagePushConstants)) : 0;
        out = device.create_pipeline(desc);
        return out != nullptr;
    };

    const rhi::VertexAttribute terrain_attributes[] = {
        {0, static_cast<u32>(offsetof(renderer::TerrainVertex, position)), rhi::VertexFormat::Float3},
        {1, static_cast<u32>(offsetof(renderer::TerrainVertex, normal)), rhi::VertexFormat::Float3},
        {2, static_cast<u32>(offsetof(renderer::TerrainVertex, uv)), rhi::VertexFormat::Float2},
        {3, static_cast<u32>(offsetof(renderer::TerrainVertex, splat)), rhi::VertexFormat::Float4},
    };
    const rhi::VertexAttribute foliage_attributes[] = {
        {0, static_cast<u32>(offsetof(renderer::FoliageVertex, position)), rhi::VertexFormat::Float3},
        {1, static_cast<u32>(offsetof(renderer::FoliageVertex, normal)), rhi::VertexFormat::Float3},
        {2, static_cast<u32>(offsetof(renderer::FoliageVertex, uv)), rhi::VertexFormat::Float2},
    };

    std::unique_ptr<rhi::Pipeline> terrain_pipeline;
    std::unique_ptr<rhi::Pipeline> foliage_pipeline;
    if (!load_pipeline("landscape.vert.spv", "landscape.frag.spv", *landscape_layout, terrain_attributes,
                       sizeof(renderer::TerrainVertex), true, false, terrain_pipeline) ||
        !load_pipeline("foliage.vert.spv", "foliage.frag.spv", *foliage_layout, foliage_attributes,
                       sizeof(renderer::FoliageVertex), true, true, foliage_pipeline)) {
        WHALE_LOG_ERROR("app", "failed to create pipelines");
        return 1;
    }

    // Gerstner water. Static grid + wave table uploaded once; the pipeline blends over
    // the terrain and fades out at the horizon. No depth attachment in this sample's
    // pass, so the surface draws last and the shore attenuation (baked column depth)
    // does the land/water masking.
    const bool water_enabled = options.water;
    std::vector<WaterVertex> water_vertices;
    std::vector<u32> water_indices;
    std::vector<Vec4> water_wave_words;
    std::unique_ptr<rhi::Buffer> water_vertex_buffer;
    std::unique_ptr<rhi::Buffer> water_index_buffer;
    std::unique_ptr<rhi::Buffer> water_wave_buffer;
    const rhi::DescriptorBinding water_bindings[] = {
        // The wave buffer is folded in the vertex stage (displacement) and again in the
        // fragment stage (sub-grid normal detail), so the descriptor must expose both.
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
    };
    auto water_layout = device.create_descriptor_set_layout(water_bindings);
    std::unique_ptr<rhi::DescriptorSet> water_set;
    std::unique_ptr<rhi::Pipeline> water_pipeline;
    f32 water_level = 0.0f;
    if (water_enabled) {
        const WaterSurface surface = build_water_surface(landscape);
        water_vertices = surface.vertices;
        water_indices = surface.indices;
        water_level = surface.level;
        water_wave_words = pack_water_waves();

        water_vertex_buffer = device.create_buffer(water_vertices.data(),
                                                   water_vertices.size() * sizeof(WaterVertex),
                                                   rhi::BufferUsage::Vertex);
        water_index_buffer = device.create_buffer(water_indices.data(),
                                                  water_indices.size() * sizeof(u32),
                                                  rhi::BufferUsage::Index);
        water_wave_buffer = device.create_buffer(water_wave_words.data(),
                                                 water_wave_words.size() * sizeof(Vec4),
                                                 rhi::BufferUsage::Storage);
        water_set = device.create_descriptor_set(*water_layout);
        if (!water_layout || !water_vertex_buffer || !water_index_buffer || !water_wave_buffer ||
            !water_set) {
            WHALE_LOG_ERROR("app", "failed to create the water resources");
            return 1;
        }
        water_set->write_storage_buffer(0, *water_wave_buffer);

        const std::vector<u8> water_vertex_code =
            read_binary_file(shader_directory / "water.vert.spv");
        const std::vector<u8> water_fragment_code =
            read_binary_file(shader_directory / "water.frag.spv");
        if (water_vertex_code.empty() || water_fragment_code.empty()) {
            WHALE_LOG_ERROR("app", "failed to read the water shader bytecode from {}",
                          shader_directory.string());
            return 1;
        }
        const rhi::VertexAttribute water_attributes[] = {
            {0, static_cast<u32>(offsetof(WaterVertex, position)), rhi::VertexFormat::Float3},
            {1, static_cast<u32>(offsetof(WaterVertex, depth)), rhi::VertexFormat::Float2},
        };
        const rhi::DescriptorSetLayout* water_layouts[] = {camera_layout.get(), water_layout.get(),
                                                           scene_padding_layout.get(),
                                                           shadow_receiver_layout.get()};
        rhi::PipelineDesc water_desc;
        water_desc.vertex_spirv = std::span<const u8>(water_vertex_code.data(), water_vertex_code.size());
        water_desc.fragment_spirv =
            std::span<const u8>(water_fragment_code.data(), water_fragment_code.size());
        water_desc.attributes = water_attributes;
        water_desc.descriptor_layouts = water_layouts;
        water_desc.use_swapchain_format = false;
        water_desc.color_format = rhi::TextureFormat::Rgba16Float;
        water_desc.vertex_stride = sizeof(WaterVertex);
        water_desc.depth_test = true;
        water_desc.depth_write = false;
        water_desc.alpha_blend = true;
        water_desc.cull_back_faces = false;
        water_desc.front_face_clockwise = true;
        water_desc.push_constant_size = sizeof(WaterPushConstants);
        water_pipeline = device.create_pipeline(water_desc);
        if (!water_pipeline) {
            WHALE_LOG_ERROR("app", "failed to create the water pipeline");
            return 1;
        }
        WHALE_LOG_INFO("app", "water surface at {:.2f} m: {} vertices, {} triangles, {} vertex waves + {} detail waves",
                     water_level, water_vertices.size(), water_indices.size() / 3u,
                     kWaterVertexWaves, kWaterDetailWaves);
    }

    // Analytic sky: one fullscreen triangle evaluating the shared gradient along the per-pixel
    // ray (include/sky_gradient.glsl). The camera basis rides in the push (no matrix inversion);
    // the sun direction and colour come from the shared lights uniform, so the water fresnel —
    // which calls the same gradient — mirrors the sky actually above the surface.
    std::unique_ptr<rhi::Pipeline> sky_pipeline;
    {
        const std::vector<u8> sky_vertex_code =
            read_binary_file(shader_directory / "fullscreen.vert.spv");
        const std::vector<u8> sky_fragment_code =
            read_binary_file(shader_directory / "landscape_sky.frag.spv");
        if (sky_vertex_code.empty() || sky_fragment_code.empty()) {
            WHALE_LOG_ERROR("app", "failed to read the sky shader bytecode from {}",
                          shader_directory.string());
            return 1;
        }
        const rhi::DescriptorSetLayout* sky_layouts[] = {camera_layout.get()};
        rhi::PipelineDesc sky_desc;
        sky_desc.vertex_spirv = std::span<const u8>(sky_vertex_code.data(), sky_vertex_code.size());
        sky_desc.fragment_spirv =
            std::span<const u8>(sky_fragment_code.data(), sky_fragment_code.size());
        sky_desc.descriptor_layouts = sky_layouts;
        sky_desc.use_swapchain_format = false;
        sky_desc.color_format = rhi::TextureFormat::Rgba16Float;
        sky_desc.vertex_stride = 0;
        sky_desc.depth_test = true;
        sky_desc.depth_write = false;
        sky_desc.cull_back_faces = false;
        sky_desc.front_face_clockwise = true;
        sky_desc.push_constant_size = sizeof(SkyPushConstants);
        sky_pipeline = device.create_pipeline(sky_desc);
        if (!sky_pipeline) {
            WHALE_LOG_ERROR("app", "failed to create the sky pipeline");
            return 1;
        }
    }

    // Final composite pipeline: radial chromatic aberration + vignette from the offscreen scene
    // color onto the backbuffer. Created once; the scene target it samples is rebound per graph
    // rebuild through the post descriptor set.
    const rhi::DescriptorBinding post_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    auto post_layout = device.create_descriptor_set_layout(post_bindings);
    std::unique_ptr<rhi::Pipeline> post_pipeline;
    {
        const std::vector<u8> post_vertex_code =
            read_binary_file(shader_directory / "fullscreen.vert.spv");
        const std::vector<u8> post_fragment_code =
            read_binary_file(shader_directory / "landscape_post.frag.spv");
        if (post_vertex_code.empty() || post_fragment_code.empty()) {
            WHALE_LOG_ERROR("app", "failed to read the post shader bytecode from {}",
                          shader_directory.string());
            return 1;
        }
        const rhi::DescriptorSetLayout* post_layouts[] = {post_layout.get()};
        rhi::PipelineDesc post_desc;
        post_desc.vertex_spirv =
            std::span<const u8>(post_vertex_code.data(), post_vertex_code.size());
        post_desc.fragment_spirv =
            std::span<const u8>(post_fragment_code.data(), post_fragment_code.size());
        post_desc.descriptor_layouts = post_layouts;
        post_desc.vertex_stride = 0;
        post_desc.depth_test = false;
        post_desc.depth_write = false;
        post_desc.cull_back_faces = false;
        post_desc.front_face_clockwise = true;
        post_desc.push_constant_size = sizeof(PostPushConstants);
        post_pipeline = device.create_pipeline(post_desc);
        if (!post_pipeline) {
            WHALE_LOG_ERROR("app", "failed to create the post pipeline");
            return 1;
        }
    }

    // Cascaded shadow maps (engine Shadow facade): four depth layers rendered from the terrain,
    // sampled by the receivers through include/shadow.glsl with PCSS. The terrain is the only
    // caster in this pass (foliage casting needs an instanced depth variant — deferred); foliage
    // and water receive.
    ShadowSettings shadow_settings;
    shadow_settings.cascade_count = 4u;
    shadow_settings.max_distance = 340.0f;
    shadow_settings.resolution = 2048u;
    shadow_settings.pcss_light_size = 0.14f;
    shadow_settings.pcss_max_penumbra = 28.0f;
    shadow_settings.pcss_receiver_slope_bias = 0.02f;
    constexpr u32 kShadowCascades = 4u;
    constexpr u32 kShadowResolution = 2048u;

    rhi::SamplerDesc shadow_sampler_desc;
    shadow_sampler_desc.linear = true;
    shadow_sampler_desc.repeat = false;
    shadow_sampler_desc.mip_linear = false;
    shadow_sampler_desc.compare = true;
    shadow_sampler_desc.compare_less_or_equal = true;
    auto shadow_sampler = device.create_sampler(shadow_sampler_desc);
    rhi::SamplerDesc raw_shadow_sampler_desc;
    raw_shadow_sampler_desc.linear = false;
    raw_shadow_sampler_desc.repeat = false;
    raw_shadow_sampler_desc.mip_linear = false;
    auto raw_shadow_sampler = device.create_sampler(raw_shadow_sampler_desc);
    rhi::TextureDesc shadow_texture_desc;
    shadow_texture_desc.width = kShadowResolution;
    shadow_texture_desc.height = kShadowResolution;
    shadow_texture_desc.format = rhi::TextureFormat::Depth32Float;
    shadow_texture_desc.usage = rhi::TextureUsage::DepthAttachment | rhi::TextureUsage::Sampled;
    shadow_texture_desc.layers = kShadowCascades;
    shadow_texture_desc.name = "landscape_shadow_cascades";
    auto shadow_texture = device.create_texture(shadow_texture_desc);
    if (!shadow_sampler || !raw_shadow_sampler || !shadow_texture) {
        WHALE_LOG_ERROR("app", "failed to create the shadow resources");
        return 1;
    }

    // Receiver set 3 lives above (created before the scene pipelines reference it):
    // shadow uniforms + the comparison and raw views of the atlas.
    std::vector<std::unique_ptr<rhi::Buffer>> shadow_uniforms;
    std::vector<std::unique_ptr<rhi::DescriptorSet>> shadow_receiver_sets;
    for (u32 frame = 0; frame < kFramesInFlight; ++frame) {
        shadow_uniforms.push_back(
            device.create_buffer(nullptr, sizeof(renderer::ShadowUniforms), rhi::BufferUsage::Uniform));
        auto set = device.create_descriptor_set(*shadow_receiver_layout);
        if (!shadow_uniforms.back() || !set) {
            WHALE_LOG_ERROR("app", "failed to create the shadow receiver sets");
            return 1;
        }
        set->write_uniform_buffer(0, *shadow_uniforms.back(), sizeof(renderer::ShadowUniforms));
        set->write_combined_image_sampler(1, *shadow_texture, *shadow_sampler);
        set->write_combined_image_sampler(2, *shadow_texture, *raw_shadow_sampler);
        set->write_combined_image_sampler(4, *white_texture, *sampler);
        set->write_uniform_buffer(5, *cloud_shadow_block, sizeof(renderer::CloudShadowUniforms));
        shadow_receiver_sets.push_back(std::move(set));
    }

    // Depth-only side: per-(cascade, frame) view_proj UBOs and one static identity material
    // block (terrain vertices are world-space, so the model matrix is identity).
    const rhi::DescriptorBinding shadow_depth_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
    };
    auto shadow_depth_layout = device.create_descriptor_set_layout(shadow_depth_bindings);
    std::vector<std::unique_ptr<rhi::Buffer>> cascade_uniforms(kShadowCascades * kFramesInFlight);
    std::vector<std::unique_ptr<rhi::DescriptorSet>> cascade_sets(
        kShadowCascades * kFramesInFlight);
    for (u32 cascade = 0; cascade < kShadowCascades; ++cascade) {
        for (u32 frame = 0; frame < kFramesInFlight; ++frame) {
            const usize slot = static_cast<usize>(cascade * kFramesInFlight + frame);
            cascade_uniforms[slot] =
                device.create_buffer(nullptr, sizeof(Mat4), rhi::BufferUsage::Uniform);
            auto set = device.create_descriptor_set(*shadow_depth_layout);
            if (!cascade_uniforms[slot] || !set) {
                WHALE_LOG_ERROR("app", "failed to create the cascade depth sets");
                return 1;
            }
            set->write_uniform_buffer(0, *cascade_uniforms[slot], sizeof(Mat4));
            cascade_sets[slot] = std::move(set);
        }
    }

    const rhi::DescriptorBinding shadow_material_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
    };
    auto shadow_material_layout = device.create_descriptor_set_layout(shadow_material_bindings);
    const auto make_curve = [](std::initializer_list<std::pair<f32, f32>> keys) {
        whale::particles::ScalarCurve curve;
        curve.keys().clear();
        for (const auto& [time, value] : keys) {
            curve.keys().push_back(whale::particles::ScalarCurveKey{time, value, 0.0f, 0.0f});
        }
        curve.normalize();
        return curve;
    };
    const auto make_gradient = [](std::initializer_list<std::pair<f32, whale::Vec4>> keys) {
        whale::particles::ColorGradient gradient;
        gradient.keys().clear();
        for (const auto& [time, color] : keys) {
            gradient.keys().push_back(whale::particles::ColorKey{time, color});
        }
        gradient.normalize();
        return gradient;
    };
    std::vector<renderer::EmberInstance> particles;
    renderer::MaterialUniforms identity_material;
    identity_material.model = Mat4::identity();
    identity_material.normal_matrix = Mat4::identity();
    identity_material.prev_model = Mat4::identity();
    auto shadow_material_buffer =
        device.create_buffer(&identity_material, sizeof(identity_material), rhi::BufferUsage::Uniform);
    auto shadow_material_set = device.create_descriptor_set(*shadow_material_layout);
    if (!shadow_material_layout || !shadow_material_buffer || !shadow_material_set) {
        WHALE_LOG_ERROR("app", "failed to create the shadow material block");
        return 1;
    }
    shadow_material_set->write_uniform_buffer(0, *shadow_material_buffer,
                                              sizeof(identity_material));

    // Depth-only terrain pipeline: shadow_depth.vert with the terrain vertex layout (world-space
    // position at location 0, uv at 2), no fragment stage.
    std::unique_ptr<rhi::Pipeline> terrain_shadow_pipeline;
    {
        const std::vector<u8> depth_vertex_code =
            read_binary_file(shader_directory / "shadow_depth.vert.spv");
        if (depth_vertex_code.empty()) {
            WHALE_LOG_ERROR("app", "failed to read shadow_depth.vert.spv");
            return 1;
        }
        const rhi::VertexAttribute terrain_shadow_attributes[] = {
            {0, 0u, rhi::VertexFormat::Float3},
            {2, 24u, rhi::VertexFormat::Float2},
        };
        const rhi::DescriptorSetLayout* depth_layouts[] = {shadow_depth_layout.get(),
                                                           shadow_material_layout.get()};
        rhi::PipelineDesc depth_desc;
        depth_desc.vertex_spirv =
            std::span<const u8>(depth_vertex_code.data(), depth_vertex_code.size());
        depth_desc.attributes = terrain_shadow_attributes;
        depth_desc.descriptor_layouts = depth_layouts;
        depth_desc.vertex_stride = sizeof(renderer::TerrainVertex);
        depth_desc.depth_only = true;
        depth_desc.depth_test = true;
        depth_desc.depth_write = true;
        depth_desc.cull_back_faces = false;
        depth_desc.front_face_clockwise = true;
        terrain_shadow_pipeline = device.create_pipeline(depth_desc);
        if (!terrain_shadow_pipeline) {
            WHALE_LOG_ERROR("app", "failed to create the terrain shadow pipeline");
            return 1;
        }
    }

    // GPU pollen: curl-noise flow (include/particle_flow.glsl) advects the particles through
    // vortices; the sprites are unlit (lit_weight 0) so no IBL set is needed. The emitters are
    // authored as content here — the pass itself is the engine's.
    renderer::EmberPass ember_pass;
    bool particles_enabled = false;
    if (options.particles) {
        std::string particle_error;
        if (!ember_pass.create(device, shader_directory, &particle_error)) {
            WHALE_LOG_WARN("app", "GPU particles disabled: {}", particle_error);
        } else {
            whale::particles::EmitterAsset pollen;
            pollen.name = "landscape_pollen";
            pollen.max_particles = 6000u;
            pollen.emission_rate = {1400.0f, 1400.0f};
            pollen.lifetime = {4.0f, 9.0f};
            pollen.initial_speed = {0.15f, 0.5f};
            pollen.initial_size = {0.06f, 0.12f};
            pollen.gravity = {0.0f, 0.03f, 0.0f};
            pollen.drag = 0.55f;
            pollen.shape = whale::particles::EmissionShape::Sphere;
            pollen.shape_radius = 14.0f;
            pollen.direction = {0.0f, 1.0f, 0.0f};
            pollen.size_over_life = make_curve({{0.0f, 0.7f}, {0.6f, 1.0f}, {1.0f, 0.4f}});
            pollen.color_over_life = make_gradient(
                {{0.0f, {1.0f, 0.92f, 0.55f, 0.0f}},
                 {0.15f, {1.0f, 0.85f, 0.45f, 0.85f}},
                 {0.75f, {0.9f, 0.7f, 0.35f, 0.6f}},
                 {1.0f, {0.5f, 0.4f, 0.2f, 0.0f}}});
            pollen.tint = {1.6f, 1.3f, 0.55f, 1.0f};
            pollen.sort_mode = whale::particles::ParticleSortMode::BackToFront;
            pollen.cull_distance = 140.0f;
            pollen.random_seed = 0x7E11FAull;

            renderer::EmberInstance pollen_instance;
            pollen_instance.asset = pollen;
            pollen_instance.transform = Mat4::translation({0.0f, 3.0f, 250.0f});
            pollen_instance.seed = 77u;
            pollen_instance.render_kind = whale::ember::RenderKind::Sprite;
            pollen_instance.soft_distance = 0.6f;
            // The curl-noise flow showcase: organic vortical drift instead of straight paths.
            pollen_instance.flow_strength = 1.4f;
            pollen_instance.flow_scale = 0.3f;
            particles.push_back(pollen_instance);

            if (!ember_pass.set_emitters(device, particles, &particle_error)) {
                WHALE_LOG_WARN("app", "GPU particles disabled: {}", particle_error);
                ember_pass.destroy();
            } else {
                particles_enabled = true;
                WHALE_LOG_INFO("app", "pollen particles: {} max, curl flow {:.2f} (scale {:.2f})",
                             pollen.max_particles, pollen_instance.flow_strength,
                             pollen_instance.flow_scale);
            }
        }
    }

    // Production caller for the opt-in GPU narrow-band build (--ember-sdf-gpu-build).
    // A mesh-SDF collision emitter whose band is built on the device: the pass
    // dispatches shaders/glsl/mesh_sdf_narrow_build.comp over the dense grid, reads
    // the band back and uploads it through the same packing as an authored band.
    // Without the flag the emitter is not created at all, so the default capture is
    // unchanged.
    if (options.ember_sdf_gpu_build) {
        if (!ember_pass.valid()) {
            WHALE_LOG_WARN("app", "GPU narrow-band build requested but the ember pass is down");
        } else {
            std::string sdf_error;
            renderer::EmberSettings sdf_settings = ember_pass.settings();
            sdf_settings.sdf_narrow_band = true;
            sdf_settings.sdf_narrow_band_gpu_build = true;
            ember_pass.set_settings(sdf_settings);

            // A 2 x 2 x 0.2 metre box, two triangles per face, in the emitter's
            // local space. The dense volume and the band share one resolution so
            // the built band lands on the volume's grid.
            constexpr f32 box_hx = 1.0f;
            constexpr f32 box_hy = 1.0f;
            constexpr f32 box_hz = 0.1f;
            const Vec3 box_positions[8] = {
                {-box_hx, -box_hy, -box_hz}, {box_hx, -box_hy, -box_hz},
                {box_hx, box_hy, -box_hz},   {-box_hx, box_hy, -box_hz},
                {-box_hx, -box_hy, box_hz},  {box_hx, -box_hy, box_hz},
                {box_hx, box_hy, box_hz},    {-box_hx, box_hy, box_hz},
            };
            const u32 box_indices[36] = {
                0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
                0u, 1u, 5u, 0u, 5u, 4u, 3u, 7u, 6u, 3u, 6u, 2u,
                0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
            };

            asset::CookedMesh box_mesh;
            box_mesh.vertices.resize(std::size(box_positions));
            for (u32 vertex = 0; vertex < std::size(box_positions); ++vertex) {
                box_mesh.vertices[vertex].position = box_positions[vertex];
            }
            box_mesh.indices.assign(box_indices, box_indices + std::size(box_indices));
            box_mesh.submeshes.push_back(
                asset::CookedSubmesh{0u, static_cast<u32>(box_mesh.indices.size()), 0u, 0u});

            ember::MeshSdfNarrowBandParams band_params;
            band_params.resolution = 16u;
            band_params.band_width = 0.35f;
            band_params.band_unit = ember::MeshSdfBandUnit::Metres;
            band_params.max_voxels = 1u << 16u;
            ember::MeshSdfParams dense_params;
            dense_params.resolution = 16u;
            dense_params.band_voxels = 3.0f;
            // Both producers are device-side behind this flag: the dense collision
            // volume and the sparse narrow band. Leaving `sdf_mesh` null hands the
            // volume to the pass's GPU build; the CPU builder above is only used to
            // author the same box for comparison when neither flag is requested.
            if (!box_mesh.valid()) {
                WHALE_LOG_WARN("app", "GPU mesh-SDF build skipped: no source mesh");
            } else {
                whale::particles::EmitterAsset sdf_asset;
                sdf_asset.name = "landscape_sdf_box";
                sdf_asset.max_particles = 256u;
                sdf_asset.emission_rate = {64.0f, 64.0f};
                sdf_asset.lifetime = {4.0f, 6.0f};
                sdf_asset.initial_speed = {0.1f, 0.3f};
                sdf_asset.initial_size = {0.08f, 0.14f};
                sdf_asset.gravity = {0.0f, 0.02f, 0.0f};
                sdf_asset.drag = 0.4f;
                sdf_asset.shape = whale::particles::EmissionShape::Box;
                sdf_asset.shape_radius = 1.0f;
                sdf_asset.direction = {0.0f, 1.0f, 0.0f};
                sdf_asset.random_seed = 0x5DF1u;

                renderer::EmberInstance sdf_instance;
                sdf_instance.asset = sdf_asset;
                sdf_instance.transform = Mat4::translation({0.0f, 3.0f, 250.0f});
                sdf_instance.seed = 91u;
                sdf_instance.render_kind = whale::ember::RenderKind::Sprite;
                sdf_instance.collision = whale::ember::CollisionMode::SdfMesh;
                sdf_instance.sdf_source_mesh = &box_mesh;
                sdf_instance.sdf_volume_params = dense_params;
                sdf_instance.sdf_narrow_params = band_params;

                std::vector<renderer::EmberInstance> sdf_emitters;
                sdf_emitters.push_back(sdf_instance);
                if (!ember_pass.set_emitters(device, sdf_emitters, &sdf_error)) {
                    WHALE_LOG_WARN("app", "GPU narrow-band build failed: {}", sdf_error);
                } else {
                    const renderer::EmberSdfNarrowGpuStats& sdf_stats = ember_pass.sdf_narrow_stats();
                    WHALE_LOG_INFO("app",
                                   "GPU narrow-band build: {} voxels, {} bytes payload, {} built "
                                   "on the device",
                                   sdf_stats.uploaded_voxels,
                                   static_cast<unsigned long long>(sdf_stats.payload_bytes),
                                   sdf_stats.gpu_built_bands);
                }
                // The emitters were rebuilt with the SDF instance only, so the
                // pollen showcase goes back through the same call it always used.
                if (!ember_pass.set_emitters(device, particles, &sdf_error)) {
                    WHALE_LOG_WARN("app", "GPU particles disabled: {}", sdf_error);
                    ember_pass.destroy();
                }
            }
        }
    }

    renderer::Camera camera;
    // Match the Sprout forest sample's establishing view for before/after captures;
    // --camera/--look override it for close-up look-dev.
    // 45 m keeps the mid cascades' ortho boxes intersecting the terrain (an aerial camera at
    // 120 m leaves the near cascades floating above the ground and their maps empty).
    camera.set_position(options.camera ? *options.camera : Vec3{0.0f, 45.0f, -300.0f});
    camera.set_perspective(58.0f, 0.25f, 5000.0f);
    {
        const Vec3 target = options.look ? *options.look : Vec3{0.0f, 0.0f, 520.0f};
        const Vec3 direction = normalize(target - camera.position());
        camera.set_orientation(std::atan2(direction.x, -direction.z),
                               std::asin(clamp(direction.y, -1.0f, 1.0f)));
    }

    renderer::FoliageCullResult active_foliage;

    // Warm the node cache before the first frame so buffer creation does not happen between
    // begin_frame and end_frame. A static capture camera keeps this set stable. With a provider
    // attached this loop also drives the async stream to convergence, so the first rendered
    // frame samples the same resident pages as a synchronous build would.
    {
        const f32 aspect =
            static_cast<f32>(device.width()) / static_cast<f32>(device.height() > 0 ? device.height() : 1);
        const Frustum initial_frustum =
            Frustum::from_view_projection(camera.projection(aspect) * camera.view());
        renderer::LandscapeLodSettings initial_settings;
        initial_settings.viewport_height = device.height();
        initial_settings.vertical_fov_radians = radians(58.0f);
        renderer::LandscapeLodResult initial;
        for (u32 iteration = 0; iteration < 512u; ++iteration) {
            initial =
                landscape.select_lod_nodes(initial_frustum, camera.position(), initial_settings);
            if (!landscape.async_streaming()) {
                break;
            }
            if (initial.page_fallbacks == 0u && !landscape.stream_pending()) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        for (const renderer::LandscapeNode& node : initial.nodes) {
            (void)ensure_node_mesh(node);
        }
    }

    // The pass owns a real depth attachment, so the water surface can depth-test against the
    // terrain and foliage instead of relying on the baked column depth alone. The graph (and the
    // depth texture with it) is rebuilt on resize: the imported backbuffer follows the device, but
    // a fixed-size depth texture would go stale.
    std::unique_ptr<rhi::Texture> depth_texture;
    std::unique_ptr<rhi::DescriptorSet> post_set;
    // Per-frame cascade list, rebuilt in the frame loop and read by the shadow pass lambda.
    std::vector<ShadowCascade> shadow_cascades;
    // Cascade cache: the builder snaps each center to the shadow texel grid, so a static camera
    // and light produce identical centers frame after frame. When no center moved, the layers
    // are left untouched (LOAD) and the depth pass draws nothing — the pbr sample's lane-E3
    // cache pattern. The foliage does not cast here and the light is fixed, so a static camera
    // really does keep every layer valid.
    std::vector<Vec3> cached_centers;
    bool cascades_rerender = true;
    const auto build_graph = [&]() -> std::unique_ptr<renderer::FrameGraph> {
        auto graph = std::make_unique<renderer::FrameGraph>(device);
        const renderer::TextureHandle backbuffer = graph->import_backbuffer();
        rhi::TextureDesc depth_desc;
        depth_desc.width = device.width();
        depth_desc.height = device.height();
        depth_desc.format = rhi::TextureFormat::Depth32Float;
        depth_desc.usage = rhi::TextureUsage::DepthAttachment | rhi::TextureUsage::Sampled;
        depth_desc.name = "landscape_depth";
        depth_texture = device.create_texture(depth_desc);
        if (!depth_texture) {
            WHALE_LOG_ERROR("app", "failed to create the landscape depth attachment");
            return nullptr;
        }
        const renderer::TextureHandle depth_handle = graph->import_texture(*depth_texture);
        // Offscreen scene color: the scene renders here and the post pass composites it onto the
        // backbuffer. Graph-owned transient, so it is recreated with the graph on resize.
        rhi::TextureDesc scene_desc;
        scene_desc.width = device.width();
        scene_desc.height = device.height();
        scene_desc.format = rhi::TextureFormat::Rgba16Float;
        scene_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        scene_desc.name = "landscape_scene";
        const renderer::TextureHandle scene_handle = graph->create_texture(scene_desc);
        // Shadow cascades first: the main pass samples the atlas (declared through add_read
        // below), so the graph orders and transitions it before the scene pass runs.
        const renderer::TextureHandle shadow_texture_handle = graph->import_texture(*shadow_texture);
        graph->add_depth_array_pass(
            "shadow.cascades", shadow_texture_handle,
            [&](rhi::CommandList& commands) {
                const u32 frame = static_cast<u32>(device.frame_index() % kFramesInFlight);
                commands.set_viewport(0.0f, 0.0f, float(kShadowResolution),
                                      float(kShadowResolution));
                commands.set_scissor(0, 0, kShadowResolution, kShadowResolution);
                for (u32 cascade = 0;
                     cascade < kShadowCascades && cascade < shadow_cascades.size(); ++cascade) {
                    // Cached layer: LOAD preserves the previous map and nothing is drawn.
                    const bool rerender = cascades_rerender;
                    commands.begin_depth_rendering(*shadow_texture, cascade, !rerender, 1.0f);
                    if (!rerender) {
                        commands.end_rendering();
                        continue;
                    }
                    commands.bind_pipeline(*terrain_shadow_pipeline);
                    commands.bind_descriptor_set(
                        0, *cascade_sets[static_cast<usize>(cascade * kFramesInFlight + frame)]);
                    commands.bind_descriptor_set(1, *shadow_material_set);
                    // Cascade frustum culling: the builder's guard-banded cull volume rejects
                    // chunks that cannot cast into this cascade, cutting the depth draws roughly
                    // by the slice fraction without changing what the map contains.
                    const Frustum& cull = shadow_cascades[cascade].cull_frustum;
                    for (usize chunk_index = 0; chunk_index < frame_chunks.size(); ++chunk_index) {
                        GpuTerrainChunk* chunk = frame_chunks[chunk_index];
                        if (chunk == nullptr) {
                            continue;
                        }
                        if (chunk_index < active_nodes.size() &&
                            !cull.intersects(active_nodes[chunk_index].bounds)) {
                            continue;
                        }
                        commands.bind_vertex_buffer(*chunk->vertices);
                        commands.bind_index_buffer(*chunk->indices);
                        commands.draw_indexed(chunk->index_count);
                    }
                    commands.end_rendering();
                }
            });

        renderer::FrameGraph::RasterTargets targets;
        targets.color = scene_handle;
        targets.depth = depth_handle;
        targets.clear = {0.55f, 0.67f, 0.80f, 1.0f};
        graph->add_raster_pass("landscape_foliage", targets, [&](rhi::CommandList& commands) {
            commands.set_viewport(0.0f, static_cast<f32>(device.height()), static_cast<f32>(device.width()),
                                  -static_cast<f32>(device.height()));
            commands.set_scissor(0, 0, device.width(), device.height());
            const usize frame = static_cast<usize>(device.frame_index() % kFramesInFlight);

            // The RHI requires a bound pipeline before any descriptor set, so the
            // per-frame camera set is bound after the terrain pipeline.
            commands.bind_pipeline(*terrain_pipeline);
            commands.bind_descriptor_set(0, *camera_sets[frame]);
            commands.bind_descriptor_set(1, *landscape_set);
            commands.bind_descriptor_set(2, *scene_padding_set);
            commands.bind_descriptor_set(3, *shadow_receiver_sets[frame]);
            for (const GpuTerrainChunk* chunk : frame_chunks) {
                if (chunk == nullptr) {
                    continue;
                }
                commands.bind_vertex_buffer(*chunk->vertices);
                commands.bind_index_buffer(*chunk->indices);
                commands.draw_indexed(chunk->index_count);
            }

            if (foliage_set && foliage.valid() && !active_foliage.draws.empty()) {
                commands.bind_pipeline(*foliage_pipeline);
                // The foliage pipeline layout adds a push-constant range, so it is not
                // compatible with the terrain layout and disturbs set 0. Rebind it.
                commands.bind_descriptor_set(0, *camera_sets[frame]);
                commands.bind_descriptor_set(1, *foliage_set);
                commands.bind_descriptor_set(2, *scene_padding_set);
                commands.bind_descriptor_set(3, *shadow_receiver_sets[frame]);
                FoliagePushConstants push;
                push.time = static_cast<f32>(device.frame_index()) * (1.0f / 60.0f);
                push.wind_scale = 1.0f;
                commands.push_constants(&push, sizeof(push));
                commands.bind_vertex_buffer(*foliage_vertices);
                commands.bind_index_buffer(*foliage_indices);
                const u32 index_count = static_cast<u32>(foliage_mesh.indices.size());
                for (const renderer::FoliageDraw& draw : active_foliage.draws) {
                    commands.draw_indexed(index_count, draw.instance_count, 0, 0, draw.first_instance);
                }
            }

            // Sky after terrain and foliage: depth-tested against the attachment they wrote,
            // so pixels they cover fail early-z and the cloud raymarch never runs for them —
            // the march only executes for genuinely visible sky. Writes stay off.
            {
                const Mat4 view_matrix = camera.view();
                const f32 aspect_sky =
                    static_cast<f32>(device.width()) /
                    static_cast<f32>(device.height() > 0 ? device.height() : 1);
                const f32 tan_y = std::tan(radians(58.0f) * 0.5f);
                SkyPushConstants sky_push;
                sky_push.right = Vec4{view_matrix.m[0], view_matrix.m[4], view_matrix.m[8],
                                      tan_y * aspect_sky};
                sky_push.up = Vec4{view_matrix.m[1], view_matrix.m[5], view_matrix.m[9], tan_y};
                sky_push.forward = Vec4{-view_matrix.m[2], -view_matrix.m[6], -view_matrix.m[10],
                                        static_cast<f32>(device.frame_index()) * (1.0f / 60.0f)};
                commands.bind_pipeline(*sky_pipeline);
                commands.bind_descriptor_set(0, *camera_sets[frame]);
                commands.push_constants(&sky_push, sizeof(sky_push));
                commands.draw(3u);
            }

            // Water last, depth-tested against the terrain and foliage that wrote the attachment
            // before it: blades above the water line now occlude the surface per pixel. The baked
            // shore depth still drives the attenuation and thin-film alpha, so land columns
            // contribute nothing.
            if (water_pipeline && water_set) {
                commands.bind_pipeline(*water_pipeline);
                commands.bind_descriptor_set(0, *camera_sets[frame]);
                commands.bind_descriptor_set(1, *water_set);
                commands.bind_descriptor_set(2, *scene_padding_set);
                commands.bind_descriptor_set(3, *shadow_receiver_sets[frame]);
                WaterPushConstants push;
                push.time = static_cast<f32>(device.frame_index()) * (1.0f / 60.0f);
                push.vertex_waves = kWaterVertexWaves;
                push.detail_waves = kWaterDetailWaves;
                commands.push_constants(&push, sizeof(push));
                commands.bind_vertex_buffer(*water_vertex_buffer);
                commands.bind_index_buffer(*water_index_buffer);
                commands.draw_indexed(static_cast<u32>(water_indices.size()));
            }
        });

        // GPU pollen: the ember compute passes simulate against the scene depth and the raster
        // pass blends the sprites into the offscreen color; the composite then reads the result.
        if (particles_enabled) {
            ember_pass.add_to_graph(*graph, scene_handle, depth_handle);
        }

        // Final composite: chromatic aberration + vignette from the offscreen scene color onto
        // the backbuffer. The scene target is a read of this pass, so the graph transitions it
        // from color-attachment to shader-read before the composite runs.
        renderer::FrameGraph::RasterTargets post_targets;
        post_targets.color = backbuffer;
        graph->add_raster_pass("landscape_post", post_targets, [&](rhi::CommandList& commands) {
            commands.set_viewport(0.0f, static_cast<f32>(device.height()),
                                  static_cast<f32>(device.width()),
                                  -static_cast<f32>(device.height()));
            commands.set_scissor(0, 0, device.width(), device.height());
            commands.bind_pipeline(*post_pipeline);
            commands.bind_descriptor_set(0, *post_set);
            PostPushConstants push;
            push.aberration = Vec4{0.006f, 0.0f, 0.0f, 0.0f};
            push.vignette = Vec4{0.30f, 1.0f, 0.0f, 0.0f};
            commands.push_constants(&push, sizeof(push));
            commands.draw(3u);
        });
        graph->add_read("landscape_foliage", shadow_texture_handle);
        graph->add_read("landscape_post", scene_handle);

        // The post set samples the graph-owned scene texture; resolving it through the graph
        // keeps the binding correct across rebuilds.
        post_set = device.create_descriptor_set(*post_layout);
        if (!post_set) {
            WHALE_LOG_ERROR("app", "failed to create the post descriptor set");
            return nullptr;
        }
        post_set->write_combined_image_sampler(0, *graph->texture(scene_handle), *sampler);

        graph->compile();
        return graph;
    };
    auto graph = build_graph();
    if (!graph) {
        return 1;
    }

    std::unique_ptr<rhi::Buffer> capture_buffer;
    bool capture_recorded = false;
    u32 rendered_frames = 0;
    u32 last_node_count = 0;
    u32 last_max_lod = 0;
    u32 last_draw_count = 0;
    f64 last_cull_ms = 0.0;
    const auto render_start = std::chrono::steady_clock::now();

    while (!window.should_close()) {
        window.poll_events();
        if (window.should_close()) {
            break;
        }

        u32 resize_width = 0;
        u32 resize_height = 0;
        if (window.consume_resize(resize_width, resize_height)) {
            device.resize(resize_width, resize_height);
            // The depth attachment is sized to the backbuffer: drop the graph (which references
            // the old texture) before the texture is replaced inside the rebuild.
            graph.reset();
            graph = build_graph();
            if (!graph) {
                return 1;
            }
        }
        if (window.minimized()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }

        if (!device.begin_frame()) {
            continue;
        }

        const f32 aspect =
            static_cast<f32>(device.width()) / static_cast<f32>(device.height() > 0 ? device.height() : 1);
        const Mat4 view = camera.view();
        const Mat4 projection = camera.projection(aspect);
        const Mat4 view_projection = projection * view;
        const Frustum frustum = Frustum::from_view_projection(view_projection);

        renderer::LandscapeLodSettings lod_settings;
        lod_settings.viewport_height = device.height();
        lod_settings.vertical_fov_radians = radians(58.0f);
        lod_settings.max_nodes = 256;
        lod_settings.max_page_requests = 96;
        const renderer::LandscapeLodResult lod =
            landscape.select_lod_nodes(frustum, camera.position(), lod_settings);
        active_nodes = lod.nodes;
        frame_chunks.clear();
        frame_chunks.reserve(active_nodes.size());
        active_terrain_triangles = 0;
        last_max_lod = 0;
        for (const renderer::LandscapeNode& node : active_nodes) {
            GpuTerrainChunk* chunk = ensure_node_mesh(node);
            frame_chunks.push_back(chunk);
            if (chunk != nullptr) {
                active_terrain_triangles += chunk->triangle_count;
            }
            last_max_lod = std::max(last_max_lod, node.level);
        }
        active_foliage =
            foliage.valid() ? foliage.cull(frustum, camera.position()) : renderer::FoliageCullResult{};
        last_node_count = static_cast<u32>(active_nodes.size());
        last_draw_count = last_node_count + static_cast<u32>(active_foliage.draws.size());
        last_cull_ms = active_foliage.cull_ms;

        CameraUniforms camera_data;
        camera_data.view = view;
        camera_data.projection = projection;
        camera_data.view_projection = view_projection;
        camera_data.position_exposure = Vec4(camera.position(), 1.0f);

        LightingUniforms lighting_data;
        // Golden-hour sun: a lower elevation casts the long terrain shadows the cascade maps
        // are there for. The original high-sun direction is one line away if a flatter look is
        // wanted: Vec3{0.42f, 0.78f, 0.46f}.
        lighting_data.direction =
            Vec4(normalize(Vec3{0.55f, 0.34f, 0.55f}), 0.0f);
        lighting_data.color = Vec4(1.10f, 1.05f, 0.94f, 1.0f);
        lighting_data.ambient = Vec4(0.08f, 0.11f, 0.15f, 1.0f);
        lighting_data.time_params = Vec4(static_cast<f32>(device.frame_index()) * (1.0f / 60.0f), 0.0f, 0.0f, 0.0f);
        const Vec3 sun_direction =
            normalize(Vec3{lighting_data.direction.x, lighting_data.direction.y,
                           lighting_data.direction.z});

        const usize frame = static_cast<usize>(device.frame_index() % kFramesInFlight);
        camera_uniforms[frame]->write(&camera_data, sizeof(camera_data));
        lighting_uniforms[frame]->write(&lighting_data, sizeof(lighting_data));

        // GPU pollen simulation step: deterministic fixed dt like the other gameplay clocks.
        if (particles_enabled) {
            ember::GpuFrameView particle_view;
            particle_view.view = view;
            particle_view.projection = projection;
            particle_view.camera_position = camera.position();
            particle_view.near_plane = camera.near_plane();
            particle_view.far_plane = camera.far_plane();
            ember_pass.set_lighting({shadow_receiver_sets[static_cast<usize>(
                                                        device.frame_index() % kFramesInFlight)]
                                         .get(),
                                     shadow_receiver_sets[static_cast<usize>(
                                                        device.frame_index() % kFramesInFlight)]
                                         .get(),
                                     false, options.shadows, false});
            ember_pass.update(device, 1.0f / 60.0f, particle_view, sun_direction,
                              1.0f, 1.0f, Vec3{1.0f, 1.0f, 1.0f});
        }

        // Shadow cascades: fit around the camera sub-frustum with the engine's cascade math,
        // fill the std140 block the receivers sample through, and publish each cascade's
        // view_proj to the depth pass UBOs.
        ShadowCameraView shadow_view;
        shadow_view.position = camera.position();
        shadow_view.forward = camera.forward();
        shadow_view.right = camera.right();
        shadow_view.up = camera.up();
        shadow_view.tan_half_fov_y = std::tan(radians(58.0f) * 0.5f);
        shadow_view.aspect = aspect;
        shadow_view.near_plane = camera.near_plane();
        shadow_view.far_plane = camera.far_plane();
        const Vec3 light_travel = sun_direction;
        shadow_cascades = build_shadow_cascades(shadow_view, light_travel, shadow_settings);
        cascades_rerender = cached_centers.size() != shadow_cascades.size();
        for (u32 cascade = 0;
             cascade < shadow_cascades.size() && cascade < cached_centers.size() && !cascades_rerender;
             ++cascade) {
            const Vec3 moved = shadow_cascades[cascade].center - cached_centers[cascade];
            if (std::fabs(moved.x) > 1.0e-6f || std::fabs(moved.y) > 1.0e-6f ||
                std::fabs(moved.z) > 1.0e-6f) {
                cascades_rerender = true;
            }
        }
        cached_centers.resize(shadow_cascades.size());
        for (u32 cascade = 0; cascade < shadow_cascades.size(); ++cascade) {
            cached_centers[cascade] = shadow_cascades[cascade].center;
        }
        const renderer::ShadowUniforms shadow_block =
            renderer::build_shadow_uniforms(shadow_cascades, shadow_settings, light_travel);
        const usize shadow_slot = static_cast<usize>(device.frame_index() % kFramesInFlight);
        shadow_uniforms[shadow_slot]->write(&shadow_block, sizeof(shadow_block));
        for (u32 cascade = 0; cascade < kShadowCascades && cascade < shadow_cascades.size();
             ++cascade) {
            const Mat4 view_proj = shadow_cascades[cascade].view_proj;
            cascade_uniforms[static_cast<usize>(cascade * kFramesInFlight + shadow_slot)]->write(
                &view_proj, sizeof(view_proj));
        }

        graph->set_backbuffer(device.backbuffer());
        graph->execute(device.command_list());

        if (!options.dump_frame.empty() && options.frames != 0 && rendered_frames + 1 >= options.frames) {
            const u64 size = static_cast<u64>(device.width()) * device.height() * 4;
            capture_buffer = device.create_buffer(nullptr, size, rhi::BufferUsage::Staging);
            capture_recorded =
                capture_buffer != nullptr && device.capture_texture(device.backbuffer(), *capture_buffer);
        }

        device.end_frame();
        ++rendered_frames;

        if (options.frames != 0 && rendered_frames >= options.frames) {
            break;
        }
    }

    device.wait_idle();

    const f64 render_seconds =
        std::chrono::duration<f64>(std::chrono::steady_clock::now() - render_start).count();
    if (rendered_frames > 0 && render_seconds > 0.0) {
        WHALE_LOG_INFO("app", "{} frames in {:.3f} s ({:.1f} fps average, includes vsync)", rendered_frames,
                     render_seconds, static_cast<f64>(rendered_frames) / render_seconds);
    }

    const renderer::LandscapePageStats page_stats = landscape.page_stats();
    renderer::LandscapeFrameStats stats;
    stats.chunks_total = last_node_count;
    stats.chunks_visible = last_node_count;
    stats.terrain_triangles = active_terrain_triangles;
    stats.foliage_instances = foliage.instance_count();
    stats.foliage_visible = active_foliage.visible_instances;
    stats.draw_calls = last_draw_count;
    stats.cull_ms = last_cull_ms;
    stats.stored_pages = page_stats.stored_pages;
    stats.resident_pages = page_stats.resident_pages;
    stats.page_requests = page_stats.page_requests;
    stats.page_fallbacks = page_stats.page_fallbacks;
    stats.page_bytes = page_stats.page_bytes;
    stats.page_evictions = page_stats.evictions;
    stats.max_lod_level = last_max_lod;
    stats.async_enabled = page_stats.async_enabled;
    stats.async_requests = page_stats.async_requests;
    stats.async_commits = page_stats.async_commits;
    stats.async_cancelled = page_stats.async_cancelled;
    stats.async_failures = page_stats.async_failures;
    stats.async_pending = page_stats.async_pending;
    stats.async_last_commit_ms = page_stats.async_last_commit_ms;
    stats.async_total_commit_ms = page_stats.async_total_commit_ms;
    stats.async_max_decode_ms = page_stats.async_max_decode_ms;
    std::string budget_reason;
    const bool budget_ok =
        renderer::validate_landscape_budget(stats, renderer::LandscapeBudget{}, &budget_reason);
    WHALE_LOG_INFO("app",
                 "paged terrain: {} stored pages / {} resident ({} bytes), {} page requests, "
                 "{} fallbacks, max LOD {}, {} quadtree nodes, {} terrain triangles, {} foliage "
                 "instances ({} visible), {} draws, cull {:.3f} ms, async requests {} commits {} "
                 "cancelled {} failed {} pending {}, commit {:.3f} ms total {:.3f} ms, max decode "
                 "{:.3f} ms, budget {}",
                 stats.stored_pages, stats.resident_pages, stats.page_bytes, stats.page_requests,
                 stats.page_fallbacks, stats.max_lod_level, stats.chunks_visible,
                 stats.terrain_triangles, stats.foliage_instances, stats.foliage_visible,
                 stats.draw_calls, stats.cull_ms, stats.async_requests, stats.async_commits,
                 stats.async_cancelled, stats.async_failures, stats.async_pending,
                 stats.async_last_commit_ms, stats.async_total_commit_ms, stats.async_max_decode_ms,
                 budget_ok ? "ok" : budget_reason.c_str());

    int exit_code = budget_ok ? 0 : 1;
    if (capture_recorded && capture_buffer) {
        const u64 size = static_cast<u64>(device.width()) * device.height() * 4;
        std::vector<u8> pixels(static_cast<usize>(size));
        if (capture_buffer->read(pixels.data(), size)) {
            const golden::Image image =
                capture_to_image(pixels, device.width(), device.height(), is_bgra(device.swapchain_format()));
            std::string error;
            if (golden::write_png(options.dump_frame, image.width, image.height, image.rgba, false, &error)) {
                WHALE_LOG_INFO("app", "wrote frame to '{}'", options.dump_frame);
            } else {
                WHALE_LOG_ERROR("app", "failed to write '{}': {}", options.dump_frame, error);
                exit_code = 1;
            }
        } else {
            WHALE_LOG_ERROR("app", "failed to read the capture buffer");
            exit_code = 1;
        }
    }

    // Keep the compiler from eliding the upload-only terrain total in release builds.
    WHALE_LOG_DEBUG("app", "terrain at LOD 0: {} triangles", total_terrain_triangles);

    // Release every device-owned object before the Vulkan device itself. Declarations are in
    // reverse destruction order at return, so this mirrors the sample cleanup pattern.
    graph.reset();
    depth_texture.reset();
    capture_buffer.reset();
    node_cache.clear();
    foliage_instances.reset();
    foliage_indices.reset();
    foliage_vertices.reset();
    foliage_set.reset();
    landscape_set.reset();
    landscape_uniforms.reset();
    foliage_pipeline.reset();
    terrain_pipeline.reset();
    ember_pass.destroy();
    water_pipeline.reset();
    sky_pipeline.reset();
    post_pipeline.reset();
    post_set.reset();
    post_layout.reset();
    scene_padding_set.reset();
    terrain_shadow_pipeline.reset();
    shadow_material_set.reset();
    shadow_material_buffer.reset();
    shadow_material_layout.reset();
    for (auto& set : cascade_sets) {
        set.reset();
    }
    for (auto& uniform : cascade_uniforms) {
        uniform.reset();
    }
    shadow_depth_layout.reset();
    for (auto& set : shadow_receiver_sets) {
        set.reset();
    }
    for (auto& uniform : shadow_uniforms) {
        uniform.reset();
    }
    shadow_receiver_layout.reset();
    scene_padding_layout.reset();
    cloud_shadow_block.reset();
    white_texture.reset();
    shadow_texture.reset();
    raw_shadow_sampler.reset();
    shadow_sampler.reset();
    water_set.reset();
    water_layout.reset();
    water_index_buffer.reset();
    water_vertex_buffer.reset();
    water_wave_buffer.reset();
    camera_sets.clear();
    lighting_uniforms.clear();
    camera_uniforms.clear();
    foliage_layout.reset();
    landscape_layout.reset();
    camera_layout.reset();
    layer_textures.clear();
    sampler.reset();
    device.destroy();
    window.destroy();
    platform::Window::shutdown();
    log_shutdown();
    return exit_code;
}
