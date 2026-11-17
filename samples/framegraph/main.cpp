#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <thread>
#include <vector>

#include "whale/core/Log.h"
#include "whale/platform/Window.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/rhi/Device.h"

namespace {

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
        } else if (std::strcmp(argv[index], "--resize-stress") == 0) {
            options.resize_stress = true;
        } else if (std::strcmp(argv[index], "--no-dynamic") == 0) {
            options.force_render_pass = true;
        }
    }
    return options;
}

struct Vertex {
    whale::f32 x;
    whale::f32 y;
    whale::f32 red;
    whale::f32 green;
    whale::f32 blue;
};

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

} // namespace

int main(int argc, char** argv) {
    using namespace whale;

    log_init("whale-framegraph", LogLevel::Info);
    const Options options = parse_options(argc, argv);

    if (!platform::Window::initialize()) {
        return 1;
    }

    platform::Window window;
    platform::WindowDesc window_desc;
    window_desc.title = "whale — framegraph";
    window_desc.width = 1280;
    window_desc.height = 720;
    if (!window.create(window_desc)) {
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
    device_desc.application_name = "whale-framegraph";

    if (!device.create(device_desc)) {
        window.destroy();
        platform::Window::shutdown();
        return 1;
    }

    const std::filesystem::path shader_dir =
        std::filesystem::path(argv[0]).parent_path() / "shaders";
    const std::filesystem::path vertex_shader_path = shader_dir / "triangle.vert.spv";
    const std::filesystem::path fragment_shader_path = shader_dir / "triangle.frag.spv";
    const std::filesystem::path dot_path =
        std::filesystem::path(argv[0]).parent_path() / "framegraph.dot";

    const auto load_pipeline = [&device, &vertex_shader_path, &fragment_shader_path]()
        -> std::unique_ptr<rhi::Pipeline> {
        const std::vector<u8> vertex_code = read_binary_file(vertex_shader_path);
        const std::vector<u8> fragment_code = read_binary_file(fragment_shader_path);
        if (vertex_code.empty() || fragment_code.empty()) {
            return nullptr;
        }

        static const rhi::VertexAttribute attributes[] = {
            {0, static_cast<u32>(offsetof(Vertex, x)), rhi::VertexFormat::Float2},
            {1, static_cast<u32>(offsetof(Vertex, red)), rhi::VertexFormat::Float3},
        };

        rhi::PipelineDesc desc;
        desc.vertex_spirv = std::span<const u8>(vertex_code.data(), vertex_code.size());
        desc.fragment_spirv = std::span<const u8>(fragment_code.data(), fragment_code.size());
        desc.attributes = attributes;
        desc.vertex_stride = static_cast<u32>(sizeof(Vertex));
        return device.create_pipeline(desc);
    };

    auto pipeline = load_pipeline();
    if (!pipeline) {
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    static const Vertex vertices[] = {
        {0.0f, -0.5f, 1.0f, 0.15f, 0.15f},
        {0.5f, 0.5f, 0.15f, 1.0f, 0.15f},
        {-0.5f, 0.5f, 0.15f, 0.15f, 1.0f},
    };
    auto vertex_buffer = device.create_buffer(vertices, sizeof(vertices), rhi::BufferUsage::Vertex);
    if (!vertex_buffer) {
        pipeline.reset();
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    std::unique_ptr<renderer::FrameGraph> graph;
    bool graph_dirty = true;

    const auto build_graph = [&]() {
        auto next = std::make_unique<renderer::FrameGraph>(device);
        const renderer::TextureHandle backbuffer = next->import_backbuffer();

        rhi::TextureDesc scene_desc;
        scene_desc.width = device.width();
        scene_desc.height = device.height();
        scene_desc.format = device.swapchain_format();
        scene_desc.usage = rhi::TextureUsage::TransferSrc | rhi::TextureUsage::TransferDst;
        scene_desc.name = "scene_color";
        const renderer::TextureHandle scene = next->create_texture(scene_desc);

        rhi::TextureDesc dead_desc = scene_desc;
        dead_desc.name = "unused_color";
        const renderer::TextureHandle dead = next->create_texture(dead_desc);

        next->add_clear_pass("clear_scene", scene, {0.08f, 0.04f, 0.02f, 1.0f});
        next->add_copy_pass("blit_scene", scene, backbuffer);
        next->add_raster_pass(
            "triangle",
            backbuffer,
            true,
            {},
            [&device, &pipeline, &vertex_buffer](rhi::CommandList& commands) {
                commands.bind_pipeline(*pipeline);
                commands.bind_vertex_buffer(*vertex_buffer);
                commands.set_viewport(0.0f,
                                      0.0f,
                                      static_cast<f32>(device.width()),
                                      static_cast<f32>(device.height()));
                commands.set_scissor(0, 0, device.width(), device.height());
                commands.draw(3);
            });

        // Never read, never presented: must be culled by compile().
        next->add_clear_pass("unused", dead, {1.0f, 0.0f, 1.0f, 1.0f});

        next->compile();
        next->dump_dot(dot_path.string());
        WHALE_LOG_INFO("app",
                     "graph: {} passes, {} live after culling (dot: {})",
                     next->pass_count(),
                     next->live_pass_count(),
                     dot_path.string());

        if (graph) {
            device.wait_idle();
        }
        graph = std::move(next);
    };

    std::filesystem::file_time_type vertex_time = modification_time(vertex_shader_path);
    std::filesystem::file_time_type fragment_time = modification_time(fragment_shader_path);

    const auto start = std::chrono::steady_clock::now();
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

        if (rendered_frames > 0 && rendered_frames % 30 == 0) {
            const auto new_vertex_time = modification_time(vertex_shader_path);
            const auto new_fragment_time = modification_time(fragment_shader_path);
            if (new_vertex_time != vertex_time || new_fragment_time != fragment_time) {
                if (auto new_pipeline = load_pipeline()) {
                    device.wait_idle();
                    pipeline = std::move(new_pipeline);
                    vertex_time = new_vertex_time;
                    fragment_time = new_fragment_time;
                    WHALE_LOG_INFO("app", "shaders reloaded");
                }
            }
        }

        if (device.begin_frame()) {
            if (graph_dirty) {
                device.wait_idle();
                build_graph();
                graph_dirty = false;
            }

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
    const f64 elapsed =
        std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
    WHALE_LOG_INFO("app", "rendered {} frames in {:.2f}s", rendered_frames, elapsed);

    graph.reset();
    pipeline.reset();
    vertex_buffer.reset();
    device.destroy();
    window.destroy();
    platform::Window::shutdown();
    log_shutdown();
    return 0;
}
