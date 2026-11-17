// whale_newgame - a minimal brand-new game built ONLY on engine facades.
//
// This file is the demonstration for the cross-platform game question: a new
// game writes gameplay against `platform::` / `rhi::` / engine APIs and contains
// zero operating-system code. The platform layer, RHI backend, shader loading
// and window lifecycle all belong to the engine, so this target compiles and
// runs under every backend/preset the engine's CI matrix builds.
//
// "Gameplay": a pulsing day/night clear colour behind the triangle, a phase
// log every 120 frames, and a per-frame game-state clock.

#include <chrono>
#include <cstdio>
#include <fstream>
#include <cstring>
#include <filesystem>
#include <memory>
#include <span>
#include <thread>
#include <vector>

#include "whale/core/Log.h"
#include "whale/platform/Window.h"
#include "whale/rhi/Device.h"

using namespace whale;

namespace {

struct Options {
    whale::u32 frames = 0;
    bool validation = whale::kDebugBuild;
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
        } else if (std::strcmp(argv[index], "--help") == 0) {
            std::printf("usage: whale_newgame [--frames N] [--validation|--no-validation]\n");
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

} // namespace

int main(int argc, char** argv) {
    const Options options = parse_options(argc, argv);
    log_init("whale-newgame");

    if (!platform::Window::initialize()) {
        return 1;
    }
    platform::Window window;
    platform::WindowDesc window_desc;
    window_desc.title = "whale-newgame";
    window_desc.width = 960u;
    window_desc.height = 540u;
    if (!window.create(window_desc)) {
        window.destroy();
        platform::Window::shutdown();
        return 1;
    }

    rhi::Device device;
    rhi::DeviceDesc device_desc;
    device_desc.window_handle = window.native_handle();
    device_desc.width = window.width();
    device_desc.height = window.height();
    device_desc.enable_validation = options.validation;
    device_desc.application_name = "whale-newgame";

    if (!device.create(device_desc)) {
        WHALE_LOG_ERROR("app", "failed to create the device");
        window.destroy();
        platform::Window::shutdown();
        return 1;
    }

    const std::filesystem::path shader_dir =
        std::filesystem::path(argv[0]).parent_path() / "shaders";
    const std::vector<whale::u8> vertex_code =
        read_binary_file(shader_dir / "triangle.vert.spv");
    const std::vector<whale::u8> fragment_code =
        read_binary_file(shader_dir / "triangle.frag.spv");
    std::unique_ptr<rhi::Pipeline> pipeline;
    if (!vertex_code.empty() && !fragment_code.empty()) {
        static const rhi::VertexAttribute attributes[] = {
            {0, 0u, rhi::VertexFormat::Float2},
            {1, 8u, rhi::VertexFormat::Float3},
        };
        rhi::PipelineDesc desc;
        desc.vertex_spirv = std::span<const whale::u8>(vertex_code.data(), vertex_code.size());
        desc.fragment_spirv = std::span<const whale::u8>(fragment_code.data(), fragment_code.size());
        desc.attributes = attributes;
        desc.vertex_stride = sizeof(Vertex);
        desc.depth_test = false;
        desc.depth_write = false;
        desc.cull_back_faces = false;
        pipeline = device.create_pipeline(desc);
    }
    if (!pipeline) {
        WHALE_LOG_ERROR("app", "failed to create the triangle pipeline");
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
        WHALE_LOG_ERROR("app", "failed to create the vertex buffer");
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }

    // Game state: a day/night pulse driving the clear colour, and a phase log
    // every 120 frames. All of it is gameplay-level data; nothing here touches
    // the operating system directly.
    const auto start = std::chrono::steady_clock::now();
    whale::u32 rendered_frames = 0;
    whale::u32 last_phase = 0;

    while (!window.should_close()) {
        window.poll_events();
        if (window.should_close()) {
            break;
        }
        u32 resize_width = 0u;
        u32 resize_height = 0u;
        if (window.consume_resize(resize_width, resize_height)) {
            device.resize(resize_width, resize_height);
        }

        if (device.begin_frame()) {
            const f32 seconds = static_cast<f32>(rendered_frames) / 60.0f;
            const f32 pulse = 0.5f + 0.5f * std::sin(seconds * 0.8f);
            const whale::u32 phase = static_cast<whale::u32>(pulse * 4.0f);
            if (phase != last_phase) {
                WHALE_LOG_INFO("game", "phase {} at {:.1f}s", phase, seconds);
                last_phase = phase;
            }

            rhi::CommandList& commands = device.command_list();
            rhi::Texture& backbuffer = device.backbuffer();
            commands.transition(backbuffer, rhi::TextureLayout::ColorAttachment);
            const whale::f32 day = 0.45f + 0.35f * pulse;
            commands.begin_backbuffer_rendering(false,
                                                {0.10f * day + 0.05f, 0.16f * day + 0.06f,
                                                 0.30f * day + 0.10f, 1.0f});

            commands.bind_pipeline(*pipeline);
            commands.bind_vertex_buffer(*vertex_buffer);
            commands.set_viewport(0.0f, 0.0f, static_cast<f32>(device.width()),
                                  static_cast<f32>(device.height()));
            commands.set_scissor(0, 0, device.width(), device.height());
            commands.draw(3);

            commands.end_rendering();
            commands.transition(backbuffer, rhi::TextureLayout::Present);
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

    pipeline.reset();
    vertex_buffer.reset();
    device.destroy();
    window.destroy();
    platform::Window::shutdown();
    log_shutdown();
    return 0;
}
