#include "whale/asset/Gltf.h"
#include "whale/asset/Image.h"
#include "whale/core/Log.h"
#include "whale/math/Mat4.h"
#include "whale/math/Math.h"
#include "whale/math/Vec.h"
#include "whale/platform/Window.h"
#include "whale/renderer/Camera.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Mesh.h"
#include "whale/rhi/Device.h"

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

namespace {

constexpr whale::u32 kFramesInFlight = 2;

struct Options {
    whale::u32 frames = 0;
    bool validation = whale::kDebugBuild;
    bool resize_stress = false;
    bool force_render_pass = false;
};

Options parse_options(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        if (std::strcmp(argv[index], "--frames") == 0 && index + 1 < argc) {
            options.frames = static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--no-validation") == 0) {
            options.validation = false;
        } else if (std::strcmp(argv[index], "--validation") == 0) {
            options.validation = true;
        } else if (std::strcmp(argv[index], "--resize-stress") == 0) {
            options.resize_stress = true;
        } else if (std::strcmp(argv[index], "--no-dynamic") == 0) {
            options.force_render_pass = true;
        } else if (std::strcmp(argv[index], "--help") == 0) {
            std::printf("usage: whale_mesh [--frames N] [--validation|--no-validation] "
                        "[--resize-stress] [--no-dynamic]\n");
        }
    }
    return options;
}

// std140-compatible layouts shared with samples/mesh/shaders/mesh.*.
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

static_assert(sizeof(CameraUniforms) == 208, "Camera UBO must match std140 layout");
static_assert(sizeof(LightingUniforms) == 48, "Lighting UBO must match std140 layout");
static_assert(sizeof(MaterialUniforms) == 96, "Material UBO must match std140 layout");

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

std::filesystem::file_time_type modification_time(const std::filesystem::path& path) {
    std::error_code error;
    const auto time = std::filesystem::last_write_time(path, error);
    return error ? std::filesystem::file_time_type{} : time;
}

struct LoadedMaterial {
    std::unique_ptr<whale::rhi::Buffer> uniforms;
    std::unique_ptr<whale::rhi::Texture> texture;
    std::unique_ptr<whale::rhi::DescriptorSet> set;
};

struct AssetPaths {
    std::filesystem::path directory;
    std::filesystem::path gltf;
    std::filesystem::path shaders;
};

AssetPaths resolve_paths(const char* executable) {
    const std::filesystem::path executable_directory = std::filesystem::path(executable).parent_path();

    AssetPaths paths;
    paths.directory = executable_directory / "assets";
    if (!std::filesystem::exists(paths.directory / "cube.gltf")) {
#if defined(WHALE_M4_ASSET_DIR)
        paths.directory = WHALE_M4_ASSET_DIR;
#endif
    }
    paths.gltf = paths.directory / "cube.gltf";
    paths.shaders = executable_directory / "shaders";
    return paths;
}

} // namespace

int main(int argc, char** argv) {
    using namespace whale;

    log_init("whale-mesh", LogLevel::Info);
    const Options options = parse_options(argc, argv);
    const AssetPaths paths = resolve_paths(argv[0]);

    if (!platform::Window::initialize()) {
        WHALE_LOG_ERROR("app", "failed to initialize the platform layer");
        return 1;
    }

    platform::Window window;
    platform::WindowDesc window_desc;
    window_desc.title = "whale - mesh";
    window_desc.width = 1280;
    window_desc.height = 720;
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
    device_desc.force_render_pass = options.force_render_pass;
    device_desc.application_name = "whale-mesh";

    if (!device.create(device_desc)) {
        WHALE_LOG_ERROR("app", "failed to create the Vulkan device");
        window.destroy();
        platform::Window::shutdown();
        return 1;
    }

    // CPU asset: glTF mesh + material factors + optional base color image.
    asset::Model model;
    std::string load_error;
    if (!asset::load_gltf(paths.gltf, model, &load_error)) {
        WHALE_LOG_ERROR("app", "failed to load '{}': {}", paths.gltf.string(), load_error);
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    std::vector<renderer::MeshVertex> mesh_vertices;
    mesh_vertices.reserve(model.vertices.size());
    for (const asset::MeshVertex& source : model.vertices) {
        mesh_vertices.push_back({source.position, source.normal, source.uv, source.tangent,
                                 source.joints, source.weights});
    }

    std::vector<renderer::Submesh> mesh_submeshes;
    mesh_submeshes.reserve(model.submeshes.size());
    for (const asset::Submesh& source : model.submeshes) {
        mesh_submeshes.push_back({source.first_index, source.index_count, source.material_index});
    }

    renderer::Mesh mesh;
    if (!mesh.create(device, mesh_vertices, model.indices, mesh_submeshes)) {
        WHALE_LOG_ERROR("app", "failed to upload the mesh");
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    auto sampler = device.create_sampler({true, true});
    if (!sampler) {
        WHALE_LOG_ERROR("app", "failed to create the material sampler");
        mesh.destroy();
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    // A 1x1 white texture keeps the combined image sampler valid for untextured materials.
    rhi::TextureDesc white_desc;
    white_desc.width = 1;
    white_desc.height = 1;
    white_desc.format = rhi::TextureFormat::Rgba8Srgb;
    white_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    white_desc.name = "white";
    auto white_texture = device.create_texture(white_desc);
    const u8 white_pixel[4] = {255, 255, 255, 255};
    if (!white_texture || !device.upload_texture(*white_texture, white_pixel, sizeof(white_pixel))) {
        WHALE_LOG_ERROR("app", "failed to create the fallback white texture");
        sampler.reset();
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
        white_texture.reset();
        sampler.reset();
        mesh.destroy();
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    std::vector<LoadedMaterial> materials;
    materials.resize(model.materials.size());
    for (usize index = 0; index < model.materials.size(); ++index) {
        const asset::Material& source = model.materials[index];
        LoadedMaterial& material = materials[index];

        MaterialUniforms uniforms{};
        uniforms.model = model.transform;
        uniforms.base_color = source.base_color;
        uniforms.params = {source.metallic, source.roughness, 0.0f, 1.0f};

        material.uniforms =
            device.create_buffer(nullptr, sizeof(MaterialUniforms), rhi::BufferUsage::Uniform);
        if (!material.uniforms || !material.uniforms->write(&uniforms, sizeof(uniforms))) {
            WHALE_LOG_ERROR("app", "failed to create material uniforms");
            return 1;
        }

        asset::Image image;
        bool have_image = false;
        if (!source.base_color_texture.path.empty()) {
            std::string image_error;
            have_image = asset::load_image(source.base_color_texture.path, image, &image_error);
            if (!have_image) {
                WHALE_LOG_WARN("app", "failed to load texture '{}': {}",
                             source.base_color_texture.path.string(), image_error);
            }
        } else if (!source.base_color_texture.bytes.empty()) {
            std::string image_error;
            have_image =
                asset::load_image_memory(source.base_color_texture.bytes, image, &image_error);
            if (!have_image) {
                WHALE_LOG_WARN("app", "failed to decode embedded texture: {}", image_error);
            }
        }

        if (have_image && image.valid()) {
            rhi::TextureDesc albedo_desc;
            albedo_desc.width = image.width;
            albedo_desc.height = image.height;
            albedo_desc.format = rhi::TextureFormat::Rgba8Srgb;
            albedo_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
            albedo_desc.name = "albedo";
            material.texture = device.create_texture(albedo_desc);
            if (!material.texture ||
                !device.upload_texture(*material.texture, image.pixels.data(), image.pixels.size())) {
                WHALE_LOG_WARN("app", "failed to upload the albedo texture; using white");
                material.texture.reset();
            }
        }

        uniforms.params.z = material.texture ? 1.0f : 0.0f;
        material.uniforms->write(&uniforms, sizeof(uniforms));

        material.set = device.create_descriptor_set(*material_layout);
        if (!material.set) {
            WHALE_LOG_ERROR("app", "failed to allocate a material descriptor set");
            return 1;
        }
        material.set->write_uniform_buffer(0, *material.uniforms, sizeof(MaterialUniforms));
        material.set->write_combined_image_sampler(1, material.texture ? *material.texture : *white_texture,
                                                   *sampler);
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
            WHALE_LOG_ERROR("app", "failed to create camera uniforms or descriptor sets");
            return 1;
        }
        set->write_uniform_buffer(0, *camera_uniforms.back(), sizeof(CameraUniforms));
        set->write_uniform_buffer(1, *lighting_uniforms.back(), sizeof(LightingUniforms));
        camera_sets.push_back(std::move(set));
    }

    const std::filesystem::path vertex_shader_path = paths.shaders / "mesh.vert.spv";
    const std::filesystem::path fragment_shader_path = paths.shaders / "mesh.frag.spv";
    std::vector<const rhi::DescriptorSetLayout*> descriptor_layouts = {camera_layout.get(),
                                                                       material_layout.get()};

    const auto load_pipeline = [&device, &vertex_shader_path, &fragment_shader_path,
                                &descriptor_layouts]() -> std::unique_ptr<rhi::Pipeline> {
        const std::vector<u8> vertex_code = read_binary_file(vertex_shader_path);
        const std::vector<u8> fragment_code = read_binary_file(fragment_shader_path);
        if (vertex_code.empty() || fragment_code.empty()) {
            WHALE_LOG_ERROR("app", "failed to read shader bytecode from {}",
                          vertex_shader_path.parent_path().string());
            return nullptr;
        }

        static const rhi::VertexAttribute attributes[] = {
            {0, static_cast<u32>(offsetof(renderer::MeshVertex, position)), rhi::VertexFormat::Float3},
            {1, static_cast<u32>(offsetof(renderer::MeshVertex, normal)), rhi::VertexFormat::Float3},
            {2, static_cast<u32>(offsetof(renderer::MeshVertex, uv)), rhi::VertexFormat::Float2},
        };

        rhi::PipelineDesc desc;
        desc.vertex_spirv = std::span<const u8>(vertex_code.data(), vertex_code.size());
        desc.fragment_spirv = std::span<const u8>(fragment_code.data(), fragment_code.size());
        desc.attributes = attributes;
        desc.descriptor_layouts = descriptor_layouts;
        desc.vertex_stride = static_cast<u32>(sizeof(renderer::MeshVertex));
        desc.depth_test = true;
        desc.depth_write = true;
        desc.cull_back_faces = true;
        desc.front_face_clockwise = true; // the sample uses a negative viewport height
        return device.create_pipeline(desc);
    };

    auto pipeline = load_pipeline();
    if (!pipeline) {
        WHALE_LOG_ERROR("app", "failed to create the mesh pipeline");
        return 1;
    }

    renderer::Camera camera;
    camera.set_position({0.0f, 0.35f, 3.4f});
    camera.set_orientation(0.0f, -0.06f);

    std::unique_ptr<renderer::FrameGraph> graph;
    bool graph_dirty = true;

    const auto build_graph = [&]() {
        auto next = std::make_unique<renderer::FrameGraph>(device);
        const renderer::TextureHandle backbuffer = next->import_backbuffer();

        next->add_raster_pass(
            "textured_mesh", backbuffer, false, {0.045f, 0.055f, 0.075f, 1.0f},
            [&device, &pipeline, &mesh, &camera_sets, &materials](rhi::CommandList& commands) {
                if (!pipeline) {
                    return;
                }
                commands.bind_pipeline(*pipeline);
                // Negative viewport height flips clip-space Y so +Y is up on screen.
                commands.set_viewport(0.0f, static_cast<f32>(device.height()),
                                      static_cast<f32>(device.width()), -static_cast<f32>(device.height()));
                commands.set_scissor(0, 0, device.width(), device.height());

                const usize frame = static_cast<usize>(device.frame_index() % kFramesInFlight);
                commands.bind_descriptor_set(0, *camera_sets[frame]);

                mesh.bind(commands);
                for (u32 submesh_index = 0; submesh_index < mesh.submesh_count(); ++submesh_index) {
                    const u32 material_index = mesh.submesh(submesh_index).material_index;
                    if (material_index < materials.size()) {
                        commands.bind_descriptor_set(1, *materials[material_index].set);
                    }
                    mesh.draw(commands, submesh_index);
                }
            });

        next->compile();
        WHALE_LOG_INFO("app", "frame graph: {} pass(es), {} live", next->pass_count(), next->live_pass_count());

        if (graph) {
            device.wait_idle();
        }
        graph = std::move(next);
    };

    std::filesystem::file_time_type vertex_shader_time = modification_time(vertex_shader_path);
    std::filesystem::file_time_type fragment_shader_time = modification_time(fragment_shader_path);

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

        if (options.resize_stress && rendered_frames > 0 && rendered_frames % 30 == 0) {
            const bool large = ((rendered_frames / 30) % 2) == 0;
            window.set_size(large ? 1600u : 960u, large ? 900u : 540u);
        }

        const auto now = std::chrono::steady_clock::now();
        const f32 delta_time =
            std::min(static_cast<f32>(std::chrono::duration<f64>(now - previous_time).count()), 0.1f);
        previous_time = now;

        f32 mouse_x = 0.0f;
        f32 mouse_y = 0.0f;
        window.mouse_delta(mouse_x, mouse_y);
        if (window.mouse_captured()) {
            camera.look(mouse_x, mouse_y);
        }

        Vec3 movement{0.0f, 0.0f, 0.0f};
        if (window.key_down(platform::Key::A)) {
            movement.x -= 1.0f;
        }
        if (window.key_down(platform::Key::D)) {
            movement.x += 1.0f;
        }
        if (window.key_down(platform::Key::Q)) {
            movement.y -= 1.0f;
        }
        if (window.key_down(platform::Key::E)) {
            movement.y += 1.0f;
        }
        if (window.key_down(platform::Key::S)) {
            movement.z -= 1.0f;
        }
        if (window.key_down(platform::Key::W)) {
            movement.z += 1.0f;
        }
        if (length_squared(movement) > 0.0f) {
            const f32 speed = window.key_down(platform::Key::LeftShift) ? 6.0f : 2.5f;
            camera.move(normalize(movement), speed * delta_time);
        }

        if (rendered_frames > 0 && rendered_frames % 30 == 0) {
            const auto new_vertex_time = modification_time(vertex_shader_path);
            const auto new_fragment_time = modification_time(fragment_shader_path);
            if (new_vertex_time != vertex_shader_time || new_fragment_time != fragment_shader_time) {
                if (auto next_pipeline = load_pipeline()) {
                    device.wait_idle();
                    pipeline = std::move(next_pipeline);
                    vertex_shader_time = new_vertex_time;
                    fragment_shader_time = new_fragment_time;
                    WHALE_LOG_INFO("app", "mesh shaders reloaded");
                }
            }
        }

        if (device.begin_frame()) {
            if (graph_dirty) {
                build_graph();
                graph_dirty = false;
            }

            const f32 aspect = static_cast<f32>(device.width()) /
                               static_cast<f32>(device.height() > 0 ? device.height() : 1);

            CameraUniforms camera_data{};
            camera_data.view = camera.view();
            camera_data.projection = camera.projection(aspect);
            camera_data.view_projection = camera.projection(aspect) * camera_data.view;
            camera_data.position = Vec4(camera.position(), 1.0f);

            LightingUniforms lighting_data{};
            lighting_data.direction = Vec4(normalize(Vec3{0.45f, 0.8f, 0.35f}), 0.0f);
            lighting_data.color = Vec4(2.4f, 2.25f, 2.0f, 1.0f);
            lighting_data.ambient = Vec4(0.10f, 0.12f, 0.15f, 1.0f);

            const usize frame = static_cast<usize>(device.frame_index() % kFramesInFlight);
            camera_uniforms[frame]->write(&camera_data, sizeof(camera_data));
            lighting_uniforms[frame]->write(&lighting_data, sizeof(lighting_data));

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
    WHALE_LOG_INFO("app", "rendered {} frames in {:.2f}s", rendered_frames, elapsed);

    graph.reset();
    materials.clear();
    camera_sets.clear();
    lighting_uniforms.clear();
    camera_uniforms.clear();
    pipeline.reset();
    material_layout.reset();
    camera_layout.reset();
    white_texture.reset();
    sampler.reset();
    mesh.destroy();
    device.destroy();
    window.destroy();
    platform::Window::shutdown();
    log_shutdown();
    return 0;
}
