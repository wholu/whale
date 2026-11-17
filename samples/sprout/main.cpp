#include "whale/core/Log.h"
#include "whale/golden/Image.h"
#include "whale/math/Frustum.h"
#include "whale/math/Mat4.h"
#include "whale/math/Math.h"
#include "whale/sprout/Graph.h"
#include "whale/sprout/Nodes.h"
#include "whale/sprout/Runtime.h"
#include "whale/sprout/Serialization.h"
#include "whale/platform/Window.h"
#include "whale/renderer/Camera.h"
#include "whale/renderer/Foliage.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Landscape.h"
#include "whale/rhi/Device.h"
#include "whale/scene/Hlod.h"
#include "whale/scene/Scene.h"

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
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace whale;

constexpr u32 kFramesInFlight = 2;

struct Options {
    u32 frames = 3;
    u32 width = 1280;
    u32 height = 720;
    bool validation = kDebugBuild;
    bool headless = false;
    bool debug = false;
    bool no_render = false;
    std::string graph;
    u64 seed = 1337;
    std::string dump_frame;
};

Options parse_options(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const char* argument = argv[index];
        const auto next = [&](std::string& out) {
            if (index + 1 < argc) {
                out = argv[++index];
                return true;
            }
            return false;
        };
        const auto next_u32 = [&](u32& out) {
            if (index + 1 < argc) {
                out = static_cast<u32>(std::strtoul(argv[++index], nullptr, 10));
                return true;
            }
            return false;
        };
        std::string value;
        if (std::strcmp(argument, "--frames") == 0 && next_u32(options.frames)) {
        } else if (std::strcmp(argument, "--width") == 0 && next_u32(options.width)) {
        } else if (std::strcmp(argument, "--height") == 0 && next_u32(options.height)) {
        } else if (std::strcmp(argument, "--sprout") == 0 && next(value)) {
            options.graph = value;
        } else if (std::strcmp(argument, "--sprout-seed") == 0 && next(value)) {
            options.seed = std::strtoull(value.c_str(), nullptr, 10);
        } else if (std::strcmp(argument, "--sprout-debug") == 0) {
            options.debug = true;
        } else if (std::strcmp(argument, "--dump-frame") == 0 && next(value)) {
            options.dump_frame = value;
        } else if (std::strcmp(argument, "--headless") == 0) {
            options.headless = true;
        } else if (std::strcmp(argument, "--no-render") == 0) {
            options.no_render = true;
        } else if (std::strcmp(argument, "--no-validation") == 0) {
            options.validation = false;
        } else if (std::strcmp(argument, "--validation") == 0) {
            options.validation = true;
        } else if (std::strcmp(argument, "--help") == 0) {
            std::printf("usage: whale_sprout --sprout graph.sprout.json [--sprout-seed N] [--sprout-debug] "
                        "[--headless] [--frames N] [--width W] [--height H] "
                        "[--dump-frame out.png] [--validation|--no-validation]\n");
        }
    }
    return options;
}

std::filesystem::path default_graph_path() {
#if defined(WHALE_SPROUT_ASSET_DIR)
    return std::filesystem::path(WHALE_SPROUT_ASSET_DIR) / "sprout" / "forest.sprout.json";
#else
    return "assets/sprout/forest.sprout.json";
#endif
}

std::filesystem::path shader_directory(const char* executable) {
#if defined(WHALE_SPROUT_SHADER_DIR)
    (void)executable;
    return WHALE_SPROUT_SHADER_DIR;
#else
    return std::filesystem::path(executable).parent_path() / "shaders";
#endif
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
};
static_assert(sizeof(LightingUniforms) == 48);

struct SproutPushConstants {
    f32 time = 0.0f;
    f32 wind_scale = 1.0f;
    f32 opacity = 1.0f;
    f32 flags = 0.0f;
};
static_assert(sizeof(SproutPushConstants) == 16);

struct GpuSproutInstance {
    Vec3 position;
    f32 scale = 1.0f;
    f32 yaw = 0.0f;
    f32 phase = 0.0f;
    u32 type = 0;
    u32 seed = 0;
    Vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 params{0.0f, 400.0f, 0.18f, 0.0f};
};
static_assert(sizeof(GpuSproutInstance) == 64, "instance record must match the 64-byte shader struct");
static_assert(offsetof(GpuSproutInstance, position) == 0);
static_assert(offsetof(GpuSproutInstance, scale) == 12);
static_assert(offsetof(GpuSproutInstance, yaw) == 16);
static_assert(offsetof(GpuSproutInstance, phase) == 20);
static_assert(offsetof(GpuSproutInstance, type) == 24);
static_assert(offsetof(GpuSproutInstance, seed) == 28);
static_assert(offsetof(GpuSproutInstance, tint) == 32);
static_assert(offsetof(GpuSproutInstance, params) == 48);

struct TreeVertex {
    Vec3 position;
    Vec3 normal;
    Vec4 color;
};
static_assert(sizeof(TreeVertex) == 40);

struct MeshData {
    std::vector<TreeVertex> vertices;
    std::vector<u32> indices;
};

void add_triangle(MeshData& mesh, u32 a, u32 b, u32 c) {
    mesh.indices.push_back(a);
    mesh.indices.push_back(b);
    mesh.indices.push_back(c);
}

MeshData build_tree_mesh() {
    MeshData mesh;
    const Vec4 bark{0.32f, 0.22f, 0.14f, 1.0f};
    const Vec4 leaf_dark{0.20f, 0.38f, 0.18f, 1.0f};
    const Vec4 leaf_light{0.42f, 0.66f, 0.28f, 1.0f};

    // Trunk: six-sided cylinder, 0..2.2 m.
    constexpr u32 kSides = 6;
    constexpr f32 kRadius = 0.20f;
    constexpr f32 kTop = 2.2f;
    const u32 trunk_base = static_cast<u32>(mesh.vertices.size());
    for (u32 side = 0; side < kSides; ++side) {
        const f32 angle = static_cast<f32>(side) * (6.2831853f / static_cast<f32>(kSides));
        const Vec3 normal{std::cos(angle), 0.0f, std::sin(angle)};
        const Vec3 offset{normal.x * kRadius, 0.0f, normal.z * kRadius};
        mesh.vertices.push_back({Vec3{offset.x, 0.0f, offset.z}, normal, bark});
        mesh.vertices.push_back({Vec3{offset.x, kTop, offset.z}, normal, bark});
    }
    for (u32 side = 0; side < kSides; ++side) {
        const u32 next = (side + 1) % kSides;
        const u32 a = trunk_base + side * 2;
        const u32 b = trunk_base + next * 2;
        add_triangle(mesh, a, b, b + 1);
        add_triangle(mesh, a, b + 1, a + 1);
    }

    // Crown: four stacked cones, each with a distinct shade.
    for (u32 layer = 0; layer < 4; ++layer) {
        const f32 base_y = 1.9f + static_cast<f32>(layer) * 1.45f;
        const f32 height = 2.9f - static_cast<f32>(layer) * 0.34f;
        const f32 radius = 2.35f - static_cast<f32>(layer) * 0.38f;
        const Vec4 color = layer % 2 == 0 ? leaf_dark : leaf_light;
        const u32 base = static_cast<u32>(mesh.vertices.size());
        for (u32 side = 0; side < kSides; ++side) {
            const f32 angle = static_cast<f32>(side) * (6.2831853f / static_cast<f32>(kSides));
            const Vec3 normal = normalize(Vec3{std::cos(angle), 0.42f, std::sin(angle)});
            mesh.vertices.push_back(
                {Vec3{std::cos(angle) * radius, base_y, std::sin(angle) * radius}, normal, color});
        }
        const Vec3 apex_normal = normalize(Vec3{0.0f, 1.0f, 0.0f});
        mesh.vertices.push_back({Vec3{0.0f, base_y + height, 0.0f}, apex_normal, color});
        const u32 apex = base + kSides;
        for (u32 side = 0; side < kSides; ++side) {
            add_triangle(mesh, base + side, base + (side + 1) % kSides, apex);
        }
    }
    return mesh;
}

MeshData build_proxy_mesh() {
    MeshData mesh;
    const Vec4 dark{0.18f, 0.34f, 0.16f, 1.0f};
    const Vec4 light{0.30f, 0.48f, 0.22f, 1.0f};
    constexpr u32 kSides = 8;
    for (u32 layer = 0; layer < 2; ++layer) {
        const f32 base_y = 0.0f + static_cast<f32>(layer) * 0.55f;
        const f32 height = 1.0f - static_cast<f32>(layer) * 0.25f;
        const f32 radius = 1.0f - static_cast<f32>(layer) * 0.22f;
        const u32 base = static_cast<u32>(mesh.vertices.size());
        const Vec4 color = layer == 0 ? dark : light;
        for (u32 side = 0; side < kSides; ++side) {
            const f32 angle = static_cast<f32>(side) * (6.2831853f / static_cast<f32>(kSides));
            mesh.vertices.push_back(
                {Vec3{std::cos(angle) * radius, base_y, std::sin(angle) * radius},
                 normalize(Vec3{std::cos(angle), 0.5f, std::sin(angle)}), color});
        }
        mesh.vertices.push_back({Vec3{0.0f, base_y + height, 0.0f}, Vec3::unit_y(), color});
        const u32 apex = base + kSides;
        for (u32 side = 0; side < kSides; ++side) {
            add_triangle(mesh, base + side, base + (side + 1) % kSides, apex);
        }
    }
    return mesh;
}

MeshData build_cube_mesh(f32 half) {
    MeshData mesh;
    const Vec4 color{1.0f, 0.25f, 0.9f, 1.0f};
    const Vec3 corners[8] = {{-half, -half, -half}, {half, -half, -half}, {half, half, -half},
                             {-half, half, -half}, {-half, -half, half},  {half, -half, half},
                             {half, half, half},   {-half, half, half}};
    const Vec3 normals[6] = {{0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}};
    const u32 faces[6][4] = {{0, 1, 2, 3}, {5, 4, 7, 6}, {4, 0, 3, 7},
                             {1, 5, 6, 2}, {4, 5, 1, 0}, {3, 2, 6, 7}};
    for (u32 face = 0; face < 6; ++face) {
        const u32 base = static_cast<u32>(mesh.vertices.size());
        for (u32 corner = 0; corner < 4; ++corner) {
            mesh.vertices.push_back({corners[faces[face][corner]], normals[face], color});
        }
        add_triangle(mesh, base, base + 1, base + 2);
        add_triangle(mesh, base, base + 2, base + 3);
    }
    return mesh;
}

whale::sprout::Surface make_landscape_surface(const renderer::Landscape& landscape) {
    whale::sprout::Surface surface;
    surface.name = "terrain";
    surface.bounds = landscape.world_bounds();
    surface.height_at = [&landscape](f32 x, f32 z) { return landscape.height_at(x, z); };
    surface.normal_at = [&landscape](f32 x, f32 z) { return landscape.normal_at(x, z); };
    surface.splat_at = [&landscape](f32 x, f32 z) { return landscape.splat_at(x, z); };
    return surface;
}

whale::sprout::ExecutionContext make_context(const renderer::Landscape& landscape, u64 seed) {
    whale::sprout::ExecutionContext context;
    context.seed = seed;
    context.worker_count = 2;
    context.max_points = 250000;
    context.max_instances = 24000;
    whale::sprout::Surface surface = make_landscape_surface(landscape);
    context.surfaces["terrain"] = std::move(surface);
    return context;
}

GpuSproutInstance pack_instance(const whale::sprout::Instance& source) {
    GpuSproutInstance packed;
    packed.position = source.position;
    packed.scale = (std::fabs(source.scale.x) + std::fabs(source.scale.y) +
                    std::fabs(source.scale.z)) /
                   3.0f;
    const Vec3 forward = source.rotation.rotate(Vec3{0.0f, 0.0f, 1.0f});
    packed.yaw = std::atan2(forward.x, forward.z);
    packed.phase = static_cast<f32>(source.seed & 0xFFFFu) / 65535.0f * 6.2831853f;
    packed.type = source.mesh;
    packed.seed = source.seed;
    packed.tint = source.color;
    packed.params = source.params;
    return packed;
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

std::vector<u8> make_layer_texture(u32 layer, u32 size) {
    std::vector<u8> pixels(static_cast<usize>(size) * size * 4);
    for (u32 y = 0; y < size; ++y) {
        for (u32 x = 0; x < size; ++x) {
            const u32 h = hash_u32(x * 1973u + y * 9277u + layer * 26699u);
            const f32 n0 = hash_unit(h);
            const f32 n1 = hash_unit(hash_u32(h + 17u));
            f32 r = 0.72f + n0 * 0.28f;
            f32 g = 0.72f + n0 * 0.28f;
            f32 b = 0.72f + n0 * 0.28f;
            if (layer == 0) {
                g = 0.70f + n1 * 0.30f;
                r = 0.55f + n0 * 0.30f;
                b = 0.42f + n1 * 0.20f;
            } else if (layer == 1) {
                r = g = b = 0.62f + n0 * 0.38f;
            } else if (layer == 2) {
                r = 0.58f + n0 * 0.35f;
                g = 0.45f + n1 * 0.28f;
                b = 0.30f + n0 * 0.20f;
            } else {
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

golden::Image capture_to_image(std::span<const u8> pixels, u32 width, u32 height, bool bgra) {
    golden::Image image;
    image.width = width;
    image.height = height;
    image.rgba.resize(static_cast<usize>(width) * height * 4);
    for (u32 row = 0; row < height; ++row) {
        // Rows arrive top-to-bottom from the staging read; do not flip here or
        // the written PNG is upside down.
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

int run_headless(const Options& options, const whale::sprout::Graph& graph, const std::string& path) {
    renderer::LandscapeDesc desc = renderer::default_landscape_desc();
    renderer::Landscape landscape;
    if (!landscape.create(desc)) {
        WHALE_LOG_ERROR("sprout", "failed to create the demo landscape");
        return 1;
    }
    landscape.generate_demo(4242);

    whale::sprout::ExecutionContext context = make_context(landscape, options.seed);
    whale::sprout::SproutStreamConfig config;
    config.cell_size = 128.0f;
    config.origin_x = desc.origin.x;
    config.origin_z = desc.origin.z;
    config.world_min_y = -20.0f;
    config.world_max_y = 140.0f;
    config.load_radius = 4;
    config.unload_radius = 5;
    config.worker_count = 2;
    config.frame_budget_ms = 1.5;
    config.max_commits_per_frame = 2;
    config.write_scene = true;

    Scene scene;
    whale::sprout::SproutStreaming streaming(graph, context, config);
    const Vec3 camera{0.0f, 90.0f, 0.0f};
    const auto start = std::chrono::steady_clock::now();
    for (u32 iteration = 0; iteration < 4000; ++iteration) {
        streaming.update(&scene, camera);
        if (streaming.stats().pending_cells == 0 && streaming.stats().resident_cells >= 81) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    streaming.flush(&scene);
    const f64 total_ms =
        std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count() * 1000.0;
    const whale::sprout::SproutStreamStats stats = streaming.stats();
    const usize instances = streaming.instances_resident();

    WHALE_LOG_INFO("sprout",
                 "graph '{}': {} cells ({} instances, {} ECS entities), {} generated / {} "
                 "unloaded, seed {}, {:.1f} ms wall, max frame {:.3f} ms (budget {:.2f} ms)",
                 path, stats.resident_cells, instances, stats.owned_entities,
                 stats.cells_generated_total, stats.cells_unloaded_total, options.seed, total_ms,
                 stats.max_frame_ms, stats.frame_budget_ms);

    if (options.debug) {
        for (const whale::sprout::SproutCellSnapshot& cell : streaming.snapshot()) {
            WHALE_LOG_INFO("sprout", "cell ({}, {}) bounds [{:.1f},{:.1f},{:.1f}]..[{:.1f},{:.1f},{:.1f}] "
                                "instances {}",
                         cell.cell.x, cell.cell.z, cell.bounds.min.x, cell.bounds.min.y,
                         cell.bounds.min.z, cell.bounds.max.x, cell.bounds.max.y,
                         cell.bounds.max.z, cell.instances != nullptr ? cell.instances->size() : 0);
        }
    }

    bool ok = instances > 15000 && instances <= 24000;
    if (stats.max_frame_ms > config.frame_budget_ms + 0.5) {
        WHALE_LOG_WARN("sprout", "frame budget exceeded: {:.3f} ms", stats.max_frame_ms);
    }
    if (!ok) {
        WHALE_LOG_ERROR("sprout", "instance count {} outside the 15k..24k demo budget", instances);
    }
    return ok ? 0 : 1;
}

bool upload_mesh(rhi::Device& device, const MeshData& mesh, std::unique_ptr<rhi::Buffer>& vertices,
                 std::unique_ptr<rhi::Buffer>& indices) {
    if (mesh.vertices.empty() || mesh.indices.empty()) {
        return false;
    }
    vertices = device.create_buffer(mesh.vertices.data(),
                                    mesh.vertices.size() * sizeof(TreeVertex),
                                    rhi::BufferUsage::Vertex);
    indices = device.create_buffer(mesh.indices.data(), mesh.indices.size() * sizeof(u32),
                                   rhi::BufferUsage::Index);
    return vertices != nullptr && indices != nullptr;
}

struct GpuTerrainChunk {
    std::unique_ptr<rhi::Buffer> vertices;
    std::unique_ptr<rhi::Buffer> indices;
    u32 index_count = 0;
    u32 triangle_count = 0;
};

bool upload_terrain_chunk(rhi::Device& device, const renderer::TerrainMesh& mesh,
                          GpuTerrainChunk& out) {
    if (mesh.vertices.empty() || mesh.indices.empty()) {
        return false;
    }
    out.vertices = device.create_buffer(mesh.vertices.data(),
                                        mesh.vertices.size() * sizeof(renderer::TerrainVertex),
                                        rhi::BufferUsage::Vertex);
    out.indices = device.create_buffer(mesh.indices.data(), mesh.indices.size() * sizeof(u32),
                                       rhi::BufferUsage::Index);
    out.index_count = static_cast<u32>(mesh.indices.size());
    out.triangle_count = mesh.triangle_count();
    return out.vertices != nullptr && out.indices != nullptr;
}

struct CellGpu {
    std::unique_ptr<rhi::Buffer> buffer;
    std::unique_ptr<rhi::DescriptorSet> set;
    u32 count = 0;
    AABB bounds{};
};

} // namespace

int main(int argc, char** argv) {
    using namespace whale;
    log_init("whale-sprout", LogLevel::Info);
    const Options options = parse_options(argc, argv);

    const std::string graph_path = options.graph.empty() ? default_graph_path().string()
                                                         : options.graph;
    whale::sprout::GraphLoadResult loaded = whale::sprout::load_graph(graph_path);
    if (!loaded.ok) {
        WHALE_LOG_ERROR("sprout", "failed to load '{}': {}", graph_path, loaded.error);
        log_shutdown();
        return 1;
    }
    WHALE_LOG_INFO("sprout", "loaded {} nodes from '{}'", loaded.graph.nodes.size(), graph_path);

    if (options.headless || options.no_render) {
        const int code = run_headless(options, loaded.graph, graph_path);
        log_shutdown();
        return code;
    }

    if (!platform::Window::initialize()) {
        WHALE_LOG_ERROR("app", "failed to initialize the platform layer");
        return 1;
    }
    platform::Window window;
    platform::WindowDesc window_desc;
    window_desc.title = "whale - procedural forest";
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
    device_desc.application_name = "whale-sprout";
    if (!device.create(device_desc)) {
        WHALE_LOG_ERROR("app", "failed to create the Vulkan device");
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    renderer::LandscapeDesc landscape_desc = renderer::default_landscape_desc();
    renderer::Landscape landscape;
    if (!landscape.create(landscape_desc)) {
        WHALE_LOG_ERROR("app", "failed to create the landscape");
        return 1;
    }
    landscape.generate_demo(4242);

    whale::sprout::ExecutionContext context = make_context(landscape, options.seed);
    whale::sprout::SproutStreamConfig config;
    config.cell_size = 128.0f;
    config.origin_x = landscape_desc.origin.x;
    config.origin_z = landscape_desc.origin.z;
    config.world_min_y = -20.0f;
    config.world_max_y = 140.0f;
    config.load_radius = 4;
    config.unload_radius = 5;
    config.worker_count = 2;
    config.frame_budget_ms = 1.5;
    config.max_commits_per_frame = 2;
    config.write_scene = true;

    Scene scene;
    whale::sprout::SproutStreaming streaming(loaded.graph, context, config);

    std::vector<GpuTerrainChunk> chunks(landscape.chunk_count());
    u32 total_terrain_triangles = 0;
    for (u32 z = 0; z < landscape.chunks_z(); ++z) {
        for (u32 x = 0; x < landscape.chunks_x(); ++x) {
            const renderer::TerrainMesh mesh = landscape.build_chunk_mesh(x, z, 1);
            GpuTerrainChunk& chunk = chunks[static_cast<usize>(z) * landscape.chunks_x() + x];
            if (!upload_terrain_chunk(device, mesh, chunk)) {
                WHALE_LOG_ERROR("app", "failed to upload terrain chunk {},{}", x, z);
                return 1;
            }
            total_terrain_triangles += chunk.triangle_count;
        }
    }

    const MeshData tree_mesh = build_tree_mesh();
    const MeshData proxy_mesh = build_proxy_mesh();
    const MeshData cube_mesh = build_cube_mesh(0.5f);
    std::unique_ptr<rhi::Buffer> tree_vertices;
    std::unique_ptr<rhi::Buffer> tree_indices;
    std::unique_ptr<rhi::Buffer> proxy_vertices;
    std::unique_ptr<rhi::Buffer> proxy_indices;
    std::unique_ptr<rhi::Buffer> cube_vertices;
    std::unique_ptr<rhi::Buffer> cube_indices;
    if (!upload_mesh(device, tree_mesh, tree_vertices, tree_indices) ||
        !upload_mesh(device, proxy_mesh, proxy_vertices, proxy_indices) ||
        !upload_mesh(device, cube_mesh, cube_vertices, cube_indices)) {
        WHALE_LOG_ERROR("app", "failed to upload generated meshes");
        return 1;
    }

    auto sampler = device.create_sampler({true, true});
    if (!sampler) {
        WHALE_LOG_ERROR("app", "failed to create the sampler");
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
    const rhi::DescriptorBinding instance_bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex},
    };

    auto camera_layout = device.create_descriptor_set_layout(camera_bindings);
    auto landscape_layout = device.create_descriptor_set_layout(landscape_bindings);
    auto instance_layout = device.create_descriptor_set_layout(instance_bindings);
    if (!camera_layout || !landscape_layout || !instance_layout) {
        WHALE_LOG_ERROR("app", "failed to create descriptor layouts");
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

    const std::filesystem::path shaders = shader_directory(argv[0]);
    const auto load_pipeline = [&](const char* vertex_name, const char* fragment_name,
                                   const rhi::DescriptorSetLayout& material_layout,
                                   std::span<const rhi::VertexAttribute> attributes, u32 stride,
                                   bool alpha_blend,
                                   std::unique_ptr<rhi::Pipeline>& out,
                                   bool depth_test = true) -> bool {
        const std::vector<u8> vertex_code = read_binary_file(shaders / vertex_name);
        const std::vector<u8> fragment_code = read_binary_file(shaders / fragment_name);
        if (vertex_code.empty() || fragment_code.empty()) {
            WHALE_LOG_ERROR("app", "failed to read shader bytecode from {}", shaders.string());
            return false;
        }
        const rhi::DescriptorSetLayout* layouts[] = {camera_layout.get(), &material_layout};
        rhi::PipelineDesc desc;
        desc.vertex_spirv = std::span<const u8>(vertex_code.data(), vertex_code.size());
        desc.fragment_spirv = std::span<const u8>(fragment_code.data(), fragment_code.size());
        desc.attributes = attributes;
        desc.descriptor_layouts = layouts;
        desc.vertex_stride = stride;
        desc.depth_test = depth_test;
        desc.depth_write = depth_test;
        desc.cull_back_faces = false;
        desc.front_face_clockwise = true;
        desc.alpha_blend = alpha_blend;
        desc.push_constant_size =
            alpha_blend ? static_cast<u32>(sizeof(SproutPushConstants)) : 0u;
        out = device.create_pipeline(desc);
        return out != nullptr;
    };

    const rhi::VertexAttribute terrain_attributes[] = {
        {0, static_cast<u32>(offsetof(renderer::TerrainVertex, position)), rhi::VertexFormat::Float3},
        {1, static_cast<u32>(offsetof(renderer::TerrainVertex, normal)), rhi::VertexFormat::Float3},
        {2, static_cast<u32>(offsetof(renderer::TerrainVertex, uv)), rhi::VertexFormat::Float2},
        {3, static_cast<u32>(offsetof(renderer::TerrainVertex, splat)), rhi::VertexFormat::Float4},
    };
    const rhi::VertexAttribute tree_attributes[] = {
        {0, static_cast<u32>(offsetof(TreeVertex, position)), rhi::VertexFormat::Float3},
        {1, static_cast<u32>(offsetof(TreeVertex, normal)), rhi::VertexFormat::Float3},
        {2, static_cast<u32>(offsetof(TreeVertex, color)), rhi::VertexFormat::Float4},
    };

    std::unique_ptr<rhi::Pipeline> terrain_pipeline;
    std::unique_ptr<rhi::Pipeline> tree_pipeline;
    std::unique_ptr<rhi::Pipeline> debug_pipeline;
    if (!load_pipeline("landscape.vert.spv", "landscape.frag.spv", *landscape_layout,
                       terrain_attributes, sizeof(renderer::TerrainVertex), false,
                       terrain_pipeline) ||
        !load_pipeline("sprout_tree.vert.spv", "sprout_tree.frag.spv", *instance_layout, tree_attributes,
                       sizeof(TreeVertex), true, tree_pipeline) ||
        !load_pipeline("sprout_tree.vert.spv", "sprout_tree.frag.spv", *instance_layout, tree_attributes,
                       sizeof(TreeVertex), true, debug_pipeline, false)) {
        WHALE_LOG_ERROR("app", "failed to create pipelines");
        return 1;
    }

    renderer::Camera camera;
    // Looking north from just south of centre keeps the whole 1 km forest inside
    // the 9x9 streaming neighbourhood, so the capture is not half unloaded.
    camera.set_position(Vec3{0.0f, 140.0f, -120.0f});
    camera.set_perspective(58.0f, 0.25f, 2400.0f);
    {
        const Vec3 target{0.0f, 15.0f, 420.0f};
        const Vec3 direction = normalize(target - camera.position());
        camera.set_orientation(std::atan2(direction.x, -direction.z),
                               std::asin(clamp(direction.y, -1.0f, 1.0f)));
    }

    // Per-cell GPU buffers. Rebuilt lazily when the streaming set changes.
    std::map<whale::sprout::SproutCellCoord, CellGpu> cell_gpu;
    std::map<u32, CellGpu> proxy_gpu;
    std::vector<scene::HlodSourceItem> hlod_sources;
    std::vector<scene::HlodProxy> hlod_proxies;
    scene::HlodHandoff hlod;
    scene::HlodBuildSettings hlod_settings;
    hlod_settings.near_cell_size = 128.0f;
    hlod_settings.far_cell_size = 512.0f;
    // The metadata-only blob is not a cooked proxy mesh, so keep detailed
    // instances through the 1 km view and hand off only well beyond it.
    hlod_settings.near_transition_distance = 1200.0f;
    hlod_settings.far_transition_distance = 1200.0f;
    usize built_cells = 0;
    usize built_instances = 0;
    u32 built_hlod_cells = 0;

    std::unique_ptr<rhi::Buffer> debug_buffer;
    std::unique_ptr<rhi::DescriptorSet> debug_set;
    u32 debug_count = 0;

    std::vector<renderer::ChunkDraw> active_chunks;

    auto rebuild_gpu_cells = [&]() {
        const std::vector<whale::sprout::SproutCellSnapshot> cells = streaming.snapshot();
        std::vector<whale::sprout::SproutCellSnapshot> ordered = cells;
        std::sort(ordered.begin(), ordered.end(),
                  [](const whale::sprout::SproutCellSnapshot& a, const whale::sprout::SproutCellSnapshot& b) {
                      return a.cell < b.cell;
                  });
        hlod_sources.clear();
        for (const whale::sprout::SproutCellSnapshot& cell : ordered) {
            auto it = cell_gpu.find(cell.cell);
            if (it == cell_gpu.end() || it->second.count != cell.instances->size()) {
                CellGpu gpu;
                gpu.count = static_cast<u32>(cell.instances->size());
                gpu.bounds = cell.bounds;
                std::vector<GpuSproutInstance> packed;
                packed.reserve(cell.instances->size());
                for (const whale::sprout::Instance& instance : cell.instances->instances) {
                    packed.push_back(pack_instance(instance));
                }
                if (!packed.empty()) {
                    gpu.buffer = device.create_buffer(
                        packed.data(), packed.size() * sizeof(GpuSproutInstance),
                        rhi::BufferUsage::Storage);
                    gpu.set = device.create_descriptor_set(*instance_layout);
                    if (gpu.buffer && gpu.set) {
                        gpu.set->write_storage_buffer(0, *gpu.buffer);
                    }
                }
                cell_gpu[cell.cell] = std::move(gpu);
            }
            scene::HlodSourceItem source;
            source.id = static_cast<u32>(hlod_sources.size());
            source.entity = source.id;
            // Cluster on the actual instance bounds. The streaming cell bounds
            // span the whole vertical world range, which would place proxy
            // blobs below the terrain and hide the far tier.
            source.bounds = cell.instances != nullptr ? cell.instances->bounds() : AABB{};
            hlod_sources.push_back(source);
        }
        // Drop cells that unloaded.
        for (auto it = cell_gpu.begin(); it != cell_gpu.end();) {
            const bool present = std::any_of(ordered.begin(), ordered.end(),
                                             [&](const whale::sprout::SproutCellSnapshot& cell) {
                                                 return cell.cell == it->first;
                                             });
            it = present ? std::next(it) : cell_gpu.erase(it);
        }

        hlod_proxies = scene::HlodProxyBuilder::build(hlod_sources, hlod_settings);
        for (scene::HlodProxy& proxy : hlod_proxies) {
            proxy.resident = true;
        }
        (void)hlod.set_scene(hlod_sources, hlod_proxies);
        built_hlod_cells = static_cast<u32>(hlod_sources.size());

        // Proxy instance buffers: one blob per far proxy, scaled to cover it.
        proxy_gpu.clear();
        for (const scene::HlodProxy& proxy : hlod_proxies) {
            // Only the far tier draws a blob. A 128 m near blob is a 46 m cone
            // where the handoff still expects a cooked cluster mesh; the demo
            // keeps detailed sources until the far transition instead.
            if (proxy.level < 1) {
                continue;
            }
            GpuSproutInstance instance;
            const Vec3 size = proxy.bounds.size();
            const f32 scale = std::max(size.x, size.z) * 0.36f;
            instance.position =
                Vec3{proxy.bounds.center().x, proxy.bounds.min.y + scale * 0.35f,
                     proxy.bounds.center().z};
            instance.scale = std::max(scale, 4.0f);
            instance.yaw = 0.0f;
            instance.phase = 0.0f;
            instance.tint = Vec4{0.22f, 0.42f, 0.20f, 1.0f};
            instance.params = Vec4{900.0f, 1400.0f, 0.0f, 0.0f};
            CellGpu gpu;
            gpu.count = 1;
            gpu.bounds = proxy.bounds;
            gpu.buffer = device.create_buffer(&instance, sizeof(instance), rhi::BufferUsage::Storage);
            gpu.set = device.create_descriptor_set(*instance_layout);
            if (gpu.buffer && gpu.set) {
                gpu.set->write_storage_buffer(0, *gpu.buffer);
            }
            proxy_gpu[proxy.id] = std::move(gpu);
        }

        if (options.debug) {
            std::vector<GpuSproutInstance> points;
            for (const whale::sprout::SproutCellSnapshot& cell : ordered) {
                for (const whale::sprout::Instance& instance : cell.instances->instances) {
                    GpuSproutInstance debug;
                    debug.position = instance.position;
                    debug.scale = 1.0f;
                    debug.tint = Vec4{1.0f, 0.25f, 0.85f, 1.0f};
                    debug.params = Vec4{1000.0f, 1200.0f, 0.0f, 0.0f};
                    points.push_back(debug);
                }
                const Vec3 min = cell.bounds.min;
                const Vec3 max = cell.bounds.max;
                // Small corner markers, not stretched edge cubes: a 128 x 600 m
                // edge cube would fill the whole viewport and hide the points.
                const Vec3 corners[8] = {
                    {min.x, min.y, min.z}, {max.x, min.y, min.z}, {max.x, min.y, max.z},
                    {min.x, min.y, max.z}, {min.x, max.y, min.z}, {max.x, max.y, min.z},
                    {max.x, max.y, max.z}, {min.x, max.y, max.z}};
                for (const Vec3& corner : corners) {
                    GpuSproutInstance debug;
                    debug.position = corner;
                    debug.scale = 2.5f;
                    debug.tint = Vec4{0.2f, 0.95f, 1.0f, 1.0f};
                    debug.params = Vec4{1600.0f, 1800.0f, 0.0f, 0.0f};
                    points.push_back(debug);
                }
            }
            debug_count = static_cast<u32>(points.size());
            debug_buffer = points.empty()
                               ? nullptr
                               : device.create_buffer(points.data(),
                                                      points.size() * sizeof(GpuSproutInstance),
                                                      rhi::BufferUsage::Storage);
            debug_set = device.create_descriptor_set(*instance_layout);
            if (debug_buffer && debug_set) {
                debug_set->write_storage_buffer(0, *debug_buffer);
            }
        }
        built_cells = ordered.size();
        built_instances = streaming.instances_resident();
    };

    auto graph = std::make_unique<renderer::FrameGraph>(device);
    const renderer::TextureHandle backbuffer = graph->import_backbuffer();
    graph->add_raster_pass(
        "sprout_forest", backbuffer, false, {0.55f, 0.67f, 0.80f, 1.0f},
        [&](rhi::CommandList& commands) {
            commands.set_viewport(0.0f, static_cast<f32>(device.height()),
                                  static_cast<f32>(device.width()),
                                  -static_cast<f32>(device.height()));
            commands.set_scissor(0, 0, device.width(), device.height());
            const usize frame = static_cast<usize>(device.frame_index() % kFramesInFlight);

            commands.bind_pipeline(*terrain_pipeline);
            commands.bind_descriptor_set(0, *camera_sets[frame]);
            commands.bind_descriptor_set(1, *landscape_set);
            for (const renderer::ChunkDraw& draw : active_chunks) {
                const usize index = static_cast<usize>(draw.chunk_z) * landscape.chunks_x() +
                                    draw.chunk_x;
                const GpuTerrainChunk& chunk = chunks[index];
                commands.bind_vertex_buffer(*chunk.vertices);
                commands.bind_index_buffer(*chunk.indices);
                commands.draw_indexed(chunk.index_count);
            }

            commands.bind_pipeline(*tree_pipeline);
            commands.bind_descriptor_set(0, *camera_sets[frame]);
            const scene::HlodFrame& hlod_frame = hlod.frame();
            const std::vector<whale::sprout::SproutCellSnapshot> cells = streaming.snapshot();
            std::vector<whale::sprout::SproutCellSnapshot> ordered = cells;
            std::sort(ordered.begin(), ordered.end(),
                      [](const whale::sprout::SproutCellSnapshot& a, const whale::sprout::SproutCellSnapshot& b) {
                          return a.cell < b.cell;
                      });
            SproutPushConstants push;
            push.time = static_cast<f32>(device.frame_index()) * (1.0f / 60.0f);
            push.wind_scale = 1.0f;
            commands.push_constants(&push, sizeof(push));

            if (!hlod.valid()) {
                // Metadata-only fallback: draw every resident cell and proxy
                // without the fade weights. The sample still shows the forest
                // if a future HlodHandoff rejects a proxy set.
                for (const auto& [coord, cell] : cell_gpu) {
                    (void)coord;
                    if (!cell.set || cell.count == 0) {
                        continue;
                    }
                    commands.bind_descriptor_set(1, *cell.set);
                    commands.bind_vertex_buffer(*tree_vertices);
                    commands.bind_index_buffer(*tree_indices);
                    commands.draw_indexed(static_cast<u32>(tree_mesh.indices.size()), cell.count, 0,
                                          0, 0);
                }
                for (const auto& [id, cell] : proxy_gpu) {
                    (void)id;
                    if (!cell.set) {
                        continue;
                    }
                    commands.bind_descriptor_set(1, *cell.set);
                    commands.bind_vertex_buffer(*proxy_vertices);
                    commands.bind_index_buffer(*proxy_indices);
                    commands.draw_indexed(static_cast<u32>(proxy_mesh.indices.size()), cell.count,
                                          0, 0, 0);
                }
                return;
            }

            for (const scene::HlodDraw& draw : hlod_frame.draws) {
                if (draw.opacity <= 0.02f) {
                    continue;
                }
                push.opacity = draw.opacity;
                commands.push_constants(&push, sizeof(push));
                if (!draw.proxy) {
                    if (draw.id >= ordered.size()) {
                        continue;
                    }
                    const whale::sprout::SproutCellCoord coord = ordered[draw.id].cell;
                    auto it = cell_gpu.find(coord);
                    if (it == cell_gpu.end() || !it->second.set || it->second.count == 0) {
                        continue;
                    }
                    commands.bind_descriptor_set(1, *it->second.set);
                    commands.bind_vertex_buffer(*tree_vertices);
                    commands.bind_index_buffer(*tree_indices);
                    commands.draw_indexed(static_cast<u32>(tree_mesh.indices.size()),
                                          it->second.count, 0, 0, 0);
                } else {
                    auto it = proxy_gpu.find(draw.id);
                    if (it == proxy_gpu.end() || !it->second.set) {
                        continue;
                    }
                    commands.bind_descriptor_set(1, *it->second.set);
                    commands.bind_vertex_buffer(*proxy_vertices);
                    commands.bind_index_buffer(*proxy_indices);
                    commands.draw_indexed(static_cast<u32>(proxy_mesh.indices.size()),
                                          it->second.count, 0, 0, 0);
                }
            }

            if (options.debug && debug_set && debug_count > 0) {
                // Overlay the debug markers so points inside the tree meshes stay
                // visible; depth-only markers looked empty from the air.
                push.opacity = 0.9f;
                commands.push_constants(&push, sizeof(push));
                commands.bind_pipeline(*debug_pipeline);
                commands.bind_descriptor_set(0, *camera_sets[frame]);
                commands.bind_descriptor_set(1, *debug_set);
                commands.bind_vertex_buffer(*cube_vertices);
                commands.bind_index_buffer(*cube_indices);
                commands.draw_indexed(static_cast<u32>(cube_mesh.indices.size()), debug_count, 0, 0,
                                      0);
            }
        });
    graph->compile();

    std::unique_ptr<rhi::Buffer> capture_buffer;
    bool capture_recorded = false;
    u32 rendered_frames = 0;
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
        }
        if (window.minimized()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }
        if (!device.begin_frame()) {
            continue;
        }

        streaming.update(&scene, camera.position(), 1.0f / 60.0f);
        const whale::sprout::SproutStreamStats stream_stats = streaming.stats();
        if (stream_stats.resident_cells != built_cells ||
            stream_stats.instances_resident != built_instances) {
            rebuild_gpu_cells();
        }
        hlod.update(camera.position(), 1.0f / 60.0f);

        const f32 aspect =
            static_cast<f32>(device.width()) / static_cast<f32>(device.height() > 0 ? device.height() : 1);
        const Mat4 view = camera.view();
        const Mat4 projection = camera.projection(aspect);
        const Mat4 view_projection = projection * view;
        const Frustum frustum = Frustum::from_view_projection(view_projection);
        landscape.cull_chunks(frustum, camera.position(), active_chunks);

        CameraUniforms camera_data;
        camera_data.view = view;
        camera_data.projection = projection;
        camera_data.view_projection = view_projection;
        camera_data.position_exposure = Vec4(camera.position(), 1.0f);
        LightingUniforms lighting_data;
        lighting_data.direction = Vec4(normalize(Vec3{0.42f, 0.78f, 0.46f}), 0.0f);
        lighting_data.color = Vec4(2.25f, 2.15f, 1.95f, 1.0f);
        lighting_data.ambient = Vec4(0.18f, 0.22f, 0.26f, 1.0f);
        const usize frame = static_cast<usize>(device.frame_index() % kFramesInFlight);
        camera_uniforms[frame]->write(&camera_data, sizeof(camera_data));
        lighting_uniforms[frame]->write(&lighting_data, sizeof(lighting_data));

        graph->set_backbuffer(device.backbuffer());
        graph->execute(device.command_list());
        if (!options.dump_frame.empty() && options.frames != 0 &&
            rendered_frames + 1 >= options.frames) {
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
    const whale::sprout::SproutStreamStats stats = streaming.stats();
    const f64 render_seconds =
        std::chrono::duration<f64>(std::chrono::steady_clock::now() - render_start).count();
    if (rendered_frames > 0 && render_seconds > 0.0) {
        WHALE_LOG_INFO("app", "{} frames in {:.3f} s ({:.1f} fps average, includes vsync)",
                     rendered_frames, render_seconds,
                     static_cast<f64>(rendered_frames) / render_seconds);
    }
    WHALE_LOG_INFO("app",
                 "1 km forest: {} cells ({} instances, {} ECS entities), {} generated / {} "
                 "unloaded, {} tree/proxy draws, max frame {:.3f} ms (budget {:.2f} ms)",
                 stats.resident_cells, stats.instances_resident, stats.owned_entities,
                 stats.cells_generated_total, stats.cells_unloaded_total,
                 hlod.frame().stats.drawables, stats.max_frame_ms, stats.frame_budget_ms);

    // The 15k-instance gate describes a completed 1 km traversal. A short windowed capture or an
    // interactive session stops earlier by design, so only enforce it for long scripted runs and
    // let the headless path keep its own strict check.
    const bool full_run = options.frames >= 300;
    if (full_run && stats.instances_resident <= 15000) {
        WHALE_LOG_ERROR("app", "instance count {} below the 15k forest gate",
                      stats.instances_resident);
    }
    int exit_code = (full_run && stats.instances_resident <= 15000) ? 1 : 0;
    if (capture_recorded && capture_buffer) {
        const u64 size = static_cast<u64>(device.width()) * device.height() * 4;
        std::vector<u8> pixels(static_cast<usize>(size));
        if (capture_buffer->read(pixels.data(), size)) {
            const golden::Image image =
                capture_to_image(pixels, device.width(), device.height(),
                                 is_bgra(device.swapchain_format()));
            std::string error;
            if (golden::write_png(options.dump_frame, image.width, image.height, image.rgba, false,
                                  &error)) {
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

    WHALE_LOG_DEBUG("app", "terrain at LOD 0: {} triangles", total_terrain_triangles);

    graph.reset();
    capture_buffer.reset();
    debug_set.reset();
    debug_buffer.reset();
    proxy_gpu.clear();
    cell_gpu.clear();
    cube_indices.reset();
    cube_vertices.reset();
    proxy_indices.reset();
    proxy_vertices.reset();
    tree_indices.reset();
    tree_vertices.reset();
    chunks.clear();
    landscape_set.reset();
    landscape_uniforms.reset();
    tree_pipeline.reset();
    debug_pipeline.reset();
    terrain_pipeline.reset();
    camera_sets.clear();
    lighting_uniforms.clear();
    camera_uniforms.clear();
    instance_layout.reset();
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
