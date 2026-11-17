#include "VisageScene.h"

#include "whale/core/Log.h"
#include "whale/golden/Image.h"
#include "whale/math/Math.h"
#include "whale/platform/Window.h"
#include "whale/renderer/Camera.h"
#include "whale/rhi/Device.h"

#include <algorithm>
#include <array>
#include <chrono>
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

using namespace whale;

constexpr u32 kFramesInFlight = 2;

struct Options {
    bool visage = false;
    bool visage_debug = false;
    std::string visage_expression = "smile";
    std::string visage_quality = "auto";
    bool visage_list = false;
    f64 visage_time = 0.0;
    u32 seed = 17;
    u32 frames = 0;
    u32 width = 1280;
    u32 height = 720;
    bool headless = false;
    bool validation = kDebugBuild;
    bool force_render_pass = false;
    std::string dump_frame;
};

Options parse_options(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        if (std::strcmp(argv[index], "--visage") == 0) {
            options.visage = true;
        } else if (std::strcmp(argv[index], "--visage-debug") == 0) {
            options.visage_debug = true;
        } else if (std::strcmp(argv[index], "--visage-expression") == 0 && index + 1 < argc) {
            options.visage_expression = argv[++index];
        } else if (std::strcmp(argv[index], "--visage-quality") == 0 && index + 1 < argc) {
            options.visage_quality = argv[++index];
        } else if (std::strcmp(argv[index], "--visage-list") == 0) {
            options.visage_list = true;
        } else if (std::strcmp(argv[index], "--visage-time") == 0 && index + 1 < argc) {
            options.visage_time = std::strtod(argv[++index], nullptr);
        } else if (std::strcmp(argv[index], "--seed") == 0 && index + 1 < argc) {
            options.seed = static_cast<u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--frames") == 0 && index + 1 < argc) {
            options.frames = static_cast<u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--width") == 0 && index + 1 < argc) {
            options.width = std::clamp(static_cast<u32>(std::strtoul(argv[++index], nullptr, 10)), 64u, 4096u);
        } else if (std::strcmp(argv[index], "--height") == 0 && index + 1 < argc) {
            options.height = std::clamp(static_cast<u32>(std::strtoul(argv[++index], nullptr, 10)), 64u, 4096u);
        } else if (std::strcmp(argv[index], "--headless") == 0) {
            options.headless = true;
        } else if (std::strcmp(argv[index], "--validation") == 0) {
            options.validation = true;
        } else if (std::strcmp(argv[index], "--no-validation") == 0) {
            options.validation = false;
        } else if (std::strcmp(argv[index], "--no-dynamic") == 0) {
            options.force_render_pass = true;
        } else if (std::strcmp(argv[index], "--dump-frame") == 0 && index + 1 < argc) {
            options.dump_frame = argv[++index];
        } else if (std::strcmp(argv[index], "--help") == 0) {
            std::printf(
                "usage: whale_visage_demo --visage [--visage-debug] [--visage-expression NAME] "
                "[--visage-quality auto|high|low] [--visage-time S] [--seed N] "
                "[--frames N] [--headless] [--width W] [--height H] [--dump-frame FILE]\n");
        }
    }
    return options;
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

std::filesystem::path resolve_shader_dir(const char* executable) {
    const std::filesystem::path directory = std::filesystem::path(executable).parent_path();
    return directory / "shaders";
}

// std140 layouts shared with shaders/glsl/face.vert and face.frag.
struct CameraUniforms {
    alignas(16) Mat4 view;
    alignas(16) Mat4 projection;
    alignas(16) Mat4 view_projection;
    alignas(16) Vec4 camera_position;
};
static_assert(sizeof(CameraUniforms) == 208, "Camera UBO must match std140 layout");

struct GpuLight {
    alignas(16) Vec4 position_range;
    alignas(16) Vec4 color_intensity;
    alignas(16) Vec4 direction_type;
    alignas(16) Vec4 spot_params;
};
static_assert(sizeof(GpuLight) == 64);

struct LightUniforms {
    alignas(16) Vec4 direction;
    alignas(16) Vec4 color;
    alignas(16) Vec4 ambient;
    alignas(16) Vec4 counts;
    GpuLight lights[4];
};
static_assert(sizeof(LightUniforms) == 320, "Light UBO must match std140 layout");

bool is_bgra_format(rhi::TextureFormat format) {
    return format == rhi::TextureFormat::Bgra8Srgb || format == rhi::TextureFormat::Bgra8Unorm;
}

golden::Image capture_to_image(std::span<const u8> pixels, u32 width, u32 height, bool bgra) {
    golden::Image image;
    image.width = width;
    image.height = height;
    image.rgba.resize(static_cast<usize>(width) * height * 4);
    for (u32 row = 0; row < height; ++row) {
        // The tonemap writes display-oriented rows; reversing them here mirrored every capture.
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

struct FrameResources {
    std::unique_ptr<rhi::Buffer> camera;
    std::unique_ptr<rhi::Buffer> lights;
    std::unique_ptr<rhi::DescriptorSet> set;
};

} // namespace

int main(int argc, char** argv) {
    using namespace whale;

    log_init("whale-visage", LogLevel::Info);
    const Options options = parse_options(argc, argv);

    if (options.visage_list) {
        std::printf("expressions:\n");
        for (const anim::FaceExpression& expression : anim::kFaceExpressions) {
            std::printf("  %.*s\n", static_cast<int>(expression.name.size()), expression.name.data());
        }
        std::printf("shapes (%zu):\n", anim::kFaceShapes.size());
        for (const anim::FaceShape& shape : anim::kFaceShapes) {
            std::printf("  %-24.*s %s\n", static_cast<int>(shape.name.size()), shape.name.data(),
                        anim::face_region_name(shape.region));
        }
        log_shutdown();
        return 0;
    }

    if (options.visage_quality != "auto" && options.visage_quality != "high" &&
        options.visage_quality != "low") {
        WHALE_LOG_ERROR("visage", "--visage-quality must be auto, high, or low");
        log_shutdown();
        return 2;
    }
    if (anim::find_face_expression(options.visage_expression) == nullptr) {
        WHALE_LOG_ERROR("visage", "unknown expression '{}'; use --visage-list", options.visage_expression);
        log_shutdown();
        return 2;
    }

    if (!platform::Window::initialize()) {
        WHALE_LOG_ERROR("visage", "failed to initialize the platform layer");
        log_shutdown();
        return 1;
    }

    platform::Window window;
    platform::WindowDesc window_desc;
    window_desc.title = "whale - Visage facial rig";
    window_desc.width = options.width;
    window_desc.height = options.height;
    window_desc.resizable = !options.headless;
    window_desc.hidden = options.headless;
    if (!window.create(window_desc)) {
        WHALE_LOG_ERROR("visage", "failed to create the window");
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
    device_desc.force_render_pass = options.force_render_pass;
    device_desc.application_name = "whale-visage";
    if (!device.create(device_desc)) {
        WHALE_LOG_ERROR("visage", "failed to create the Vulkan device");
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    bool low_quality = options.visage_quality == "low";
    if (options.visage_quality == "auto") {
        const rhi::DeviceCapabilities capabilities = device.capabilities();
        low_quality = capabilities.device_class == rhi::DeviceClass::Integrated ||
                      capabilities.device_class == rhi::DeviceClass::Cpu;
    }
    if (low_quality) {
        WHALE_LOG_INFO("visage", "low-quality fallback: no iris parallax, single hair lobe");
    } else {
        WHALE_LOG_INFO("visage", "high-quality path: parallax iris, two-lobe hair");
    }

    // Everything below owns GPU resources. The closing brace at the end of the
    // frame loop destroys them before the device, so the GPU teardown order is
    // correct even on the early-exit paths.
    {
    // Headless screenshots render into a persistent offscreen target so the
    // captured pixels never depend on swapchain acquire/present behaviour.
    std::unique_ptr<rhi::Texture> offscreen_color;
    std::unique_ptr<rhi::Texture> offscreen_depth;
    if (options.headless) {
        rhi::TextureDesc color_desc;
        color_desc.width = device.width();
        color_desc.height = device.height();
        color_desc.format = device.swapchain_format();
        color_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc;
        color_desc.name = "face_offscreen_color";
        offscreen_color = device.create_texture(color_desc);

        rhi::TextureDesc depth_desc;
        depth_desc.width = device.width();
        depth_desc.height = device.height();
        depth_desc.format = rhi::TextureFormat::Depth32Float;
        depth_desc.usage = rhi::TextureUsage::DepthAttachment;
        depth_desc.name = "face_offscreen_depth";
        offscreen_depth = device.create_texture(depth_desc);
        if (!offscreen_color || !offscreen_depth) {
            WHALE_LOG_ERROR("visage", "failed to create the offscreen targets");
            device.destroy();
            window.destroy();
            platform::Window::shutdown();
            log_shutdown();
            return 1;
        }
    }

    static const rhi::DescriptorBinding camera_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding material_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
        {6, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    auto camera_layout = device.create_descriptor_set_layout(camera_bindings);
    auto material_layout = device.create_descriptor_set_layout(material_bindings);
    if (!camera_layout || !material_layout) {
        WHALE_LOG_ERROR("visage", "failed to create descriptor set layouts");
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = true;
    sampler_desc.mip_linear = true;
    sampler_desc.anisotropy = 4;
    auto sampler = device.create_sampler(sampler_desc);
    if (!sampler) {
        WHALE_LOG_ERROR("visage", "failed to create the material sampler");
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    visage_demo::FaceBuildOptions build_options;
    build_options.low_quality = low_quality;
    build_options.debug_panel = options.visage_debug;
    visage_demo::VisageScene scene;
    if (!scene.build(device, *material_layout, *sampler, build_options)) {
        WHALE_LOG_ERROR("visage", "failed to build the face scene");
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }
    if (!scene.set_expression(options.visage_expression)) {
        WHALE_LOG_ERROR("visage", "failed to set expression '{}'", options.visage_expression);
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }
    scene.set_seed(options.seed);
    scene.set_time(options.visage_time);
    scene.set_low_quality(low_quality);
    scene.set_debug_panel(options.visage_debug);
    scene.update(device);

    // Pipelines. The face shader has static/skinned vertex modules and a
    // double-sided fragment variant for hair cards.
    const std::filesystem::path shader_dir = resolve_shader_dir(argv[0]);
    const std::vector<u8> vertex_code = read_binary_file(shader_dir / "face.vert.spv");
    const std::vector<u8> skinned_vertex_code = read_binary_file(shader_dir / "face_skinned.vert.spv");
    const std::vector<u8> fragment_code = read_binary_file(shader_dir / "face.frag.spv");
    const std::vector<u8> double_fragment_code = read_binary_file(shader_dir / "face_double.frag.spv");
    if (vertex_code.empty() || skinned_vertex_code.empty() || fragment_code.empty() ||
        double_fragment_code.empty()) {
        WHALE_LOG_ERROR("visage", "failed to read face shaders from '{}'", shader_dir.string());
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    const rhi::VertexAttribute attributes[] = {
        {0, static_cast<u32>(offsetof(renderer::MeshVertex, position)), rhi::VertexFormat::Float3},
        {1, static_cast<u32>(offsetof(renderer::MeshVertex, normal)), rhi::VertexFormat::Float3},
        {2, static_cast<u32>(offsetof(renderer::MeshVertex, uv)), rhi::VertexFormat::Float2},
        {3, static_cast<u32>(offsetof(renderer::MeshVertex, tangent)), rhi::VertexFormat::Float4},
        {4, static_cast<u32>(offsetof(renderer::MeshVertex, joints)), rhi::VertexFormat::Float4},
        {5, static_cast<u32>(offsetof(renderer::MeshVertex, weights)), rhi::VertexFormat::Float4},
    };
    const rhi::VertexAttribute static_attributes[] = {attributes[0], attributes[1], attributes[2],
                                                      attributes[3]};
    const rhi::DescriptorSetLayout* layouts[] = {camera_layout.get(), material_layout.get()};

    const rhi::TextureFormat target_format = options.headless ? offscreen_color->format()
                                                              : device.swapchain_format();
    const auto make_pipeline = [&](const std::vector<u8>& vertex, const std::vector<u8>& fragment,
                                   bool skinned, bool blend, bool cull) {
        rhi::PipelineDesc desc;
        desc.vertex_spirv = vertex;
        desc.fragment_spirv = fragment;
        desc.attributes = skinned ? std::span<const rhi::VertexAttribute>(attributes)
                                  : std::span<const rhi::VertexAttribute>(static_attributes);
        desc.descriptor_layouts = layouts;
        desc.vertex_stride = sizeof(renderer::MeshVertex);
        desc.depth_test = true;
        desc.depth_write = !blend;
        desc.cull_back_faces = cull;
        desc.front_face_clockwise = true;
        desc.alpha_blend = blend;
        desc.use_swapchain_format = !options.headless;
        desc.color_format = target_format;
        desc.color_attachment_count = 1;
        return device.create_pipeline(desc);
    };
    auto pipeline_skinned = make_pipeline(skinned_vertex_code, fragment_code, true, false, true);
    auto pipeline_static = make_pipeline(vertex_code, fragment_code, false, false, false);
    auto pipeline_hair = make_pipeline(skinned_vertex_code, double_fragment_code, true, true, false);
    if (!pipeline_skinned || !pipeline_static || !pipeline_hair) {
        WHALE_LOG_ERROR("visage", "failed to create face pipelines");
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    std::array<FrameResources, kFramesInFlight> frames;
    for (FrameResources& frame : frames) {
        frame.camera = device.create_buffer(nullptr, sizeof(CameraUniforms), rhi::BufferUsage::Uniform);
        frame.lights = device.create_buffer(nullptr, sizeof(LightUniforms), rhi::BufferUsage::Uniform);
        frame.set = device.create_descriptor_set(*camera_layout);
        if (!frame.camera || !frame.lights || !frame.set) {
            WHALE_LOG_ERROR("visage", "failed to create frame uniforms");
            device.destroy();
            window.destroy();
            platform::Window::shutdown();
            log_shutdown();
            return 1;
        }
        frame.set->write_uniform_buffer(0, *frame.camera, sizeof(CameraUniforms));
        frame.set->write_uniform_buffer(1, *frame.lights, sizeof(LightUniforms));
    }

    renderer::Camera camera;
    camera.set_position({0.0f, 0.0f, 0.75f});
    camera.set_orientation(0.0f, 0.0f);
    camera.set_perspective(48.0f, 0.05f, 10.0f);
    scene.set_view_distance(length(camera.position()));

    LightUniforms light_data{};
    light_data.direction = Vec4(normalize(Vec3{-0.35f, 0.55f, 0.75f}), 0.0f);
    // The demo writes linear values straight to the sRGB target without a tonemap pass; keep the
    // key light at display exposure so skin does not clip to white.
    light_data.color = Vec4(0.72f, 0.69f, 0.65f, 1.0f);
    light_data.ambient = Vec4(0.09f, 0.10f, 0.13f, 1.0f);
    light_data.counts = Vec4(2.0f, 0.0f, 0.0f, 0.0f);
    light_data.lights[0].position_range = Vec4(-0.30f, 0.12f, 0.62f, 1.30f);
    light_data.lights[0].color_intensity = Vec4(0.70f, 0.85f, 1.20f, 1.0f);
    light_data.lights[0].direction_type = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    light_data.lights[1].position_range = Vec4(0.26f, 0.10f, 0.55f, 1.10f);
    light_data.lights[1].color_intensity = Vec4(1.10f, 0.72f, 0.45f, 1.0f);
    light_data.lights[1].direction_type = Vec4(0.0f, 0.0f, 0.0f, 0.0f);

    const f32 aspect = static_cast<f32>(device.width()) / static_cast<f32>(device.height() > 0 ? device.height() : 1);
    CameraUniforms camera_data{};
    camera_data.view = camera.view();
    camera_data.projection = camera.projection(aspect);
    camera_data.view_projection = camera_data.projection * camera_data.view;
    camera_data.camera_position = Vec4(camera.position(), 1.0f);

    const auto draw_item = [&](const visage_demo::FaceDraw& item, const rhi::Pipeline& pipeline,
                               const FrameResources& frame) {
        if (item.mesh == nullptr || item.material == nullptr) {
            return;
        }
        device.command_list().bind_pipeline(pipeline);
        device.command_list().bind_descriptor_set(0, *frame.set);
        device.command_list().bind_descriptor_set(1, item.material->descriptor_set());
        item.mesh->bind(device.command_list());
        item.mesh->draw(device.command_list(), item.submesh);
    };

    u32 rendered_frames = 0;
    u32 selected_shape = 0;
    std::unique_ptr<rhi::Buffer> capture_buffer;
    bool capture_recorded = false;
    bool quit = false;
    bool debug_panel = options.visage_debug;
    bool previous_up = false;
    bool previous_down = false;
    bool previous_left = false;
    bool previous_right = false;
    bool previous_clear = false;
    bool previous_debug = false;
    bool previous_next_expression = false;
    bool previous_previous_expression = false;
    usize expression_index = 0;
    for (usize index = 0; index < anim::kFaceExpressions.size(); ++index) {
        if (anim::kFaceExpressions[index].name == options.visage_expression) {
            expression_index = index;
            break;
        }
    }
    auto previous_time = std::chrono::steady_clock::now();
    f64 face_time = options.visage_time;

    while (!window.should_close() && !quit) {
        window.poll_events();
        if (window.should_close()) {
            break;
        }
        u32 resize_width = 0;
        u32 resize_height = 0;
        if (window.consume_resize(resize_width, resize_height)) {
            device.resize(resize_width, resize_height);
        }
        if (window.minimized() && !options.headless) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }

        const auto now = std::chrono::steady_clock::now();
        const f32 delta_time =
            options.headless ? (1.0f / 60.0f)
                             : std::min(static_cast<f32>(
                                            std::chrono::duration<f64>(now - previous_time).count()),
                                        0.1f);
        previous_time = now;
        face_time += static_cast<f64>(delta_time);
        scene.set_time(face_time);

        // Interactive slider surface: Up/Down select a shape, Left/Right adjust
        // it, C clears overrides, [ and ] cycle expressions, D toggles the panel.
        if (!options.headless) {
            const bool up = window.key_down(platform::Key::Up);
            const bool down = window.key_down(platform::Key::Down);
            const bool left = window.key_down(platform::Key::Left);
            const bool right = window.key_down(platform::Key::Right);
            const bool clear = window.key_down(platform::Key::C);
            const bool debug = window.key_down(platform::Key::D);
            const bool next_expression = window.key_down(platform::Key::RightBracket);
            const bool previous_expression = window.key_down(platform::Key::LeftBracket);
            if (down && !previous_down) {
                selected_shape = (selected_shape + 1) % static_cast<u32>(anim::kFaceShapeCount);
            }
            if (up && !previous_up) {
                selected_shape =
                    (selected_shape + static_cast<u32>(anim::kFaceShapeCount) - 1) %
                    static_cast<u32>(anim::kFaceShapeCount);
            }
            if ((left && !previous_left) || (right && !previous_right)) {
                const f32 step = window.key_down(platform::Key::LeftShift) ? 0.20f : 0.05f;
                const f32 current = scene.weights().values[selected_shape];
                const f32 weight = std::min(std::max(current + (right ? step : -step), 0.0f), 1.0f);
                scene.set_override(static_cast<u8>(selected_shape), weight);
                WHALE_LOG_INFO("visage", "slider {} = {:.2f}", anim::kFaceShapes[selected_shape].name,
                             static_cast<double>(weight));
            }
            if (clear && !previous_clear) {
                scene.clear_overrides();
                WHALE_LOG_INFO("visage", "sliders cleared");
            }
            if (debug && !previous_debug) {
                debug_panel = !debug_panel;
                scene.set_debug_panel(debug_panel);
                WHALE_LOG_INFO("visage", "debug panel {}", debug_panel ? "on" : "off");
            }
            if ((next_expression && !previous_next_expression) ||
                (previous_expression && !previous_previous_expression)) {
                const i64 count = static_cast<i64>(anim::kFaceExpressions.size());
                i64 next = static_cast<i64>(expression_index) + (next_expression ? 1 : -1);
                next = (next % count + count) % count;
                expression_index = static_cast<usize>(next);
                (void)scene.set_expression(anim::kFaceExpressions[expression_index].name);
                WHALE_LOG_INFO("visage", "expression {}", anim::kFaceExpressions[expression_index].name);
            }
            previous_up = up;
            previous_down = down;
            previous_left = left;
            previous_right = right;
            previous_clear = clear;
            previous_debug = debug;
            previous_next_expression = next_expression;
            previous_previous_expression = previous_expression;
        }

        scene.update(device);
        scene.sort_hair(camera.position());

        const usize slot = static_cast<usize>(device.frame_index() % kFramesInFlight);
        camera_data.view = camera.view();
        camera_data.projection = camera.projection(aspect);
        camera_data.view_projection = camera_data.projection * camera_data.view;
        camera_data.camera_position = Vec4(camera.position(), 1.0f);
        (void)frames[slot].camera->write(&camera_data, sizeof(camera_data));
        (void)frames[slot].lights->write(&light_data, sizeof(light_data));

        if (!device.begin_frame()) {
            continue;
        }
        rhi::CommandList& commands = device.command_list();
        const rhi::ClearColor clear{0.035f, 0.030f, 0.045f, 1.0f};
        if (options.headless) {
            commands.transition(*offscreen_color, rhi::TextureLayout::ColorAttachment);
            commands.transition(*offscreen_depth, rhi::TextureLayout::DepthAttachment);
            commands.begin_rendering(*offscreen_color, offscreen_depth.get(), false, clear, false, 1.0f);
        } else {
            commands.begin_backbuffer_rendering(false, clear);
        }
        commands.set_viewport(0.0f, static_cast<f32>(device.height()),
                              static_cast<f32>(device.width()), -static_cast<f32>(device.height()));
        commands.set_scissor(0, 0, device.width(), device.height());

        for (const visage_demo::FaceDraw& item : scene.opaque_draws()) {
            draw_item(item, *pipeline_skinned, frames[slot]);
        }
        if (scene.debug_panel()) {
            for (const visage_demo::FaceDraw& item : scene.panel_draws()) {
                draw_item(item, *pipeline_static, frames[slot]);
            }
        }
        for (const visage_demo::FaceDraw& item : scene.hair_draws()) {
            draw_item(item, *pipeline_hair, frames[slot]);
        }
        commands.end_rendering();

        // The headless path renders to an offscreen colour target, but the acquired swapchain
        // image is still presented by Device::end_frame(). Move it to PRESENT_SRC even when it
        // was never a render target (windowed rendering already wrote it).
        commands.transition(device.backbuffer(), rhi::TextureLayout::Present);

        const bool wants_capture = !options.dump_frame.empty();
        if (wants_capture && options.frames != 0 && rendered_frames + 1 >= options.frames) {
            const u64 size = static_cast<u64>(device.width()) * device.height() * 4;
            capture_buffer = device.create_buffer(nullptr, size, rhi::BufferUsage::Staging);
            capture_recorded =
                capture_buffer != nullptr &&
                device.capture_texture(offscreen_color ? *offscreen_color : device.backbuffer(),
                                       *capture_buffer);
        }

        device.end_frame();
        ++rendered_frames;

        if (options.frames != 0 && rendered_frames >= options.frames) {
            break;
        }
    }

    const anim::FaceLodDecision& lod = scene.lod_decision();
    const anim::FaceMorphFrameStats& frame_stats = scene.morph_frame_stats();
    WHALE_LOG_INFO("visage",
                 "face frame stats: lod={} screen_error={:.3f}px morphs={}/{} dropped={} budget={}"
                 " tris={} hair={} correctives={} corrective_lod={} lod_solves={} morph_ops={}",
                 static_cast<unsigned>(lod.lod), static_cast<double>(lod.screen_error_px),
                 static_cast<unsigned>(scene.active_morph_count()),
                 static_cast<unsigned>(scene.morphs().targets.size()),
                 static_cast<unsigned>(lod.dropped_targets),
                 static_cast<unsigned>(lod.morph_target_budget),
                 static_cast<unsigned>(scene.face_triangle_count()),
                 static_cast<unsigned>(scene.hair_draw_count()),
                 static_cast<unsigned>(scene.corrective_count()),
                 static_cast<unsigned>(frame_stats.evaluated_lod),
                 static_cast<unsigned>(frame_stats.lod_iterations),
                 static_cast<unsigned long long>(lod.morph_cost_ops));

    if (capture_recorded && capture_buffer != nullptr) {
        device.wait_idle();
        const u32 width = device.width();
        const u32 height = device.height();
        const u64 size = static_cast<u64>(width) * height * 4;
        std::vector<u8> pixels(static_cast<usize>(size));
        if (capture_buffer->read(pixels.data(), size)) {
            const rhi::TextureFormat output_format =
                offscreen_color ? offscreen_color->format() : device.swapchain_format();
            const golden::Image actual =
                capture_to_image(pixels, width, height, is_bgra_format(output_format));
            std::string error;
            if (golden::write_png(options.dump_frame, actual.width, actual.height, actual.rgba, false,
                                  &error)) {
                WHALE_LOG_INFO("visage", "wrote '{}' ({}x{})", options.dump_frame, actual.width,
                             actual.height);
            } else {
                WHALE_LOG_ERROR("visage", "failed to write '{}': {}", options.dump_frame, error);
            }
        }
    } else if (!options.dump_frame.empty()) {
        WHALE_LOG_ERROR("visage", "capture was not recorded");
    }
    // Resources are about to die before the device; wait for the in-flight frame first.
    device.wait_idle();
    }

    device.wait_idle();
    device.destroy();
    window.destroy();
    platform::Window::shutdown();
    log_shutdown();
    return 0;
}
