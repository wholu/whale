// Lantern Rift - the frame loop.
//
// This file is deliberately thin: it owns the window, the device, the clock and the capture flags, and nothing
// else. Everything the frame *means* lives elsewhere - rules in `whale::gameplay`, the rift in `level.cpp`, input
// mapping in `player.cpp`, the text in `hud.cpp` - so a headless capture and an interactive run differ only in
// where the input came from.

#include "hud.h"
#include "level.h"
#include "player.h"
#include "bloom.h"
#include "embers.h"
#include "flora.h"
#include "scene_render.h"
#include "sun_shadows.h"

#include "whale/core/Log.h"
#include "whale/golden/Image.h"
#include "whale/gameplay/GameSession.h"
#include "whale/platform/Window.h"
#include "whale/rhi/Device.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <memory>
#include <string>
#include <vector>

using namespace whale;
using namespace lantern_rift;

namespace {

struct Options {
    u32 frames = 0;
    bool headless = false;
    bool deterministic = false;
    u32 seed = 20260101u;
    f32 time_limit = 180.0f;
    bool validation = kDebugBuild;
    // Captures the graded frame to a PNG after `frames` frames. This exists so the look can be judged from pixels
    // rather than from a description: every art change in this project is checked this way.
    std::string dump_frame;
    u32 width = 1280;
    u32 height = 720;
    // Capture helpers: a frame is worth judging from more than the spawn point, so the pose can be moved without a
    // keyboard. 0 means "leave the level's own spawn alone".
    bool rocks = true;
    bool pose_given = false;
    f32 pose_x = 0.0f;
    f32 pose_z = 0.0f;
    f32 pose_yaw = 0.0f;
    f32 pose_pitch = 0.0f;
    // Supersample factor: 1.0 renders at the display size, 1.5 renders 2.25x the pixels and downsamples.
    f32 ssaa = 1.4f;
};

Options parse_options(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const char* arg = argv[index];
        if (std::strcmp(arg, "--frames") == 0 && index + 1 < argc) {
            options.frames = static_cast<u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(arg, "--pose") == 0 && index + 5 < argc) {
            options.pose_given = true;
            options.pose_x = static_cast<f32>(std::strtod(argv[++index], nullptr));
            options.pose_z = static_cast<f32>(std::strtod(argv[++index], nullptr));
            options.pose_yaw = static_cast<f32>(std::strtod(argv[++index], nullptr));
            options.pose_pitch = static_cast<f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(arg, "--width") == 0 && index + 1 < argc) {
            options.width = static_cast<u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(arg, "--height") == 0 && index + 1 < argc) {
            options.height = static_cast<u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(arg, "--seed") == 0 && index + 1 < argc) {
            options.seed = static_cast<u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(arg, "--time") == 0 && index + 1 < argc) {
            options.time_limit = static_cast<f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(arg, "--dump-frame") == 0 && index + 1 < argc) {
            options.dump_frame = argv[++index];
        } else if (std::strcmp(arg, "--ssaa") == 0 && index + 1 < argc) {
            options.ssaa = std::strtof(argv[++index], nullptr);
        } else if (std::strcmp(arg, "--no-rocks") == 0) {
            options.rocks = false;
        } else if (std::strcmp(arg, "--headless") == 0) {
            options.headless = true;
        } else if (std::strcmp(arg, "--deterministic") == 0) {
            options.deterministic = true;
        } else if (std::strcmp(arg, "--no-validation") == 0) {
            options.validation = false;
        } else if (std::strcmp(arg, "--validation") == 0) {
            options.validation = true;
        } else if (std::strcmp(arg, "--help") == 0) {
            std::printf("usage: lantern_rift [--frames N] [--seed N] [--time SECONDS] [--headless]\n"
                        "                    [--deterministic] [--validation|--no-validation]\n");
        }
    }
    return options;
}

// A capture run must not depend on the wall clock: the same frame count has to produce the same game state, or a
// hash comparison says nothing. Interactive runs use the real delta.
f32 frame_delta(const Options& options) { return options.deterministic ? (1.0f / 60.0f) : 0.0f; }

} // namespace

int main(int argc, char** argv) {
    log_init("lantern-rift", LogLevel::Info);
    const Options options = parse_options(argc, argv);

    // The game keeps its shaders in their own directory: a flat `shaders/` shares names with the engine and the
    // later copy silently wins, which is how a game `sky.frag` once replaced the IBL sky shader.
    const std::filesystem::path shader_dir =
        std::filesystem::path(argv[0]).parent_path() / "shaders" / "lantern-rift";

    if (!platform::Window::initialize()) {
        WHALE_LOG_ERROR("app", "failed to initialize the platform");
        log_shutdown();
        return 1;
    }
    platform::Window window;
    platform::WindowDesc window_desc;
    window_desc.width = options.width;
    window_desc.height = options.height;
    window_desc.title = "Lantern Rift";
    window_desc.hidden = options.headless;
    // A capture must not depend on swapchain acquire/present, so the window is hidden and fixed-size; the device
    // still needs the surface, which is why the window exists at all.
    window_desc.resizable = !options.headless;
    if (!window.create(window_desc)) {
        WHALE_LOG_ERROR("app", "failed to create the window");
        log_shutdown();
        return 1;
    }

    rhi::Device device;
    rhi::DeviceDesc device_desc;
    device_desc.window_handle = window.native_handle();
    device_desc.width = window.width();
    device_desc.height = window.height();
    device_desc.enable_validation = options.validation;
    device_desc.application_name = "lantern-rift";
    if (!device.create(device_desc)) {
        WHALE_LOG_ERROR("app", "failed to create the device");
        window.destroy();
        platform::Window::shutdown();
        log_shutdown();
        return 1;
    }
    if (!options.headless) {
        // Relative mouse: the pointer is hidden and locked, so look input is a delta rather than a cursor position
        // that stops at the window edge.
        window.set_mouse_capture(true);
    }
    WHALE_LOG_INFO("app", "device {}x{}, vendored shaders at {}", device.width(), device.height(),
                 shader_dir.string());

    // The rift and the run. The session owns the clock and the pickups; the player owns the body.
    const Level level = build_level(options.seed);
    gameplay::GameSession session(options.time_limit);
    for (const Lantern& lantern : level.lanterns) {
        session.add_collectible(lantern.position, lantern.radius);
    }
    PlayerRuntime player;
    spawn_player(player, level);
    if (options.pose_given) {
        player.state.position = Vec3{options.pose_x, 0.0f, options.pose_z};
        player.state.position.y = ground_height(level, player.state.position);
        player.state.yaw = options.pose_yaw;
        player.state.pitch = options.pose_pitch;
        player.camera = gameplay::camera_for(player.state, player.config);
    }

    // Owned through a pointer so it can be released before the device: a buffer and a pipeline outliving the
    // device are four leaked objects in the validation log.
    // The sun shadow map is created first because the geometry pipelines bind its descriptor set: the map is baked
    // once, and every surface that receives a shadow names it.
    std::unique_ptr<SunShadows> sun_shadows = std::make_unique<SunShadows>();
    if (!sun_shadows->create(device, shader_dir)) {
        sun_shadows.reset();
    }
    rhi::DescriptorSetLayout* shadow_layout = sun_shadows ? sun_shadows->layout() : nullptr;
    rhi::DescriptorSet* shadow_set = sun_shadows ? sun_shadows->set() : nullptr;

    std::unique_ptr<SceneRender> scene = std::make_unique<SceneRender>();
    const bool scene_ready = scene->create(device, level, shader_dir, options.rocks, shadow_layout, shadow_set);
    if (!scene_ready) {
        WHALE_LOG_WARN("render", "the rift could not be uploaded; drawing the clear colour only");
    }
    // Vegetation is optional in the same way: a failure costs the grass, not the frame.
    std::unique_ptr<Flora> flora = std::make_unique<Flora>();
    if (!flora->create(device, level, shader_dir, sun_shadows.get())) {
        flora.reset();
    }

    // Embers are optional: without them the rift still draws, it just loses the sparks.
    std::unique_ptr<Embers> embers = std::make_unique<Embers>();
    if (!embers->create(device, level, shader_dir)) {
        flora.reset();
    embers.reset();
    }

    // The post chain owns the HDR target the rift renders into; when it fails the frame falls back to drawing
    // straight to the backbuffer, ungraded but correct.
    std::unique_ptr<PostChain> post = std::make_unique<PostChain>();
    if (!post->create(device, shader_dir, device.width(), device.height(), device.swapchain_format(),
                      options.ssaa)) {
        post.reset();
    }
    // Capture plumbing: an offscreen target that the composite writes into and a staging buffer it is copied
    // through. Created only when a capture was requested.
    std::unique_ptr<rhi::Texture> capture_target;
    std::unique_ptr<rhi::Buffer> capture_staging;
    rhi::ReadbackTicket capture_ticket;
    bool capture_pending = false;
    if (!options.dump_frame.empty()) {
        rhi::TextureDesc capture_desc;
        capture_desc.width = device.width();
        capture_desc.height = device.height();
        capture_desc.format = device.swapchain_format();
        capture_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc;
        capture_desc.name = "lantern_capture";
        capture_target = device.create_texture(capture_desc);
        const u32 bytes = device.width() * device.height() * 4u;
        capture_staging = device.create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
        if (!capture_target || !capture_staging) {
            WHALE_LOG_ERROR("app", "could not allocate the capture target");
            capture_target.reset();
            capture_staging.reset();
        }
    }

    bool gate_open = false;
    u32 rendered_frames = 0;
    bool quit = false;
    f32 run_time = 0.0f;
    HudModel hud = build_hud(session, level, run_time, options.time_limit);

    const auto start_wall = std::chrono::steady_clock::now();
    auto previous_wall = start_wall;

    bool shadows_baked = false;
    while (!quit && !window.should_close()) {
        window.poll_events();

        u32 resize_width = 0u;
        u32 resize_height = 0u;
        if (window.consume_resize(resize_width, resize_height)) {
            device.resize(resize_width, resize_height);
            if (post) {
                // The HDR target has to follow the swapchain, or the composite reads a stale size.
                post->resize(device, device.width(), device.height());
            }
        }

        // Time: real in an interactive run, fixed in a capture.
        f32 dt = frame_delta(options);
        if (dt <= 0.0f) {
            const auto now = std::chrono::steady_clock::now();
            dt = std::min(std::chrono::duration<f32>(now - previous_wall).count(), 0.1f);
            previous_wall = now;
        }
        if (dt <= 0.0f) {
            dt = 1.0f / 60.0f;
        }

        // Input: the game reads intents, never scancodes. A capture passes none, which is why its frames are
        // comparable to each other.
        InputState input;
        if (!options.headless && !options.deterministic) {
            input.forward = window.key_down(platform::Key::W);
            input.back = window.key_down(platform::Key::S);
            input.left = window.key_down(platform::Key::A);
            input.right = window.key_down(platform::Key::D);
            input.jump = window.key_down(platform::Key::Space);
            input.run = window.key_down(platform::Key::LeftShift);
            input.restart = window.key_down(platform::Key::R);
            // Sensitivity is per-radian-of-mouse: the same value feels identical at any window size.
            f32 mouse_x = 0.0f;
            f32 mouse_y = 0.0f;
            window.mouse_delta(mouse_x, mouse_y);
            input.look_yaw = mouse_x * 0.0022f;
            input.look_pitch = -mouse_y * 0.0022f;
            quit = window.key_down(platform::Key::Escape);
        }
        if (input.restart) {
            session.reset();
            gate_open = false;
            run_time = 0.0f;
            spawn_player(player, level);
        }

        update_player(player, input, level, dt);
        run_time += dt;
        const u32 collected = session.update(dt, player.state);
        if (collected > 0u) {
            WHALE_LOG_INFO("game", "lantern lit: {} / {}", session.taken(), session.total());
        }
        if (!gate_open && session.taken() >= level.lanterns_needed && level.lanterns_needed > 0u) {
            gate_open = true;
            WHALE_LOG_INFO("game", "the gate opens at {:.1f}s", run_time);
        }
        hud = build_hud(session, level, run_time, options.time_limit);

        if (device.begin_frame()) {
            // The frame itself: clear to the grade's target. The scene passes and the film grade land here next;
            // until they do, the capture still proves the loop, the clock and the rules.
            rhi::CommandList& commands = device.command_list();
            rhi::Texture& backbuffer = device.backbuffer();
            const f32 warmth = hud.progress;
            const rhi::ClearColor clear{0.03f + 0.16f * warmth, 0.035f + 0.10f * warmth,
                                        0.05f + 0.06f * warmth, 1.0f};
            const bool graded = post != nullptr;
            // The shadow map is rendered on the first frame and never again: nothing it covers moves. It has to be
            // laid down before any colour pass opens, because the geometry pipelines sample it from then on.
            if (sun_shadows && !shadows_baked && scene_ready) {
                sun_shadows->render(commands, scene->vertex_buffer(), static_cast<u32>(scene->vertex_count()),
                                    flora ? &flora->vertex_buffer() : nullptr,
                                    flora ? static_cast<u32>(flora->vertex_count()) : 0u);
                shadows_baked = true;
            }
            rhi::Texture& composite_destination = capture_target ? *capture_target : backbuffer;
            if (graded) {
                commands.transition(*post->scene_target(), rhi::TextureLayout::ColorAttachment);
                commands.transition(*post->depth_target(), rhi::TextureLayout::DepthAttachment);
                commands.begin_rendering(*post->scene_target(), post->depth_target(), false, clear, false);
            } else {
                commands.transition(backbuffer, rhi::TextureLayout::ColorAttachment);
                commands.begin_backbuffer_rendering(false, clear);
            }
            const f32 aspect = static_cast<f32>(device.width()) / static_cast<f32>(device.height());
            if (scene_ready) {
                const Mat4 view = Mat4::look_at_rh(player.camera.eye,
                                                   player.camera.eye + player.camera.forward, {0, 1, 0});
                const Mat4 proj = Mat4::perspective_rh_zo(1.15f, aspect, 0.05f, 400.0f);
                // Viewport and scissor first: the sky draw is the first draw of the frame, and both states are
                // dynamic, so drawing before setting them is a validation error rather than a default.
                // Vulkan's clip space has +Y down while the camera basis here is Y up, so the scene pass is flipped
                // once at the viewport rather than in every shader: a negative viewport height turns the image the
                // right way round, and the post passes (which work in texture space) are untouched by it.
                // The scene renders at the supersampled size; the composite and the edge blend run at the display
                // size, so the downsample is the bilinear tap the composite already does.
                const u32 scene_width = post ? post->render_width() : device.width();
                const u32 scene_height = post ? post->render_height() : device.height();
                commands.set_viewport(0.0f, static_cast<f32>(scene_height), static_cast<f32>(scene_width),
                                      -static_cast<f32>(scene_height));
                commands.set_scissor(0, 0, scene_width, scene_height);
                const f32 tan_half = std::tan(1.15f * 0.5f);
                SkyPush sky{};
                sky.forward = Vec4{player.camera.forward.x, player.camera.forward.y,
                                   player.camera.forward.z, 1.0f};
                sky.right = Vec4{player.camera.right.x, player.camera.right.y, player.camera.right.z, 0.10f};
                sky.up = Vec4{0.0f, 1.0f, 0.0f, run_time};
                sky.params = Vec4{tan_half, aspect, 0.0f, 0.0f};
                scene->draw_sky(commands, sky);

                ScenePushConstants push{};
                push.view_proj = proj * view;
                nearest_lanterns(level.lanterns, player.camera.eye, push.lantern);
                push.camera = Vec4{player.camera.eye.x, player.camera.eye.y, player.camera.eye.z, 4.0f};
                push.tint = Vec4{0.55f, 0.48f, 0.42f, 0.10f};
                scene->draw(commands, push);
                if (flora) {
                    FloraPush flora_push{};
                    flora_push.view_proj = push.view_proj;
                    flora_push.view = Vec4{player.camera.forward.x, player.camera.forward.y,
                                           player.camera.forward.z, 0.24f};
                    flora_push.wind = Vec4{0.22f, run_time, 0.55f, 0.0f};
                    flora_push.camera = Vec4{player.camera.eye.x, player.camera.eye.y,
                                             player.camera.eye.z, 1.0f};
                    flora->draw(commands, flora_push);
                }
                if (embers) {
                    EmberPush ember_push{};
                    ember_push.view_proj = push.view_proj;
                    ember_push.right = Vec4{player.camera.right.x, player.camera.right.y,
                                            player.camera.right.z, 0.035f};
                    ember_push.up = Vec4{0.0f, 1.0f, 0.0f, run_time};
                    ember_push.camera = Vec4{player.camera.eye.x, player.camera.eye.y,
                                             player.camera.eye.z, 0.0f};
                    embers->draw(commands, ember_push);
                }
            }
            commands.end_rendering();
            if (graded) {
                CompositePush composite{};
                composite.params = Vec4{1.45f, 0.70f, 0.020f, 0.55f};
                composite.timing = Vec4{run_time, aspect, 0.0f, 0.0f};
                post->resolve(commands, composite_destination, composite);
            }
            // The backbuffer is still presented during a capture frame: the copied image is the offscreen target,
            // but the swapchain image was still acquired and must be handed back in the present layout.
            commands.transition(backbuffer, rhi::TextureLayout::Present);
            if (capture_target) {
                capture_pending = device.capture_texture(*capture_target, *capture_staging, 0, &capture_ticket);
            }
            device.end_frame();
            ++rendered_frames;

            if (capture_pending && (options.frames == 0u || rendered_frames >= options.frames)) {
                const rhi::ReadbackStatus status = device.wait_readback(capture_ticket);
                if (status != rhi::ReadbackStatus::Ok) {
                    WHALE_LOG_ERROR("app", "the capture did not complete");
                } else {
                    const usize byte_count =
                        static_cast<usize>(device.width()) * device.height() * 4u;
                    std::vector<u8> pixels(byte_count);
                    if (device.read_buffer(*capture_staging, capture_ticket, pixels.data(), byte_count)) {
                        // The swapchain format is BGRA; the PNG writer wants RGBA.
                        for (usize index = 0; index + 3 < pixels.size(); index += 4) {
                            std::swap(pixels[index], pixels[index + 2]);
                        }
                        std::string error;
                        if (golden::write_png(options.dump_frame, device.width(), device.height(), pixels,
                                              false, &error)) {
                            WHALE_LOG_INFO("app", "wrote frame to '{}'", options.dump_frame);
                        } else {
                            WHALE_LOG_ERROR("app", "failed to write '{}': {}", options.dump_frame, error);
                        }
                    }
                }
                capture_pending = false;
                break;
            }
        }

        if ((rendered_frames % 60u) == 0u) {
            for (const std::string& line : hud_lines(hud)) {
                WHALE_LOG_INFO("hud", "{}", line);
            }
        }
        if (options.frames != 0u && rendered_frames >= options.frames) {
            break;
        }
    }

    device.wait_idle();
    const f64 seconds = std::chrono::duration<f64>(std::chrono::steady_clock::now() - start_wall).count();
    WHALE_LOG_INFO("app", "{} frame(s) in {:.2f}s, outcome {}, gate {}", rendered_frames, seconds,
                 gameplay::game_outcome_name(session.outcome()), gate_open ? "open" : "closed");

    flora.reset();
    embers.reset();
    capture_staging.reset();
    capture_target.reset();
    post.reset();
    scene.reset();
    sun_shadows.reset();
    device.destroy();
    window.destroy();
    platform::Window::shutdown();
    log_shutdown();
    return 0;
}
