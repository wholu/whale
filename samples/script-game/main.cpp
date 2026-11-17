// whale_script_game: M17.3 gameplay scripting sample.
//
// A window with a spinning cube. The scene owns the entity, TransformComponent,
// NameComponent, and SpinnerComponent; a managed GameBehaviour mutates the
// transform through generated accessors. The sample watches the script assembly
// and swaps generations at a frame boundary without recreating the entity.

#include "whale/core/Log.h"
#include "whale/math/Mat4.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"
#include "whale/platform/Window.h"
#include "whale/renderer/Camera.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Mesh.h"
#include "whale/rhi/Device.h"
#include "whale/scene/Scene.h"
#include "whale/scripting/gameplay/GameplayRuntime.h"
#include "whale/scripting/gameplay/GameplayTypes.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

#ifndef WHALE_SCRIPT_GAME_MANAGED_DIR
#error "WHALE_SCRIPT_GAME_MANAGED_DIR must point at the built managed directory"
#endif

#ifndef WHALE_SCRIPT_GAME_SCRIPT
#error "WHALE_SCRIPT_GAME_SCRIPT must point at ScriptGame.dll"
#endif

#ifndef WHALE_SCRIPT_GAME_SHADERS
#error "WHALE_SCRIPT_GAME_SHADERS must point at the compiled shader directory"
#endif

namespace {

constexpr whale::u32 kFramesInFlight = 2;

struct Options {
    whale::u32 frames = 0;
    bool headless = false;
    bool validation = whale::kDebugBuild;
    bool reload = true;
    std::filesystem::path script = WHALE_SCRIPT_GAME_SCRIPT;
    std::string type = "ScriptGame.SpinBehaviour, ScriptGame";
};

Options parse_options(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        if (std::strcmp(argv[index], "--frames") == 0 && index + 1 < argc) {
            options.frames = static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--headless") == 0) {
            options.headless = true;
        } else if (std::strcmp(argv[index], "--validation") == 0) {
            options.validation = true;
        } else if (std::strcmp(argv[index], "--no-validation") == 0) {
            options.validation = false;
        } else if (std::strcmp(argv[index], "--no-reload") == 0) {
            options.reload = false;
        } else if (std::strcmp(argv[index], "--script") == 0 && index + 1 < argc) {
            options.script = argv[++index];
        } else if (std::strcmp(argv[index], "--type") == 0 && index + 1 < argc) {
            options.type = argv[++index];
        } else if (std::strcmp(argv[index], "--help") == 0) {
            std::printf("usage: whale_script_game [--frames N] [--headless] [--validation|--no-validation] "
                        "[--script <assembly>] [--type <type>] [--no-reload]\n");
        }
    }
    return options;
}

struct CameraUniforms {
    alignas(16) whale::Mat4 view;
    alignas(16) whale::Mat4 projection;
    alignas(16) whale::Mat4 view_projection;
    alignas(16) whale::Vec4 position;
};

struct LightingUniforms {
    alignas(16) whale::Vec4 direction;
    alignas(16) whale::Vec4 color;
    alignas(16) whale::Vec4 ambient;
};

struct MaterialUniforms {
    alignas(16) whale::Mat4 model;
    alignas(16) whale::Vec4 base_color;
    alignas(16) whale::Vec4 params;
};

static_assert(sizeof(CameraUniforms) == 208);
static_assert(sizeof(LightingUniforms) == 48);
static_assert(sizeof(MaterialUniforms) == 96);

std::vector<whale::u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<whale::u8> data(static_cast<std::size_t>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

struct CubeMesh {
    std::vector<whale::renderer::MeshVertex> vertices;
    std::vector<whale::u32> indices;
};

CubeMesh make_cube() {
    using whale::Vec2;
    using whale::Vec3;
    using whale::Vec4;
    using whale::renderer::MeshVertex;

    const Vec3 normals[6] = {{0, 0, 1}, {0, 0, -1}, {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}};
    const Vec3 corners[6][4] = {
        {{-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}},
        {{1, -1, -1}, {-1, -1, -1}, {-1, 1, -1}, {1, 1, -1}},
        {{1, -1, 1}, {1, -1, -1}, {1, 1, -1}, {1, 1, 1}},
        {{-1, -1, -1}, {-1, -1, 1}, {-1, 1, 1}, {-1, 1, -1}},
        {{-1, 1, 1}, {1, 1, 1}, {1, 1, -1}, {-1, 1, -1}},
        {{-1, -1, -1}, {1, -1, -1}, {1, -1, 1}, {-1, -1, 1}},
    };
    const Vec2 uvs[4] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};

    CubeMesh cube;
    cube.vertices.reserve(24);
    cube.indices.reserve(36);
    const whale::u32 base = 0;
    for (whale::u32 face = 0; face < 6; ++face) {
        for (whale::u32 corner = 0; corner < 4; ++corner) {
            MeshVertex vertex;
            vertex.position = corners[face][corner];
            vertex.normal = normals[face];
            vertex.uv = uvs[corner];
            vertex.tangent = Vec4(1.0f, 0.0f, 0.0f, 1.0f);
            cube.vertices.push_back(vertex);
        }
        const whale::u32 offset = base + face * 4;
        cube.indices.insert(cube.indices.end(),
                            {offset + 0, offset + 1, offset + 2, offset + 0, offset + 2, offset + 3});
    }
    return cube;
}

} // namespace

int main(int argc, char** argv) {
    using namespace whale;

    log_init("whale-script-game", LogLevel::Info);
    const Options options = parse_options(argc, argv);

    Scene scene;
    const Entity entity = scene.create_with_transform();
    scene.transforms().set_local(entity, Vec3{0.0f, 0.0f, 0.0f}, Quat::identity(), Vec3{1.0f, 1.0f, 1.0f});
    auto& name = scene.registry().emplace<NameComponent>(entity);
    name.name = "SpinnerCube";
    auto& spinner = scene.registry().emplace<gameplay::SpinnerComponent>(entity);
    spinner.speed = 1.0f;
    spinner.enabled = true;
    scene.transforms().resolve_all();

    const std::filesystem::path managed_dir = WHALE_SCRIPT_GAME_MANAGED_DIR;
    gameplay::GameplayRuntimeConfig runtime_config;
    runtime_config.bootstrap_assembly = managed_dir / "Whale.Gameplay.dll";
    runtime_config.runtime_config = managed_dir / "Whale.Gameplay.runtimeconfig.json";
    runtime_config.script_assembly = options.script;
    runtime_config.script_type = options.type;
    runtime_config.watch_script = options.reload;

    gameplay::GameplayRuntime gameplay(scene);
    std::string error;
    if (!gameplay.initialize(runtime_config, error)) {
        WHALE_LOG_ERROR("app", "{}", error);
        log_shutdown();
        return 1;
    }
    if (!gameplay.attach(entity, error) ||
        !gameplay.load_script(options.script, options.type, error)) {
        WHALE_LOG_ERROR("app", "{}", error);
        log_shutdown();
        return 1;
    }
    WHALE_LOG_INFO("app", "script active: {}", gameplay.active_version());

    if (!platform::Window::initialize()) {
        WHALE_LOG_ERROR("app", "failed to initialize the platform layer");
        log_shutdown();
        return 1;
    }

    platform::Window window;
    platform::WindowDesc window_desc;
    window_desc.title = "whale - script game";
    window_desc.width = 1280;
    window_desc.height = 720;
    window_desc.resizable = !options.headless;
    // This base predates WindowDesc::hidden (M25). Headless still means "run a
    // fixed frame count without user interaction"; the Vulkan surface is real,
    // so validation covers the same path as a visible window.
    if (!window.create(window_desc)) {
        WHALE_LOG_ERROR("app", "failed to create the window");
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    rhi::Device device;
    rhi::DeviceDesc device_desc;
    device_desc.window_handle = window.native_handle();
    device_desc.width = window.width();
    device_desc.height = window.height();
    device_desc.enable_validation = options.validation;
    device_desc.application_name = "whale-script-game";
    if (!device.create(device_desc)) {
        WHALE_LOG_ERROR("app", "failed to create the Vulkan device");
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    const CubeMesh cube = make_cube();
    renderer::Mesh mesh;
    const renderer::Submesh submesh{0, static_cast<u32>(cube.indices.size()), 0};
    if (!mesh.create(device, cube.vertices, cube.indices, std::span<const renderer::Submesh>(&submesh, 1))) {
        WHALE_LOG_ERROR("app", "failed to upload the cube mesh");
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    auto sampler = device.create_sampler({true, true});
    rhi::TextureDesc white_desc;
    white_desc.width = 1;
    white_desc.height = 1;
    white_desc.format = rhi::TextureFormat::Rgba8Srgb;
    white_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    white_desc.name = "white";
    auto white_texture = device.create_texture(white_desc);
    const u8 white_pixel[4] = {255, 255, 255, 255};
    if (!sampler || !white_texture || !device.upload_texture(*white_texture, white_pixel, sizeof(white_pixel))) {
        WHALE_LOG_ERROR("app", "failed to create the fallback material resources");
        mesh.destroy();
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    static const rhi::DescriptorBinding camera_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding material_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };

    auto camera_layout = device.create_descriptor_set_layout(camera_bindings);
    auto material_layout = device.create_descriptor_set_layout(material_bindings);
    if (!camera_layout || !material_layout) {
        WHALE_LOG_ERROR("app", "failed to create descriptor set layouts");
        mesh.destroy();
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    struct FrameResources {
        std::unique_ptr<rhi::Buffer> camera;
        std::unique_ptr<rhi::Buffer> lighting;
        std::unique_ptr<rhi::Buffer> material;
        std::unique_ptr<rhi::DescriptorSet> camera_set;
        std::unique_ptr<rhi::DescriptorSet> material_set;
    };
    std::vector<FrameResources> frames(kFramesInFlight);
    for (FrameResources& frame : frames) {
        frame.camera = device.create_buffer(nullptr, sizeof(CameraUniforms), rhi::BufferUsage::Uniform);
        frame.lighting = device.create_buffer(nullptr, sizeof(LightingUniforms), rhi::BufferUsage::Uniform);
        frame.material = device.create_buffer(nullptr, sizeof(MaterialUniforms), rhi::BufferUsage::Uniform);
        frame.camera_set = device.create_descriptor_set(*camera_layout);
        frame.material_set = device.create_descriptor_set(*material_layout);
        if (!frame.camera || !frame.lighting || !frame.material || !frame.camera_set || !frame.material_set) {
            WHALE_LOG_ERROR("app", "failed to create per-frame uniform resources");
            return 1;
        }
        frame.camera_set->write_uniform_buffer(0, *frame.camera, sizeof(CameraUniforms));
        frame.camera_set->write_uniform_buffer(1, *frame.lighting, sizeof(LightingUniforms));
        frame.material_set->write_uniform_buffer(0, *frame.material, sizeof(MaterialUniforms));
        frame.material_set->write_combined_image_sampler(1, *white_texture, *sampler);
    }

    const std::filesystem::path shader_dir = WHALE_SCRIPT_GAME_SHADERS;
    const std::vector<u8> vertex_code = read_binary_file(shader_dir / "mesh.vert.spv");
    const std::vector<u8> fragment_code = read_binary_file(shader_dir / "mesh.frag.spv");
    if (vertex_code.empty() || fragment_code.empty()) {
        WHALE_LOG_ERROR("app", "failed to read mesh shaders from '{}'", shader_dir.string());
        return 1;
    }

    static const rhi::VertexAttribute attributes[] = {
        {0, static_cast<u32>(offsetof(renderer::MeshVertex, position)), rhi::VertexFormat::Float3},
        {1, static_cast<u32>(offsetof(renderer::MeshVertex, normal)), rhi::VertexFormat::Float3},
        {2, static_cast<u32>(offsetof(renderer::MeshVertex, uv)), rhi::VertexFormat::Float2},
    };
    std::vector<const rhi::DescriptorSetLayout*> descriptor_layouts = {camera_layout.get(),
                                                                       material_layout.get()};
    rhi::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_spirv = std::span<const u8>(vertex_code.data(), vertex_code.size());
    pipeline_desc.fragment_spirv = std::span<const u8>(fragment_code.data(), fragment_code.size());
    pipeline_desc.attributes = attributes;
    pipeline_desc.descriptor_layouts = descriptor_layouts;
    pipeline_desc.vertex_stride = static_cast<u32>(sizeof(renderer::MeshVertex));
    pipeline_desc.depth_test = true;
    pipeline_desc.depth_write = true;
    pipeline_desc.cull_back_faces = true;
    pipeline_desc.front_face_clockwise = true;
    auto pipeline = device.create_pipeline(pipeline_desc);
    if (!pipeline) {
        WHALE_LOG_ERROR("app", "failed to create the mesh pipeline");
        return 1;
    }

    renderer::Camera camera;
    camera.set_position({0.0f, 0.9f, 4.0f});
    camera.set_orientation(0.0f, -0.12f);

    std::unique_ptr<renderer::FrameGraph> graph;
    bool graph_dirty = true;
    const auto build_graph = [&]() {
        auto next = std::make_unique<renderer::FrameGraph>(device);
        const renderer::TextureHandle backbuffer = next->import_backbuffer();
        next->add_raster_pass(
            "script_cube", backbuffer, false, {0.045f, 0.055f, 0.075f, 1.0f},
            [&device, &pipeline, &mesh, &frames](rhi::CommandList& commands) {
                if (!pipeline) {
                    return;
                }
                commands.bind_pipeline(*pipeline);
                commands.set_viewport(0.0f, static_cast<f32>(device.height()),
                                      static_cast<f32>(device.width()), -static_cast<f32>(device.height()));
                commands.set_scissor(0, 0, device.width(), device.height());
                const usize frame = static_cast<usize>(device.frame_index() % kFramesInFlight);
                commands.bind_descriptor_set(0, *frames[frame].camera_set);
                commands.bind_descriptor_set(1, *frames[frame].material_set);
                mesh.bind(commands);
                mesh.draw(commands, 0);
            });
        next->compile();
        if (graph) {
            device.wait_idle();
        }
        graph = std::move(next);
    };

    const auto start = std::chrono::steady_clock::now();
    auto previous_time = start;
    u32 rendered_frames = 0;

    while (!window.should_close()) {
        window.poll_events();
        if (window.should_close()) {
            break;
        }

        u32 width = 0;
        u32 height = 0;
        if (window.consume_resize(width, height)) {
            device.resize(width, height);
            graph_dirty = true;
        }
        if (window.minimized()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }

        const auto now = std::chrono::steady_clock::now();
        const f32 delta_time =
            std::min(static_cast<f32>(std::chrono::duration<f64>(now - previous_time).count()), 0.1f);
        previous_time = now;

        if (options.reload) {
            std::string reload_error;
            if (!gameplay.poll_reload(reload_error) && !reload_error.empty()) {
                WHALE_LOG_WARN("app", "script reload failed: {}", reload_error);
            }
        }
        if (!gameplay.update(delta_time, error)) {
            WHALE_LOG_ERROR("app", "script update failed: {}", error);
            break;
        }
        scene.transforms().resolve_dirty();

        if (device.begin_frame()) {
            if (graph_dirty) {
                build_graph();
                graph_dirty = false;
            }

            const f32 aspect = static_cast<f32>(device.width()) /
                               static_cast<f32>(device.height() > 0 ? device.height() : 1);
            const usize frame = static_cast<usize>(device.frame_index() % kFramesInFlight);

            CameraUniforms camera_data{};
            camera_data.view = camera.view();
            camera_data.projection = camera.projection(aspect);
            camera_data.view_projection = camera.projection(aspect) * camera_data.view;
            camera_data.position = Vec4(camera.position(), 1.0f);

            LightingUniforms lighting_data{};
            lighting_data.direction = Vec4(normalize(Vec3{0.45f, 0.8f, 0.35f}), 0.0f);
            lighting_data.color = Vec4(2.4f, 2.25f, 2.0f, 1.0f);
            lighting_data.ambient = Vec4(0.10f, 0.12f, 0.15f, 1.0f);

            MaterialUniforms material_data{};
            material_data.model = scene.transforms().world_matrix(entity);
            material_data.base_color = Vec4(0.82f, 0.52f, 0.22f, 1.0f);
            material_data.params = Vec4(0.1f, 0.55f, 0.0f, 1.0f);

            frames[frame].camera->write(&camera_data, sizeof(camera_data));
            frames[frame].lighting->write(&lighting_data, sizeof(lighting_data));
            frames[frame].material->write(&material_data, sizeof(material_data));

            graph->set_backbuffer(device.backbuffer());
            graph->execute(device.command_list());
            device.end_frame();
            ++rendered_frames;
        }

        if (options.frames != 0 && rendered_frames >= options.frames) {
            break;
        }
    }

    device.wait_idle();
    const f64 elapsed = std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
    WHALE_LOG_INFO("app", "rendered {} frames in {:.2f}s ({} generation)", rendered_frames, elapsed,
                 gameplay.generation());
    if (!gameplay.reload_log().empty()) {
        for (const std::string& line : gameplay.reload_log()) {
            WHALE_LOG_INFO("app", "{}", line);
        }
    }

    frames.clear();
    pipeline.reset();
    material_layout.reset();
    camera_layout.reset();
    white_texture.reset();
    sampler.reset();
    mesh.destroy();
    graph.reset();
    device.destroy();
    window.destroy();
    platform::Window::shutdown();
    log_shutdown();
    return rendered_frames == 0 && options.frames != 0 ? 1 : 0;
}
