#include "whale/game/GameApp.h"

#include "whale/audio/AudioClip.h"
#include "whale/audio/AudioDevice.h"
#include "whale/audio/AudioMixer.h"
#include "whale/asset/Wav.h"
#include "whale/core/Log.h"
#include "whale/core/Time.h"
#include "whale/game/CookedContent.h"
#include "whale/game/CutscenePlayer.h"
#include "whale/game/GameRenderer.h"
#include "whale/game/GameScripts.h"
#include "whale/game/GameWorld.h"
#include "whale/game/HeadlessRunner.h"
#include "whale/game/InputMapping.h"
#include "whale/game/Localization.h"
#include "whale/game/LocalServices.h"
#include "whale/game/MosaicDraw.h"
#include "whale/game/MosaicTraversal.h"
#include "whale/game/RotatingLog.h"
#include "whale/game/SaveGame.h"
#include "whale/game/SceneSource.h"
#include "whale/game/ScreenshotCapture.h"
#include "whale/game/ServicesSetup.h"
#include "whale/game/Settings.h"
#include "whale/game/SpringArm.h"
#include "whale/game/VehicleCamera.h"
#include "whale/platform/Window.h"
#include "whale/profiling/Bench.h"
#include "whale/profiling/Counters.h"
#include "whale/renderer/Camera.h"
#include "whale/renderer/Profiler.h"
#include "whale/rhi/Device.h"
#include "whale/scene/Scene.h"
#include "whale/ui/ImGuiLayer.h"
#include "whale/golden/Image.h"
#include "whale/ui/UiRenderer.h"
#include "whale/ui/UiTheme.h"
#include "imgui.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <vulkan/vulkan.h>

namespace whale::game {
namespace {

constexpr f32 kFixedStep = 1.0f / 60.0f;
constexpr f32 kPi = 3.14159265358979323846f;

bool write_capture_png(const std::filesystem::path& path, std::span<const u8> pixels, u32 width,
                       u32 height, bool bgra) {
    std::vector<u8> rgba(static_cast<usize>(width) * height * 4u);
    for (u32 row = 0; row < height; ++row) {
        for (u32 x = 0; x < width; ++x) {
            const usize source = (static_cast<usize>(row) * width + x) * 4u;
            const usize target = (static_cast<usize>(row) * width + x) * 4u;
            const u8* texel = pixels.data() + source;
            rgba[target + 0] = bgra ? texel[2] : texel[0];
            rgba[target + 1] = texel[1];
            rgba[target + 2] = bgra ? texel[0] : texel[2];
            rgba[target + 3] = 255;
        }
    }
    return golden::write_png(path, width, height, rgba, false);
}

std::unique_ptr<AudioClip> make_footstep_clip() {
    constexpr u32 kSampleRate = 48000;
    constexpr u32 kFrames = 3600; // 75 ms
    std::vector<f32> pcm(static_cast<usize>(kFrames) * 2u, 0.0f);
    for (u32 frame = 0; frame < kFrames; ++frame) {
        const f32 time = static_cast<f32>(frame) / static_cast<f32>(kSampleRate);
        const f32 envelope = std::exp(-time * 55.0f);
        const f32 body = std::sin(2.0f * kPi * 150.0f * time) * 0.55f +
                         std::sin(2.0f * kPi * 310.0f * time) * 0.25f +
                         std::sin(2.0f * kPi * 770.0f * time) * 0.12f;
        const f32 value = body * envelope * 0.28f;
        pcm[static_cast<usize>(frame) * 2u] = value;
        pcm[static_cast<usize>(frame) * 2u + 1u] = value;
    }
    return AudioClip::from_pcm(std::move(pcm), 2, kSampleRate);
}

void apply_display_mode(platform::Window& window, DisplayMode mode) {
    // One implementation for the settings menu, the F11 hotkey and startup:
    // the platform layer owns the display-mode switch, so the game never talks
    // to SDL directly and a headless build (null window) is a no-op.
    switch (mode) {
    case DisplayMode::Windowed:
        (void)window.set_mode(platform::WindowMode::Windowed);
        break;
    case DisplayMode::Borderless:
        (void)window.set_mode(platform::WindowMode::Borderless);
        break;
    case DisplayMode::Fullscreen:
        (void)window.set_mode(platform::WindowMode::ExclusiveFullscreen);
        break;
    }
}

// F11 cycles windowed -> borderless -> exclusive, which is the order most
// players try. The chosen mode is persisted by the caller.
[[nodiscard]] DisplayMode next_display_mode(DisplayMode mode) noexcept {
    switch (mode) {
    case DisplayMode::Windowed:
        return DisplayMode::Borderless;
    case DisplayMode::Borderless:
        return DisplayMode::Fullscreen;
    case DisplayMode::Fullscreen:
        return DisplayMode::Windowed;
    }
    return DisplayMode::Windowed;
}

void draw_crosshair() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 center{viewport->Pos.x + viewport->Size.x * 0.5f, viewport->Pos.y + viewport->Size.y * 0.5f};
    ImDrawList* draw_list = ImGui::GetForegroundDrawList();
    const ImU32 color = IM_COL32(235, 235, 235, 180);
    draw_list->AddLine(ImVec2(center.x - 9.0f, center.y), ImVec2(center.x + 9.0f, center.y), color, 1.5f);
    draw_list->AddLine(ImVec2(center.x, center.y - 9.0f), ImVec2(center.x, center.y + 9.0f), color, 1.5f);
}

struct HudState {
    f32 fps = 0.0f;
    f32 frame_ms = 0.0f;
    u64 tick = 0;
    u32 draw_calls = 0;
    u32 passes = 0;
    const char* content_mode = "source";
    u32 cooked_draws = 0;
    bool vehicle_mode = false;
    // Counts, formatted by the catalog entry rather than concatenated here; empty
    // when no services backend is installed.
    std::string achievements_unlocked;
    std::string achievements_total;
    // The font atlas actually in use, so a support log answers "why are my glyphs
    // boxes" without a rebuild.
    std::string font_name;
    // Recent unlock, shown for a few seconds under the HUD.
    std::string toast;
    const GameWorld* world = nullptr;
    const GameScriptStatus* scripts = nullptr;
};

namespace {

// Locale-aware numbers. The translated string owns the layout and the engine only
// supplies the digits, so a language may put the unit first.
[[nodiscard]] std::string fmt_fixed(f64 value, int decimals) {
    char buffer[64] = {};
    std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, static_cast<double>(value));
    return buffer;
}

[[nodiscard]] std::string fmt_int(i64 value) {
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(value));
    return buffer;
}

} // namespace

void draw_hud(const HudState& hud, Settings& settings, Localization& l10n, bool paused,
              bool& settings_changed, bool& save_requested, bool& quit_requested,
              bool& language_changed, std::string& status) {
    ImGui::SetNextWindowPos(ImVec2(14.0f, 14.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    constexpr ImGuiWindowFlags kHudFlags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##whale_hud", nullptr, kHudFlags)) {
        // TextUnformatted, not Text: a translation containing '%' must never be read
        // as a printf format string.
        ImGui::TextUnformatted(l10n.tr("hud.title").c_str());
        ImGui::TextUnformatted(
            l10n.tr("hud.stats", {{"fps", fmt_fixed(hud.fps, 1)}, {"ms", fmt_fixed(hud.frame_ms, 2)}})
                .c_str());
        ImGui::TextUnformatted(l10n.tr("hud.tick",
                                       {{"tick", fmt_int(static_cast<i64>(hud.tick))},
                                        {"draws", fmt_int(hud.draw_calls)},
                                        {"passes", fmt_int(hud.passes)}})
                                   .c_str());
        ImGui::TextDisabled("%s", l10n.tr("hud.content", {{"mode", hud.content_mode},
                                                          {"cooked", fmt_int(hud.cooked_draws)}})
                                      .c_str());
        if (hud.scripts != nullptr && hud.scripts->active) {
            ImGui::TextDisabled(
                "%s", l10n.tr("hud.scripts", {{"generation", fmt_int(hud.scripts->player_generation)},
                                              {"reloads", fmt_int(hud.scripts->reload_count)}})
                          .c_str());
            if (!hud.scripts->last_error.empty()) {
                ImGui::TextDisabled(
                    "%s", l10n.tr("hud.script_error", {{"error", hud.scripts->last_error}}).c_str());
            }
        } else {
            ImGui::TextDisabled("%s", l10n.tr("hud.scripts_off").c_str());
        }
        if (hud.world != nullptr) {
            if (hud.vehicle_mode && hud.world->has_vehicle()) {
                const VehicleState& vehicle = hud.world->vehicle();
                ImGui::TextUnformatted(l10n.tr("hud.vehicle",
                                               {{"speed", fmt_fixed(vehicle.speed, 1)},
                                                {"kmh", fmt_fixed(vehicle.speed * 3.6f, 0)},
                                                {"gear", fmt_int(vehicle.gear)}})
                                           .c_str());
                ImGui::TextUnformatted(
                    l10n.tr("hud.vehicle_detail",
                            {{"rpm", fmt_fixed(vehicle.engine_rpm, 0)},
                             {"state", l10n.tr(vehicle.on_ground ? "hud.grounded" : "hud.airborne")},
                             {"wheels", fmt_int(vehicle.wheel_count)}})
                        .c_str());
            } else {
                const PlayerState& player = hud.world->player();
                const char* motion = player.running ? "hud.motion_run"
                                                    : (player.moving ? "hud.motion_walk" : "hud.motion_idle");
                const std::string state = l10n.tr(motion) + " " +
                                          l10n.tr(player.on_ground ? "hud.grounded" : "hud.airborne");
                ImGui::TextUnformatted(
                    l10n.tr("hud.player", {{"speed", fmt_fixed(player.speed, 2)}, {"state", state}})
                        .c_str());
                ImGui::TextDisabled(
                    "%s", l10n.tr("hud.nav", {{"status", hud.world->navigation_status_text()}}).c_str());
            }
        }
        if (!hud.achievements_unlocked.empty()) {
            ImGui::TextUnformatted(l10n.tr("hud.achievements", {{"unlocked", hud.achievements_unlocked},
                                                                {"total", hud.achievements_total}})
                                       .c_str());
        }
        if (!hud.font_name.empty()) {
            ImGui::TextDisabled("font: %s", hud.font_name.c_str());
        }
        ImGui::Separator();
        ImGui::TextDisabled("%s", l10n.tr("hud.controls_move").c_str());
        ImGui::TextDisabled("%s", l10n.tr("hud.controls_camera").c_str());
        if (!status.empty()) {
            ImGui::TextDisabled("%s", status.c_str());
        }
    }
    ImGui::End();

    if (!hud.toast.empty()) {
        // Bottom-centre, above the crosshair: visible without covering the HUD.
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        const float scale = ImGui::GetFontSize() / 16.0f;
        const ImVec2 size = ImGui::CalcTextSize(hud.toast.c_str());
        const ImVec2 position{viewport->Pos.x + (viewport->Size.x - size.x) * 0.5f,
                              viewport->Pos.y + viewport->Size.y - 96.0f * scale};
        ImGui::GetBackgroundDrawList()->AddRectFilled(
            ImVec2(position.x - 10.0f * scale, position.y - 6.0f * scale),
            ImVec2(position.x + size.x + 10.0f * scale, position.y + size.y + 6.0f * scale),
            IM_COL32(12, 16, 24, 190), 4.0f * scale);
        ImGui::GetBackgroundDrawList()->AddText(position, IM_COL32(255, 226, 138, 255),
                                                hud.toast.c_str());
    }

    if (!paused) {
        draw_crosshair();
    }

    if (paused) {
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        const ImVec2 center{viewport->Pos.x + viewport->Size.x * 0.5f,
                            viewport->Pos.y + viewport->Size.y * 0.5f};
        ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowBgAlpha(0.94f);
        if (ImGui::Begin(l10n.tr("menu.paused").c_str(), nullptr,
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse |
                             ImGuiWindowFlags_NoSavedSettings)) {
            ImGui::TextUnformatted(l10n.tr("menu.paused").c_str());
            ImGui::Separator();
            if (ImGui::Button(l10n.tr("menu.resume").c_str(), ImVec2(260.0f, 0.0f))) {
                paused = false;
            }
            if (ImGui::Button(l10n.tr("menu.save").c_str(), ImVec2(260.0f, 0.0f))) {
                save_requested = true;
            }
            if (ImGui::CollapsingHeader(l10n.tr("menu.settings").c_str(),
                                        ImGuiTreeNodeFlags_DefaultOpen)) {
                if (ImGui::SliderFloat(l10n.tr("settings.resolution_scale").c_str(),
                                       &settings.resolution_scale, 0.35f, 2.0f, "%.2f")) {
                    settings_changed = true;
                }
                if (ImGui::Checkbox(l10n.tr("settings.vsync").c_str(), &settings.vsync)) {
                    settings_changed = true;
                }
                if (ImGui::SliderFloat(l10n.tr("settings.mouse_sensitivity").c_str(),
                                       &settings.mouse_sensitivity, 0.1f, 5.0f, "%.2f")) {
                    settings_changed = true;
                }
                if (ImGui::SliderFloat(l10n.tr("settings.master_volume").c_str(),
                                       &settings.master_volume, 0.0f, 1.0f, "%.2f")) {
                    settings_changed = true;
                }
                int display_mode = static_cast<int>(settings.display_mode);
                const std::string windowed = l10n.tr("display.windowed");
                const std::string fullscreen = l10n.tr("display.fullscreen");
                const std::string borderless = l10n.tr("display.borderless");
                const char* modes[] = {windowed.c_str(), fullscreen.c_str(), borderless.c_str()};
                if (ImGui::Combo(l10n.tr("settings.display_mode").c_str(), &display_mode, modes, 3)) {
                    settings.display_mode = static_cast<DisplayMode>(display_mode);
                    settings_changed = true;
                }
                // Language picker. Switching takes effect on the next frame and is
                // persisted with the rest of the settings; the font atlas is not
                // rebuilt, which is why a CJK fallback font is loaded up front.
                const auto languages = l10n.available_languages();
                int language_index = 0;
                for (usize index = 0; index < languages.size(); ++index) {
                    if (languages[index].id == l10n.language()) {
                        language_index = static_cast<int>(index);
                    }
                }
                if (ImGui::BeginCombo(l10n.tr("settings.language").c_str(),
                                      languages[static_cast<usize>(language_index)].native_name.c_str())) {
                    for (usize index = 0; index < languages.size(); ++index) {
                        const bool selected = static_cast<int>(index) == language_index;
                        if (ImGui::Selectable(languages[index].native_name.c_str(), selected)) {
                            if (l10n.set_language(languages[index].id)) {
                                language_changed = true;
                            }
                        }
                        if (selected) {
                            ImGui::SetItemDefaultFocus();
                        }
                    }
                    ImGui::EndCombo();
                }
                if (ImGui::Button(l10n.tr("settings.save").c_str())) {
                    settings_changed = true;
                }
            }
            ImGui::Separator();
            if (ImGui::Button(l10n.tr("menu.quit").c_str(), ImVec2(260.0f, 0.0f))) {
                quit_requested = true;
            }
        }
        ImGui::End();
    }
}

void log_content_fallbacks(const ContentDiagnostics& diagnostics) {
    for (const std::string& reason : diagnostics.fallback_reasons) {
        WHALE_LOG_WARN("game.content", "fallback: {}", reason);
    }
}

std::string read_environment(const char* name) {
#if defined(_WIN32)
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, name) == 0 && value != nullptr) {
        std::string result(value);
        std::free(value);
        return result;
    }
    return {};
#else
    const char* value = std::getenv(name);
    return value != nullptr ? value : "";
#endif
}

// Fills the parts of bench metadata that come from the live device and environment.
// Kept next to the benchmark loop so whale_game emits the same schema as whale_pbr.
void fill_bench_metadata(profiling::Metadata& meta, const rhi::Device& device,
                         const GameOptions& options, bool gpu_timing) {
    meta.date = profiling::iso_date_today();
    meta.git_commit = profiling::default_git_commit();
    meta.build_type = profiling::build_type_name();
    meta.compiler = profiling::compiler_name();
    const std::string preset = read_environment("WHALE_BENCH_PRESET");
    meta.preset = preset.empty() ? "none" : preset;
    const std::string power_plan = read_environment("WHALE_BENCH_POWER_PLAN");
    meta.power_plan = power_plan.empty() ? "unknown" : power_plan;
    meta.scene = "courtyard";
    meta.quality = "default";
    meta.present = "fifo";
    meta.label = options.bench_label;
    meta.width = device.width();
    meta.height = device.height();
    meta.seed = 1407;
    meta.run_index = options.bench_run_index;
    meta.scene_hash =
        profiling::hash_scene(meta.scene, meta.quality, meta.seed, meta.width, meta.height);
    meta.gpu_timing = gpu_timing;
    meta.render_off = false;
    meta.os = kPlatformWindows ? "Windows" : (kPlatformApple ? "macOS" : "Linux");

    const rhi::NativeDeviceHandles handles = device.native_handles();
    if (handles.physical_device != nullptr) {
        VkPhysicalDeviceDriverProperties driver_properties{};
        driver_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
        VkPhysicalDeviceProperties2 properties{};
        properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties.pNext = &driver_properties;
        vkGetPhysicalDeviceProperties2(static_cast<VkPhysicalDevice>(handles.physical_device),
                                       &properties);
        meta.adapter = properties.properties.deviceName;
        meta.vendor_id = properties.properties.vendorID;
        meta.device_id = properties.properties.deviceID;
        meta.api_version = properties.properties.apiVersion;
        char driver[64]{};
        std::snprintf(driver, sizeof(driver), "%u.%u.%u",
                      VK_VERSION_MAJOR(properties.properties.driverVersion),
                      VK_VERSION_MINOR(properties.properties.driverVersion),
                      VK_VERSION_PATCH(properties.properties.driverVersion));
        meta.driver = driver;
        meta.driver_info = std::string(driver_properties.driverName) + " " +
                           std::string(driver_properties.driverInfo);
    }
}

} // namespace

struct GameApp::Impl {
    GameOptions options;
    std::unique_ptr<RotatingLog> log;
    Settings settings;
    SaveGame save;
    bool save_loaded = false;

    SceneLoadResult scene_result;
    std::unique_ptr<GameWorld> world;
    std::unique_ptr<GameScripts> scripts;
    std::unique_ptr<GameRenderer> renderer;
    std::unique_ptr<CookedContent> content;
    ContentDiagnostics content_diagnostics;
    // Mosaic streams the authored cells into their own ECS scene. The draw
    // builder projects that scene's committed cells plus the partition's HLOD
    // handoff into instanced box buckets; the renderer uploads one instance
    // buffer per bucket.
    std::unique_ptr<MosaicSession> mosaic;
    Scene mosaic_scene;
    MosaicDrawBuilder mosaic_draw;
    MosaicDrawPlan mosaic_plan;
    Vec3 mosaic_capture_viewer{};
    bool mosaic_capture = false;
    f64 mosaic_log_accum = 0.0;
    std::unique_ptr<ui::ImGuiLayer> imgui;
    ui::UiRenderer ui_renderer;
    platform::Window window;
    rhi::Device device;
    // Declared after the device so its query pool is destroyed first.
    renderer::Profiler profiler;
    renderer::Camera camera;
    input::ActionMap action_map;
    input::InputSystem input;

    SpringArm arm;
    f32 camera_yaw = 0.0f;
    f32 camera_pitch = -0.22f;
    f32 camera_distance = 5.4f;

    SpringArm vehicle_arm;
    bool vehicle_mode = false;
    f32 vehicle_orbit_yaw = 0.0f;
    f32 vehicle_orbit_pitch = 0.0f;

    f32 fixed_accumulator = 0.0f;
    bool paused = false;
    bool quit = false;
    std::string status;
    FrameTimer timer;

    std::unique_ptr<AudioMixer> mixer;
    std::unique_ptr<AudioClipStore> clips;
    std::unique_ptr<IAudioDevice> audio_device;
    AudioClip* footstep_clip = nullptr;
    u64 next_footstep_source = 1;

    std::unique_ptr<rhi::Buffer> capture_buffer;
    bool capture_recorded = false;
    // Screenshot refusal guard (opt-in, default off): carries the final frame's
    // decision inputs from staging to the PNG write and accumulates a gated
    // diagnostic exit code without touching any non-screenshot exit path.
    int screenshot_exit = 0;
    bool screenshot_device_usable = false;
    bool screenshot_frame_rendered = false;
    bool screenshot_capture_accepted = false;

    // Pre-game cutscene (intro / publisher splash). The frame is uploaded into a
    // sampled texture and drawn fullscreen through the UI layer, which is how
    // every engine blits a video without a dedicated render pass.
    game::CutscenePlayer cutscene;
    std::unique_ptr<rhi::Texture> cutscene_texture;
    ImTextureID cutscene_texture_id = 0;
    u32 cutscene_texture_width = 0;
    u32 cutscene_texture_height = 0;
    std::unique_ptr<AudioClip> cutscene_audio;
    u64 cutscene_audio_source = 0;
    // The world is paused for the duration of a cutscene and restored after, so
    // the player never walks around behind a logo.
    bool cutscene_paused_world = false;
    std::string cutscene_error;

    f32 applied_resolution_scale = 1.0f;
    DisplayMode applied_display_mode = DisplayMode::Windowed;
    bool applied_vsync = true;
    bool initial_apply = true;

    [[nodiscard]] int run(const GameOptions& run_options);
    void apply_settings();
    void initialize_audio();
    void play_footstep(const FootstepEvent& event);
    void save_game();

    // UI language. Built from the compiled-in English table and then overridden by
    // the locale catalogs, so a missing or broken catalog degrades to English
    // rather than to raw keys.
    Localization localization;
    std::string locale_directory;

    // Achievements/stats/analytics. Null when no backend could be created, in
    // which case every gameplay call is skipped rather than branching.
    std::unique_ptr<LocalServices> services;
    f64 services_playtime = 0.0;
    // Total seconds earned in earlier sessions, so the stat is cumulative.
    i64 services_playtime_base = 0;
    i64 services_playtime_second = -1;
    Vec3 services_last_position{};
    bool services_tracked_position = false;
    bool services_moved = false;
    f64 services_toast_remaining = 0.0;
    std::string services_toast_text;

    // Cutscene lifecycle. start_cutscene() loads the container and its audio and
    // returns false with cutscene_error set; update_cutscene() advances the clock
    // and returns true on the frame the sequence ends; draw_cutscene() uploads
    // and blits the current frame.
    bool start_cutscene(const std::string& path);
    bool update_cutscene(f64 delta_seconds);
    void draw_cutscene();
    void stop_cutscene();

    // Platform services lifecycle. setup_services() never fails the launch: with
    // no manifest and no writable state path the game still runs, just without
    // progress.
    // Localisation + font setup. Called before the UI layer is created so the font
    // atlas is built once with the right coverage.
    void setup_localization(const GameOptions& run_options);
    [[nodiscard]] ui::FontSpec ui_font_spec() const;

    void setup_services(const GameOptions& run_options);
    void shutdown_services();
    // Award helper: unlocks, records the analytics event and shows a toast only
    // when the unlock is new.
    void award(const char* achievement_id);
    // Per-frame progress: playtime, distance, first-move and first-jump.
    void update_services(const input::PlayerIntent& player_intent, bool driving, f32 delta_seconds);
    // (unlocked, total) as strings, formatted by the caller's catalog entry.
    [[nodiscard]] std::pair<std::string, std::string> achievement_counts() const;
};

void GameApp::Impl::apply_settings() {
    settings.clamp();
    if (mixer) {
        (void)mixer->set_master_gain(settings.master_volume);
    }
    if (settings.display_mode != applied_display_mode) {
        apply_display_mode(window, settings.display_mode);
        applied_display_mode = settings.display_mode;
        WHALE_LOG_INFO("game.settings", "display mode: {}", display_mode_name(settings.display_mode));
    }
    const f32 scale = settings.resolution_scale;
    if (scale != applied_resolution_scale || initial_apply) {
        const u32 target_width =
            std::max(1u, static_cast<u32>(std::lround(static_cast<f64>(window.width()) * scale)));
        const u32 target_height =
            std::max(1u, static_cast<u32>(std::lround(static_cast<f64>(window.height()) * scale)));
        device.resize(target_width, target_height);
        applied_resolution_scale = scale;
        WHALE_LOG_INFO("game.settings", "resolution scale {:.2f} ({}x{})", static_cast<f64>(scale),
                     target_width, target_height);
    }
    if (settings.vsync != applied_vsync) {
        applied_vsync = settings.vsync;
        // The M14 RHI presents with VK_PRESENT_MODE_FIFO_KHR. Persisting the
        // request keeps it ready for a future present-mode setter; switching it
        // live would require an RHI change not available here.
        WHALE_LOG_INFO("game.settings", "v-sync request {} persisted (FIFO swapchain is fixed in this RHI)",
                     settings.vsync ? "on" : "off");
    }
    initial_apply = false;
}

void GameApp::Impl::initialize_audio() {
    mixer = std::make_unique<AudioMixer>();
    clips = std::make_unique<AudioClipStore>();
    AudioDeviceConfig config;
    config.allow_null_fallback = true;
    audio_device = create_audio_device(*mixer, config);
    if (audio_device != nullptr && audio_device->start()) {
        WHALE_LOG_INFO("game.audio", "audio backend: {}", audio_device->backend_name());
    } else {
        WHALE_LOG_WARN("game.audio", "audio device unavailable; running silent");
    }
    footstep_clip = clips->adopt("procedural:footstep", make_footstep_clip());
    if (footstep_clip == nullptr) {
        WHALE_LOG_WARN("game.audio", "failed to create the procedural footstep clip");
    }
    (void)mixer->set_master_gain(settings.master_volume);
}

void GameApp::Impl::play_footstep(const FootstepEvent& event) {
    if (mixer == nullptr || footstep_clip == nullptr) {
        return;
    }
    AudioPlayParams params;
    params.bus = AudioBus::SFX;
    params.gain_db = -14.0f;
    params.spatial = false;
    params.loop = false;
    params.pitch = event.npc ? 0.9f : 1.0f;
    (void)mixer->play(next_footstep_source++, *footstep_clip, params);
}

bool GameApp::Impl::start_cutscene(const std::string& path) {
    cutscene_error.clear();
    if (!cutscene.open(path, &cutscene_error)) {
        WHALE_LOG_ERROR("game.cutscene", "cannot open '{}': {}", path, cutscene_error);
        return false;
    }
    // Authored tracks are 16-bit PCM WAV; the container stores the file bytes so
    // the audio is not re-encoded on every cook.
    if (const std::span<const u8> track = cutscene.audio(); !track.empty()) {
        asset::WavPcm pcm;
        if (!asset::decode_wav(track, pcm, &cutscene_error)) {
            WHALE_LOG_WARN("game.cutscene", "audio track ignored: {}", cutscene_error);
        } else {
            cutscene_audio = AudioClip::from_pcm(std::move(pcm.samples), pcm.channels, pcm.sample_rate);
        }
    }
    cutscene.start();
    if (mixer != nullptr && cutscene_audio != nullptr) {
        AudioPlayParams params;
        params.bus = AudioBus::Music;
        params.spatial = false;
        params.loop = false;
        params.gain_db = 0.0f;
        if (mixer->play(++next_footstep_source, *cutscene_audio, params)) {
            cutscene_audio_source = next_footstep_source;
        }
    }
    // A cutscene is pre-game: stop the world so gameplay input cannot move the
    // player behind the frame.
    if (world != nullptr && !cutscene_paused_world) {
        world->set_paused(true);
        cutscene_paused_world = true;
        window.set_mouse_capture(false);
    }
    return true;
}

bool GameApp::Impl::update_cutscene(f64 delta_seconds) {
    if (!cutscene.active()) {
        return false;
    }
    // Any of Escape / Space / a click ends a skippable cutscene.
    const bool skip_input = input.action_pressed("Pause") || input.action_pressed("Jump") ||
                            input.action_pressed("CutsceneSkip") ||
                            (imgui != nullptr && ImGui::IsMouseClicked(ImGuiMouseButton_Left));
    if (skip_input) {
        cutscene.request_skip();
    }
    const bool ended = cutscene.update(delta_seconds);
    if (!ended) {
        return false;
    }
    WHALE_LOG_INFO("game.cutscene", "finished at {:.2f} s", static_cast<double>(cutscene.time()));
    if (mixer != nullptr && cutscene_audio_source != 0) {
        (void)mixer->stop(cutscene_audio_source);
        cutscene_audio_source = 0;
    }
    if (cutscene_paused_world && world != nullptr) {
        world->set_paused(paused);
        cutscene_paused_world = false;
        window.set_mouse_capture(!paused);
    }
    return true;
}

void GameApp::Impl::draw_cutscene() {
    if (imgui == nullptr || !cutscene.active()) {
        return;
    }
    const asset::Image* frame = cutscene.image(&cutscene_error);
    if (frame == nullptr || !frame->valid()) {
        return;
    }

    // (Re)create the target when the frame size changes: a cutscene whose
    // frames differ in size (a letterboxed last card) still plays.
    if (cutscene_texture == nullptr || cutscene_texture_width != frame->width ||
        cutscene_texture_height != frame->height) {
        if (cutscene_texture_id != 0) {
            imgui->remove_texture(cutscene_texture_id);
            cutscene_texture_id = 0;
        }
        rhi::TextureDesc desc;
        desc.width = frame->width;
        desc.height = frame->height;
        desc.format = rhi::TextureFormat::Rgba8Unorm;
        desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        desc.name = "cutscene-frame";
        cutscene_texture = device.create_texture(desc);
        if (cutscene_texture == nullptr) {
            WHALE_LOG_WARN("game.cutscene", "cannot create the frame texture");
            return;
        }
        cutscene_texture_id = imgui->add_texture(*cutscene_texture);
        cutscene_texture_width = frame->width;
        cutscene_texture_height = frame->height;
    }

    if (cutscene.consume_frame_change()) {
        if (!device.upload_texture(*cutscene_texture, frame->pixels.data(), frame->pixels.size())) {
            WHALE_LOG_WARN("game.cutscene", "frame upload failed at frame {}", cutscene.frame());
        }
    }

    // Cover the whole window and let the fade multiply the colour: ImGui has no
    // alpha blend against the swapchain, so the tint carries it.
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImU32 tint = IM_COL32(255, 255, 255, static_cast<int>(std::clamp(cutscene.alpha(), 0.0f, 1.0f) * 255.0f));
    ImDrawList* draw_list = ImGui::GetBackgroundDrawList();
    draw_list->AddImage(cutscene_texture_id, viewport->Pos,
                        ImVec2(viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y),
                        ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), tint);

    // Skip prompt, dimmed so it does not fight the frame. Right-aligned by the
    // measured width so a longer translation does not run off the screen.
    if (cutscene.options().skippable) {
        const std::string prompt = localization.tr("cutscene.skip");
        const ImVec2 size = ImGui::CalcTextSize(prompt.c_str());
        const ImVec2 pos(viewport->Pos.x + viewport->Size.x - size.x - 24.0f,
                         viewport->Pos.y + viewport->Size.y - 34.0f);
        draw_list->AddText(pos, IM_COL32(235, 235, 235, 150), prompt.c_str());
    }
}

void GameApp::Impl::stop_cutscene() {
    if (mixer != nullptr && cutscene_audio_source != 0) {
        (void)mixer->stop(cutscene_audio_source);
        cutscene_audio_source = 0;
    }
    if (cutscene_texture_id != 0 && imgui != nullptr) {
        imgui->remove_texture(cutscene_texture_id);
        cutscene_texture_id = 0;
    }
    cutscene_texture.reset();
    cutscene_texture_width = 0;
    cutscene_texture_height = 0;
    cutscene_audio.reset();
    cutscene.close();
    if (cutscene_paused_world && world != nullptr) {
        world->set_paused(paused);
        cutscene_paused_world = false;
    }
}

void GameApp::Impl::save_game() {
    if (world == nullptr) {
        return;
    }
    SaveGame state;
    state.tick_count = world->tick_count();
    state.play_time_seconds = static_cast<f64>(state.tick_count) / 60.0;
    state.player_position = world->player().position;
    state.player_yaw = world->player().yaw;
    state.checkpoint = "courtyard";
    state.settings = settings;
    // v5: embed a mid-flight rewind so loading this save can resume the live
    // simulation instead of only teleporting the player (the caller decides
    // whether to apply it). Failure to encode leaves the progress document intact.
    (void)state.attach_simulator_snapshot(world->capture_simulator_snapshot());
    std::string error;
    if (state.save(options.save_path, &error)) {
        save = state;
        save_loaded = true;
        status = "Saved " + options.save_path;
        WHALE_LOG_INFO("game.save", "wrote '{}' at tick {}", options.save_path, state.tick_count);
    } else {
        status = "Save failed: " + error;
        WHALE_LOG_ERROR("game.save", "failed to write '{}': {}", options.save_path, error);
    }
}

void GameApp::Impl::setup_localization(const GameOptions& run_options) {

    // narrowed chain and placeholder take effect on the next refresh / switch.
    set_locale_never_native_enabled(read_environment("WHALE_LOCALE_NEVER_NATIVE") == "1");
    const std::string configured_placeholder = read_environment("WHALE_LOCALE_PLACEHOLDER_KEY");
    set_placeholder_config(configured_placeholder.empty() ? std::string(default_placeholder_key())
                                                          : configured_placeholder);
    refresh_placeholder_config();

    localization = make_default_localization();

    locale_directory = run_options.locale_dir.empty()
                           ? (std::filesystem::path(options.asset_root) / "locale").string()
                           : run_options.locale_dir;
    // Registered so a full refresh can re-read the same catalogs under the gate.
    set_locale_refresh_directory(locale_directory);
    std::string error;
    if (localization.load_directory(locale_directory, &error)) {
        WHALE_LOG_INFO("game.locale", "'{}': {} language(s) loaded", locale_directory,
                     localization.available_languages().size());
    } else {
        // Not fatal: the built-in English table covers every key the UI draws.
        WHALE_LOG_INFO("game.locale", "no catalog from '{}' ({}); using built-in English",
                     locale_directory, error);
    }

    const std::string requested = run_options.language.empty() ? settings.language : run_options.language;
    if (localization.set_language(requested)) {
        settings.language = localization.language();
        WHALE_LOG_INFO("game.locale", "language '{}'", settings.language);
    } else {
        WHALE_LOG_WARN("game.locale", "language '{}' is not available ({} loaded); using '{}'", requested,
                     localization.available_languages().size(), localization.language());
        settings.language = localization.language();
    }
}

ui::FontSpec GameApp::Impl::ui_font_spec() const {
    ui::FontSpec spec;
    // 16 px is the size the HUD was laid out for; ImGui scales it by the monitor
    // DPI, so this is a logical size, not a physical one.
    spec.size_px = 16.0f;
    spec.primary_path = options.ui_font_path;
    spec.fallback_path = options.fallback_font_path;
    spec.cjk_ranges = true;
    spec.vietnamese_ranges = true;

    if (spec.fallback_path.empty() && locale_needs_cjk_fallback(localization.language())) {
        // Honest failure mode: the strings are translated but the atlas has no
        // ideographs. Say so once at startup instead of shipping tofu boxes silently.
        WHALE_LOG_WARN("game.locale",
                     "language '{}' needs a CJK font; pass --fallback-font <file.ttf> or text will "
                     "render as placeholder boxes",
                     localization.language());
    }
    return spec;
}

void GameApp::Impl::setup_services(const GameOptions& run_options) {
    platform::ServicesCatalog catalog = make_default_services_catalog();
    if (!run_options.services_catalog_path.empty()) {
        platform::ServicesCatalog authored;
        std::string error;
        if (load_services_catalog(run_options.services_catalog_path, authored, &error)) {
            WHALE_LOG_INFO("game.services", "catalog '{}': {} achievement(s), {} stat(s)",
                         run_options.services_catalog_path, authored.achievement_count(),
                         authored.stat_count());
            catalog = std::move(authored);
        } else {
            // Content authoring mistakes must not stop a launch: an unreadable
            // manifest keeps the built-in catalog and says so.
            WHALE_LOG_WARN("game.services", "{}; using the built-in catalog", error);
        }
    }

    services = std::make_unique<LocalServices>(std::move(catalog));
    const std::filesystem::path state_path = run_options.services_path.empty()
                                                 ? default_services_state_path()
                                                 : std::filesystem::path(run_options.services_path);
    std::string error;
    if (!services->load(state_path, &error)) {
        WHALE_LOG_WARN("game.services", "{}; progress starts empty", error);
    }
    WHALE_LOG_INFO("game.services", "backend '{}' at '{}' ({} unlocked)",
                 services->backend_name(), state_path.string(), services->unlocked_count());
    services_playtime_base = services->stat_int("playtime_seconds");
    (void)services->add_stat_int("sessions", 1);
    (void)services->event("game_start", 0.0, options.headless ? "headless" : "windowed");
}

void GameApp::Impl::shutdown_services() {
    if (services == nullptr) {
        return;
    }
    std::string error;
    if (!services->flush(&error)) {
        WHALE_LOG_WARN("game.services", "flush failed: {}", error);
    } else {
        WHALE_LOG_INFO("game.services", "flushed {} event(s), {} achievement(s) unlocked",
                     static_cast<unsigned long long>(services->flushed_events()),
                     services->unlocked_count());
    }
    services.reset();
}

void GameApp::Impl::award(const char* achievement_id) {
    if (services == nullptr) {
        return;
    }
    const platform::ServicesStatus status_code = services->unlock(achievement_id);
    if (status_code == platform::ServicesStatus::AlreadyUnlocked) {
        return;
    }
    if (status_code != platform::ServicesStatus::Ok) {
        // UnknownId here means gameplay refers to an achievement the manifest
        // does not declare: a content bug worth one log line, not a crash.
        WHALE_LOG_WARN("game.services", "cannot unlock '{}': {}", achievement_id,
                     platform::to_string(status_code));
        return;
    }
    const platform::AchievementDef* definition = services->catalog().find_achievement(achievement_id);
    const std::string name = definition != nullptr ? definition->name : std::string(achievement_id);
    services_toast_text = localization.tr("services.achievement_unlocked", {{"name", name}});
    services_toast_remaining = 3.5;
    (void)services->event("achievement_unlocked", 1.0, achievement_id);
    WHALE_LOG_INFO("game.services", "unlocked '{}' ({}/{})", achievement_id,
                 services->unlocked_count(), services->catalog().achievement_count());
}

void GameApp::Impl::update_services(const input::PlayerIntent& player_intent, bool driving,
                                    f32 delta_seconds) {
    if (services_toast_remaining > 0.0) {
        services_toast_remaining = std::max(0.0, services_toast_remaining - static_cast<f64>(delta_seconds));
        if (services_toast_remaining <= 0.0) {
            services_toast_text.clear();
        }
    }
    if (services == nullptr || world == nullptr || paused) {
        return;
    }

    services_playtime += static_cast<f64>(delta_seconds);
    // Integer seconds keep the state file small and the value independent of the
    // frame rate; the write happens once per whole second, not once per frame.
    const i64 whole_seconds = static_cast<i64>(std::floor(services_playtime));
    if (whole_seconds != services_playtime_second) {
        services_playtime_second = whole_seconds;
        (void)services->set_stat_int("playtime_seconds", services_playtime_base + whole_seconds);
    }
    if (services_playtime >= 60.0) {
        award("minute_one");
    }

    if (driving) {
        award("drove_a_car");
        return;
    }

    const PlayerState& player = world->player();
    if (!services_tracked_position) {
        services_last_position = player.position;
        services_tracked_position = true;
        return;
    }
    const Vec3 delta = player.position - services_last_position;
    services_last_position = player.position;
    // Horizontal distance only: falling does not count as travel.
    const f32 horizontal = std::sqrt(delta.x * delta.x + delta.z * delta.z);
    if (horizontal > 0.0f && horizontal < 5.0f) {
        // The upper bound drops teleports (checkpoint loads, script warps) so a
        // jump to the far side of the map is not counted as metres walked.
        const f64 total = services->stat_float("distance_metres") + static_cast<f64>(horizontal);
        (void)services->set_stat_float("distance_metres", total);
        if (total >= 100.0) {
            award("first_metre_of_many");
        }
    }

    if (!services_moved && player.moving) {
        services_moved = true;
        award("first_steps");
    }
    if (player_intent.jump) {
        (void)services->add_stat_int("jumps", 1);
        award("first_jump");
    }
}

std::pair<std::string, std::string> GameApp::Impl::achievement_counts() const {
    if (services == nullptr) {
        return {};
    }
    return {std::to_string(services->unlocked_count()),
            std::to_string(services->catalog().achievement_count())};
}

int GameApp::Impl::run(const GameOptions& run_options) {
    options = run_options;
    const auto process_start = std::chrono::steady_clock::now();
    log = std::make_unique<RotatingLog>("logs/whale.log");
    if (!log->open()) {
        WHALE_LOG_WARN("game.log", "could not open logs/whale.log");
    }

    settings = Settings::defaults();
    // Benchmarks must not inherit a user's resolution scale, display mode, or a
    // save that teleports the player; run from defaults and leave the files alone.
    if (!options.bench) {
        std::string error;
        if (settings.load(options.settings_path, &error)) {
            WHALE_LOG_INFO("game.settings", "loaded '{}'", options.settings_path);
        } else if (std::filesystem::exists(options.settings_path)) {
            WHALE_LOG_WARN("game.settings", "cannot load '{}': {}; using defaults", options.settings_path,
                         error);
        }
    }
    if (!options.bench) {
        std::string error;
        SaveLoadInfo load_info;
        bool recovered = false;
        if (save.load_with_recovery(options.save_path, &error, &load_info, &recovered)) {
            save_loaded = true;
            settings = save.settings;
            WHALE_LOG_INFO("game.save", "loaded '{}' at tick {}", options.save_path, save.tick_count);
            if (load_info.migrated()) {
                WHALE_LOG_INFO("game.save", "migrated '{}' from save v{} to v{}",
                             options.save_path, load_info.source_version,
                             load_info.target_version);
            }
            if (recovered) {
                WHALE_LOG_WARN("game.save", "recovered '{}' from backup; bad file kept as .corrupt",
                             options.save_path);
            }
        } else if (std::filesystem::exists(options.save_path)) {
            WHALE_LOG_WARN("game.save", "cannot load '{}': {}; starting a new game", options.save_path, error);
        }
    }

    // UI language and fonts come up before the window/UI layer, so the atlas is
    // built once with the coverage the chosen language needs.
    setup_localization(run_options);

    // Progress tracking comes up before the scene so a launch that records
    // analytics still records it when scene loading later fails.
    setup_services(run_options);

    scene_result = load_scene(options.scene_path, options.demo_directory());
    if (scene_result.ok) {
        WHALE_LOG_INFO("game.scene", "{}", scene_result.message);
    } else {
        WHALE_LOG_WARN("game.scene", "{}", scene_result.message);
    }

    // The scene document, colliders, navmesh, lights, spawn, and character rig
    // always come from source assets. `--cooked` only swaps the environment
    // mesh and base-colour texture products on top of that layout.
    std::shared_ptr<const CookedScenePlan> initial_cooked;
    content_diagnostics = ContentDiagnostics{};
    if (options.cooked_requested()) {
        content = std::make_unique<CookedContent>();
        const std::vector<ContentMountRequest> mounts = cooked_mounts(options.cooked_paths);
        std::string content_error;
        if (!content->open(mounts, &content_error)) {
            WHALE_LOG_WARN("game.content", "cooked content unavailable: {}; using source glTF", content_error);
            content_diagnostics.fallback_reasons.push_back("cooked content unavailable: " + content_error);
            content.reset();
        } else {
            for (const std::string& description : content->mount_descriptions()) {
                WHALE_LOG_INFO("game.content", "mounted {}", description);
            }
            const asset::CookedManifest& manifest = content->manifest();
            WHALE_LOG_INFO("game.content",
                         "manifest package '{}' platform '{}' profile '{}': {} asset(s) from {} "
                         "mount(s)",
                         manifest.package, manifest.platform, manifest.profile, manifest.assets.size(),
                         mounts.size());
            auto plan = std::make_shared<CookedScenePlan>(content->build_plan(scene_result.scene));
            content_diagnostics = plan->diagnostics;
            WHALE_LOG_INFO("game.content", "{}", content_diagnostics.summary());
            log_content_fallbacks(content_diagnostics);
            if (plan->active) {
                initial_cooked = std::move(plan);
            } else {
                WHALE_LOG_WARN("game.content",
                             "cooked set has no drawable product for this scene; using source "
                             "glTF");
            }
        }
    } else {
        WHALE_LOG_INFO("game.content", "content mode: source (no --cooked mount; source glTF)");
    }

    if (options.headless && options.screenshot.empty()) {
        HeadlessConfig config;
        config.frames = options.frames == 0 ? 600u : options.frames;
        config.scene = scene_result.scene;
        config.asset_root = options.asset_root;
        config.restore_save = save_loaded;
        config.save = save;
        config.settings = settings;
        config.print_stats = options.print_stats;
        config.content = content_diagnostics;
        config.scripts = options.script_config();
        if (!options.mosaic_path.empty()) {
            config.mosaic = true;
            config.mosaic_traversal.world_directory = options.mosaic_path;
            config.mosaic_traversal.cell_size_m = options.mosaic_cell_size;
            if (options.mosaic_world_size > 0.0f) {
                config.mosaic_traversal.world_size_m = options.mosaic_world_size;
            }
            config.mosaic_traversal.demo_actors_per_cell = options.mosaic_actors_per_cell;
            config.mosaic_traversal.debug = options.mosaic_debug;
            config.mosaic_traversal.persist_demo = options.mosaic_generate;
            config.mosaic_traversal.content_directory = options.mosaic_content_path;
            config.mosaic_traversal.demo_cooked_content = options.mosaic_demo_content;
            config.mosaic_traversal.hlod_enabled = options.mosaic_hlod;
            config.mosaic_traversal.distance_m = options.mosaic_traverse_km * 1000.0f;
            config.mosaic_traversal.census_interval = options.mosaic_census_frame;
            // `--headless --frames N` bounds the traversal too, so a smoke run
            // is deterministic and quick.
            config.mosaic_traversal.frames = config.frames;
        }
        const HeadlessReport report = run_headless(config);
        // Headless owns no per-frame progress, but it must still publish the
        // session record so CI runs and the smoke lane write the same files.
        shutdown_services();
        return report.ok ? 0 : 1;
    }

    // Windowed Mosaic streaming around the player. The session owns its own
    // ECS scene; MosaicDrawBuilder turns the committed cells into instanced
    // draw buckets that the world renderer draws alongside the GameWorld scene.
    if (!options.mosaic_path.empty()) {
        mosaic = std::make_unique<MosaicSession>();
        MosaicTraversalConfig mosaic_config;
        mosaic_config.world_directory = options.mosaic_path;
        mosaic_config.cell_size_m = options.mosaic_cell_size;
        if (options.mosaic_world_size > 0.0f) {
            mosaic_config.world_size_m = options.mosaic_world_size;
        }
        mosaic_config.demo_actors_per_cell = options.mosaic_actors_per_cell;
        mosaic_config.debug = options.mosaic_debug;
        mosaic_config.persist_demo = options.mosaic_generate;
        mosaic_config.content_directory = options.mosaic_content_path;
        mosaic_config.demo_cooked_content = options.mosaic_demo_content;
        mosaic_config.hlod_enabled = options.mosaic_hlod;
        mosaic_config.census_interval = options.mosaic_census_frame;
        std::string mosaic_error;
        if (mosaic->initialize(mosaic_config, &mosaic_error)) {
            WHALE_LOG_INFO("game.mosaic", "streaming around the player ({})", mosaic->mode());
            if (!mosaic->content_directory().empty()) {
                MosaicDrawConfig draw_config = mosaic_draw.config();
                draw_config.content_root = mosaic->content_directory();
                draw_config.hlod_material = "hlod";
                mosaic_draw.set_config(draw_config);
            }
        } else {
            WHALE_LOG_WARN("game.mosaic", "disabled: {}", mosaic_error);
            mosaic.reset();
        }
    }

    if (!platform::Window::initialize()) {
        WHALE_LOG_ERROR("game.app", "failed to initialize the platform layer");
        return 1;
    }
    platform::WindowDesc window_desc;
    window_desc.title = "whale courtyard";
    window_desc.width = std::max(640u, options.width);
    window_desc.height = std::max(360u, options.height);
    // A headless capture still needs a Vulkan surface, but no visible window.
    window_desc.hidden = options.headless;
    if (!window.create(window_desc)) {
        WHALE_LOG_ERROR("game.app", "failed to create the window");
        platform::Window::shutdown();
        return 1;
    }

    rhi::DeviceDesc device_desc;
    device_desc.window_handle = window.native_handle();
    device_desc.width = window.width();
    device_desc.height = window.height();
    device_desc.enable_validation = options.validation;
    device_desc.force_render_pass = options.force_render_pass;
    device_desc.application_name = "whale-game";
    if (!device.create(device_desc)) {
        WHALE_LOG_ERROR("game.app", "failed to create the Vulkan device");
        window.destroy();
        platform::Window::shutdown();
        return 1;
    }

    // --- benchmark setup --------------------------------------------------------
    const u32 bench_measured = std::max(1u, options.bench_frames);
    const u32 bench_warmup = options.bench_warmup;
    constexpr u32 kRetireFrames = 2;
    const u32 bench_total = bench_warmup + bench_measured + kRetireFrames;
    profiling::Report bench_report;
    std::unordered_map<u64, f64> bench_gpu_by_frame;
    bool bench_first_frame_recorded = false;
    if (options.bench) {
        renderer::ProfilerDesc profiler_desc;
        profiler_desc.enabled = true;
        if (!profiler.create(device, profiler_desc)) {
            WHALE_LOG_ERROR("game.bench", "failed to create the profiler");
            device.destroy();
            window.destroy();
            platform::Window::shutdown();
            return 1;
        }
        fill_bench_metadata(bench_report.meta, device, options, profiler.gpu_timing());
        bench_report.requested_frames = bench_measured;
        bench_report.warmup_frames = bench_warmup;
        bench_report.frames.reserve(bench_measured);
        bench_gpu_by_frame.reserve(bench_total);
        // Empty window until the measured phase; resolved results arrive late.
        profiler.set_collection_window(1, 0);
        WHALE_LOG_INFO("game.bench", "scene=courtyard {}x{} warmup={} frames={} ({} retire)",
                     device.width(), device.height(), bench_warmup, bench_measured, kRetireFrames);
    }

    if (!options.headless) {
        imgui = std::make_unique<ui::ImGuiLayer>();
        // Fonts are described before initialize(): the atlas is built once, with
        // the backend, and adding a font later would need a texture rebuild.
        imgui->set_font_spec(ui_font_spec());
        if (!imgui->initialize(window, device, ".whale/game.ini")) {
            WHALE_LOG_ERROR("game.app", "failed to initialize ImGui");
            device.destroy();
            window.destroy();
            platform::Window::shutdown();
            return 1;
        }
        ui::apply_editor_theme(window.display_scale());
        if (!ui_renderer.create(device, options.shader_directory)) {
            WHALE_LOG_ERROR("game.app", "failed to create the UI renderer");
            imgui->shutdown();
            imgui.reset();
            device.destroy();
            window.destroy();
            platform::Window::shutdown();
            return 1;
        }
        // Pre-game cutscene: loaded here so it owns the first presented frames.
        // A missing or broken file is a warning, never a launch failure.
        if (!options.intro_path.empty()) {
            (void)start_cutscene(options.intro_path);
        }
    } else {
        WHALE_LOG_INFO("game.app", "headless capture: HUD disabled");
    }

    world = std::make_unique<GameWorld>();
    std::string world_error;
    if (!world->initialize(scene_result.scene, options.asset_root, &world_error)) {
        WHALE_LOG_ERROR("game.app", "world initialization failed: {}", world_error);
        ui_renderer.destroy();
        if (imgui != nullptr) {
            imgui->shutdown();
            imgui.reset();
        }
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        return 1;
    }
    if (save_loaded) {
        world->set_tick_count(save.tick_count);
        // v5 saves carry a full mid-flight rewind; resume from it instead of
        // only teleporting the player. Older progress-only documents and a
        // corrupt blob fall back to the v1 transform restore.
        const auto embedded = save.extract_simulator_snapshot();
        if (embedded.has_value() && embedded->has_physics &&
            !embedded->physics.bodies.empty()) {
            world->restore_simulator_snapshot(*embedded);
        } else {
            world->teleport_player(save.player_position, save.player_yaw);
        }
    }

    // Spawn before the renderer so its procedural box draw items are part of
    // the initial item set. The car is optional: a scene without a ground body
    // just runs in walk mode.
    if (!world->spawn_vehicle(Vec3{-16.0f, 0.95f, 10.0f}, kPi * 0.5f)) {
        WHALE_LOG_WARN("game.vehicle", "vehicle unavailable; V stays in walk mode");
    }

    if (options.scripts_requested()) {
        scripts = std::make_unique<GameScripts>();
        std::string script_error;
        if (!scripts->initialize(options.script_config(), *world, script_error)) {
            WHALE_LOG_ERROR("game.scripts", "{}", script_error);
            scripts.reset();
            renderer.reset();
            ui_renderer.destroy();
            if (imgui != nullptr) {
                imgui->shutdown();
                imgui.reset();
            }
            device.destroy();
            window.destroy();
            platform::Window::shutdown();
            return 1;
        }
        status = "scripts: " + scripts->status().active_version;
    } else {
        WHALE_LOG_INFO("game.scripts", "disabled (--no-scripts, or no managed assemblies were found)");
    }

    renderer = std::make_unique<GameRenderer>();
    if (options.bench) {
        renderer->set_profiler(&profiler);
    }
    std::string render_error;
    if (!renderer->initialize(device, options.shader_directory, *world, initial_cooked.get(),
                              &render_error)) {
        WHALE_LOG_ERROR("game.app", "renderer initialization failed: {}", render_error);
        renderer->destroy();
        ui_renderer.destroy();
        if (imgui != nullptr) {
            imgui->shutdown();
            imgui.reset();
        }
        device.destroy();
        window.destroy();
        platform::Window::shutdown();
        return 1;
    }
    if (mosaic != nullptr) {
        // 256 m streamed cells need a shadow range beyond the courtyard default.
        renderer->set_shadow_distance(360.0f);
    }

    initialize_audio();

    camera.set_perspective(55.0f, 0.1f, 220.0f);
    camera_yaw = world->player().yaw;
    camera_pitch = -0.20f;
    camera_distance = 5.4f;
    SpringArmConfig arm_config;
    arm_config.distance = camera_distance;
    arm.reset(arm_config);

    const VehicleCameraConfig vehicle_camera_config{};
    SpringArmConfig vehicle_arm_config;
    vehicle_arm_config.distance = vehicle_camera_config.distance;
    vehicle_arm_config.min_distance = vehicle_camera_config.min_distance;
    vehicle_arm_config.collision_margin = 0.28f;
    vehicle_arm_config.recovery_rate = 9.0f;
    vehicle_arm.reset(vehicle_arm_config);

    input.set_action_map(&action_map);
    install_gameplay_bindings(action_map);
    window.set_right_button_capture(false);
    window.set_mouse_capture(true);

    apply_settings();
    if (options.start_paused) {
        paused = true;
        world->set_paused(true);
        window.set_mouse_capture(false);
        status = "Paused at launch";
    }

    // Headless capture: deterministic streaming warm-up and framing. The
    // viewer walks +X in half-second steps so the ring fills ahead of it and
    // the cells left behind hand off to HLOD proxies before the first shot.
    if (mosaic != nullptr && options.headless) {
        if (options.frames == 0) {
            options.frames = 4;
        }
        mosaic_capture = true;
        const CellGrid& capture_grid = mosaic->partition().grid();
        const Vec3 capture_center{
            capture_grid.config().origin_x + capture_grid.cells_x() * capture_grid.cell_size() * 0.5f,
            0.0f,
            capture_grid.config().origin_z + capture_grid.cells_z() * capture_grid.cell_size() * 0.5f};
        Vec3 viewer = capture_center;
        for (u32 step = 0; step < 30; ++step) {
            viewer.x += 40.0f;
            mosaic->tick(mosaic_scene, viewer, 0.5f);
            mosaic->flush(mosaic_scene);
            if (options.mosaic_census_frame > 0 && (step % options.mosaic_census_frame) == 0) {
                const StreamingCensus census = mosaic->partition().census();
                WHALE_LOG_INFO("game.mosaic",
                             "motion census step {}: viewer ({:.1f}, {:.1f}) loaded {} pending {} "
                             "evicted {} deferred {} hlod {} (full {} coarse {} group {}) "
                             "bytes {}/{} update {:.3f} ms",
                             step, static_cast<double>(viewer.x),
                             static_cast<double>(viewer.z), census.loaded, census.pending,
                             census.evicted, census.deferred, census.hlod, census.lod_full,
                             census.lod_coarse, census.lod_group, census.bytes_resident,
                             census.bytes_budget, static_cast<double>(census.last_update_ms));
            }
        }
        mosaic_capture_viewer = viewer;
        const f32 cell = capture_grid.cell_size();
        camera.set_perspective(55.0f, 0.5f, 4000.0f);
        camera.set_position(Vec3{viewer.x + cell * 0.95f, 82.0f, viewer.z + cell * 0.95f});
        camera.set_orientation(-kPi * 0.25f, -0.50f);
        const StreamingStats capture_stats = mosaic->partition().stats();
        WHALE_LOG_INFO("game.mosaic",
                     "capture warm-up: viewer ({:.1f}, {:.1f}), loaded {} entities {} proxies {}",
                     static_cast<double>(viewer.x), static_cast<double>(viewer.z),
                     capture_stats.loaded_cells, capture_stats.owned_entities,
                     capture_stats.proxy_cells);
    }

    const auto start = std::chrono::steady_clock::now();
    u32 rendered_frames = 0;
    bool settings_changed = false;
    bool save_requested = false;
    bool quit_requested = false;
    bool language_changed = false;
    std::string hud_status;

    while (!quit && !quit_requested && !window.should_close()) {
        const auto frame_start = std::chrono::steady_clock::now();
        window.poll_events(&input, imgui.get());
        timer.tick();
        const f32 dt = std::min(static_cast<f32>(timer.raw_delta_seconds()), 0.1f);
        input.update(dt);

        u32 resize_width = 0;
        u32 resize_height = 0;
        if (window.consume_resize(resize_width, resize_height)) {
            const f32 scale = settings.resolution_scale;
            device.resize(std::max(1u, static_cast<u32>(std::lround(resize_width * scale))),
                          std::max(1u, static_cast<u32>(std::lround(resize_height * scale))));
        }
        if (window.minimized() && !options.headless) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }

        const auto sim_start = std::chrono::steady_clock::now();
        // A cutscene owns the frame while it runs: gameplay input is ignored and
        // the world stays paused, so the intro cannot be skipped by accident.
        const bool cutscene_running = cutscene.active();
        if (cutscene_running) {
            (void)update_cutscene(timer.raw_delta_seconds());
        }
        const PlayerIntent intent = read_player_intent(input);
        // Progress is measured before the world ticks so a jump pressed this frame
        // is counted this frame.
        update_services(intent, vehicle_mode, static_cast<f32>(dt));
        const VehicleIntent vehicle_intent = read_vehicle_intent(input);
        const CameraIntent camera_intent = read_camera_intent(input);
        const OptionsIntent options_intent = read_options_intent(input);
        if (options_intent.toggle_fullscreen) {
            // Presentation toggle: cycle the mode, apply it, and persist so the
            // next launch starts in the mode the player chose.
            settings.display_mode = next_display_mode(settings.display_mode);
            apply_display_mode(window, settings.display_mode);
            applied_display_mode = settings.display_mode;
            WHALE_LOG_INFO("game.settings", "display mode: {} ({}x{} px)",
                         display_mode_name(settings.display_mode), window.width(), window.height());
            if (const std::filesystem::path path = Settings::default_path();
                !settings.save(path)) {
                WHALE_LOG_WARN("game.settings", "could not persist settings to '{}'", path.string());
            }
        }
        if (intent.pause && !cutscene.active()) {
            paused = !paused;
            world->set_paused(paused);
            window.set_mouse_capture(!paused);
            input.release_all();
            WHALE_LOG_INFO("game.app", "{}", paused ? "paused" : "resumed");
        }

        if (vehicle_intent.toggle && world->has_vehicle()) {
            vehicle_mode = !vehicle_mode;
            vehicle_orbit_yaw = 0.0f;
            vehicle_orbit_pitch = 0.0f;
            fixed_accumulator = 0.0f;
            input.release_all();
            WHALE_LOG_INFO("game.app", "{}", vehicle_mode ? "driving vehicle" : "on foot");
        }

        if (!paused) {
            const f32 look_scale = 0.035f * settings.mouse_sensitivity;
            // Scripts run once per rendered frame (matching the M17.3 guidance:
            // poll_reload then one update per scripted entity). The resulting
            // intent feeds every fixed step of this frame; a script-authored
            // player transform is applied through teleport_player() inside
            // GameScripts::update.
            PlayerIntent tick_intent = intent;
            if (scripts != nullptr) {
                PlayerIntent scripted;
                std::string script_error;
                if (scripts->update(*world, intent, dt, scripted, script_error)) {
                    tick_intent = scripted;
                } else {
                    WHALE_LOG_ERROR("game.scripts", "{}", script_error);
                    status = "script error: " + script_error;
                }
            }

            fixed_accumulator += dt;
            u32 steps = 0;

            if (vehicle_mode) {
                vehicle_orbit_yaw -= camera_intent.look.x * look_scale;
                vehicle_orbit_pitch =
                    std::clamp(vehicle_orbit_pitch - camera_intent.look.y * look_scale, -0.55f, 0.40f);
                if (std::fabs(camera_intent.look.x) < 1.0e-4f) {
                    // Ease back behind the car when the mouse is idle.
                    vehicle_orbit_yaw *= std::exp(-1.6f * dt);
                }
                while (fixed_accumulator >= kFixedStep && steps < 6) {
                    world->tick_vehicle(vehicle_intent, kFixedStep);
                    fixed_accumulator -= kFixedStep;
                    ++steps;
                }
            } else {
                camera_yaw -= camera_intent.look.x * look_scale;
                camera_pitch = std::clamp(camera_pitch - camera_intent.look.y * look_scale, -1.05f, 0.55f);
                if (std::fabs(camera_intent.zoom) > 0.001f) {
                    camera_distance = std::clamp(camera_distance - camera_intent.zoom * 0.65f, 1.6f, 10.0f);
                }
                while (fixed_accumulator >= kFixedStep && steps < 6) {
                    world->tick(tick_intent, camera_yaw, kFixedStep);
                    fixed_accumulator -= kFixedStep;
                    ++steps;
                }
                FootstepEvent footstep;
                while (world->consume_footstep(footstep)) {
                    play_footstep(footstep);
                }
            }
            if (steps == 6) {
                fixed_accumulator = 0.0f;
            }
        }

        // Render interpolation: sample the last fixed step instead of snapping
        // to its endpoint. Physics and animation keep running at 1/60; only the
        // draw transforms and the camera target are sampled.
        world->set_render_alpha(interpolation_alpha(fixed_accumulator, kFixedStep));

        if (mosaic != nullptr) {
            const Vec3 viewer = mosaic_capture ? mosaic_capture_viewer : world->player().position;
            // The capture path advances in coarse half-second steps so one
            // render frame is not limited to a fraction of a cell; gameplay
            // streams at the display delta.
            mosaic->tick(mosaic_scene, viewer, mosaic_capture ? 0.5f : dt);
            mosaic_log_accum += static_cast<f64>(dt);
            const f64 interval = options.mosaic_debug ? 1.0 : 5.0;
            if (mosaic_log_accum >= interval) {
                mosaic_log_accum = 0.0;
                const StreamingStats mosaic_stats = mosaic->partition().stats();
                WHALE_LOG_INFO("game.mosaic",
                             "player ({:.1f}, {:.1f}): loaded {} loading {} proxies {} "
                             "entities {} pending {}/{} update {:.3f} ms",
                             static_cast<double>(world->player().position.x),
                             static_cast<double>(world->player().position.z),
                             mosaic_stats.loaded_cells, mosaic_stats.loading_cells,
                             mosaic_stats.proxy_cells, mosaic_stats.owned_entities,
                             mosaic_stats.pending_requests, mosaic_stats.pending_commits,
                             static_cast<double>(mosaic_stats.last_update_ms));
            }
            if (options.mosaic_census_frame > 0 &&
                (rendered_frames % options.mosaic_census_frame) == 0) {
                const StreamingCensus census = mosaic->partition().census();
                WHALE_LOG_INFO("game.mosaic",
                             "census frame {}: loaded {} pending {} evicted {} deferred {} hlod {} "
                             "(full {} coarse {} group {}) bytes {}/{} update {:.3f} ms",
                             static_cast<unsigned long long>(census.frame), census.loaded,
                             census.pending, census.evicted, census.deferred, census.hlod,
                             census.lod_full, census.lod_coarse, census.lod_group,
                             census.bytes_resident, census.bytes_budget,
                             static_cast<double>(census.last_update_ms));
            }
        }

        // The headless capture keeps the fixed framing set after warm-up; the
        // spring arm would pull the camera back to the player.
        if (!mosaic_capture) {
            if (vehicle_mode && world->has_vehicle()) {
                // Chase camera: pivot ahead of the car, arm pulled back with speed
                // and clamped by the same ray/AABB obstruction test as the player.
                const VehicleCameraView view =
                    world->vehicle_camera(vehicle_orbit_yaw, vehicle_orbit_pitch);
                const f32 hit = world->vehicle_camera_hit_distance(vehicle_orbit_yaw,
                                                                   vehicle_orbit_pitch,
                                                                   view.distance);
                SpringArmConfig vehicle_arm_config = vehicle_arm.config();
                vehicle_arm_config.distance = view.distance;
                vehicle_arm.set_config(vehicle_arm_config);
                const f32 resolved = vehicle_arm.update(view.distance, hit, dt);
                camera.set_position(view.pivot + spring_arm_offset(view.yaw, view.pitch, resolved));
                camera.set_orientation(view.yaw, view.pitch);
            } else {
                // Third-person spring arm: immediate pull-in, smooth recovery.
                const Vec3 pivot = world->camera_pivot();
                const Vec3 forward = orbit_forward(camera_yaw, camera_pitch);
                const f32 hit = world->camera_hit_distance(pivot, -forward, camera_distance);
                SpringArmConfig arm_config;
                arm_config.distance = camera_distance;
                arm.set_config(arm_config);
                const f32 resolved = arm.update(camera_distance, hit, dt);
                camera.set_position(pivot + spring_arm_offset(camera_yaw, camera_pitch, resolved));
                camera.set_orientation(camera_yaw, camera_pitch);
            }
        }

        if (mosaic != nullptr) {
            // Project the committed cells and the HLOD handoff into instance
            // buckets for this frame. The renderer uploads them before the
            // frame graph executes.
            mosaic_draw.build(mosaic->partition(), mosaic_scene, camera.position(), mosaic_plan,
                              dt);
        }

        if (mixer) {
            AudioListener listener;
            listener.position = camera.position();
            listener.forward = camera.forward();
            listener.up = Vec3::unit_y();
            (void)mixer->set_listener(listener);
        }
        const auto sim_end = std::chrono::steady_clock::now();

        u32 ui_width = 0;
        u32 ui_height = 0;
        ImDrawData* draw_data = nullptr;
        if (imgui != nullptr) {
            imgui->begin_frame();
            // The cutscene is drawn instead of the HUD, not on top of it.
            const bool paused_before_menu = paused;
            if (cutscene.active()) {
                draw_cutscene();
            } else {
                HudState hud;
                hud.fps = static_cast<f32>(timer.raw_fps());
                hud.frame_ms = static_cast<f32>(timer.raw_delta_seconds() * 1000.0);
                hud.tick = world->tick_count();
                hud.draw_calls = renderer->draw_calls();
                hud.passes = renderer->live_passes();
                hud.content_mode = content_mode_name(content_diagnostics.mode);
                hud.cooked_draws = renderer->cooked_draw_count();
                hud.vehicle_mode = vehicle_mode;
                const std::pair<std::string, std::string> counts = achievement_counts();
                hud.achievements_unlocked = counts.first;
                hud.achievements_total = counts.second;
                hud.font_name = imgui != nullptr ? imgui->font_name() : std::string();
                hud.toast = services_toast_text;
                hud.world = world.get();
                hud.scripts = scripts != nullptr ? &scripts->status() : nullptr;
                hud_status = status;
                draw_hud(hud, settings, localization, paused, settings_changed, save_requested,
                         quit_requested, language_changed, hud_status);
            }
            imgui->end_frame();
            if (paused != paused_before_menu) {
                world->set_paused(paused);
                window.set_mouse_capture(!paused);
                input.release_all();
                WHALE_LOG_INFO("game.app", "{}", paused ? "paused" : "resumed");
            }

            draw_data = imgui->draw_data();
            const ImGuiIO& io = ImGui::GetIO();
            ui_width = static_cast<u32>(
                std::max(1.0, static_cast<f64>(io.DisplaySize.x) *
                                  static_cast<f64>(io.DisplayFramebufferScale.x)));
            ui_height = static_cast<u32>(
                std::max(1.0, static_cast<f64>(io.DisplaySize.y) *
                                  static_cast<f64>(io.DisplayFramebufferScale.y)));
        }
        if (language_changed) {
            // The catalog swap is instant; the settings document records it so the
            // next launch opens in the same language. No font rebuild is needed:
            // the atlas was built with the fallback font up front.
            language_changed = false;
            settings.language = localization.language();
            std::string error;
            if (!settings.save(options.settings_path, &error)) {
                WHALE_LOG_WARN("game.settings", "failed to save '{}': {}", options.settings_path, error);
            }
            WHALE_LOG_INFO("game.locale", "switched to '{}'", settings.language);
            services_toast_text = localization.tr("hud.language_changed", {{"name", settings.language}});
            services_toast_remaining = 2.0;
        }
        if (settings_changed) {
            apply_settings();
            std::string error;
            if (!settings.save(options.settings_path, &error)) {
                WHALE_LOG_WARN("game.settings", "failed to save '{}': {}", options.settings_path, error);
            }
            settings_changed = false;
        }
        if (save_requested) {
            save_game();
            hud_status = status;
            save_requested = false;
        }
        if (quit_requested) {
            quit = true;
        }

        // Poll loose cooked directories. A changed product or manifest rebuilds
        // the CPU plan; the renderer swaps GPU objects at the next frame
        // boundary, after Device::begin_frame() and retire_for_frame().
        if (content != nullptr && content->watching()) {
            const std::vector<asset::AssetEvent> events = content->poll();
            if (!events.empty()) {
                auto plan = std::make_shared<CookedScenePlan>(content->build_plan(scene_result.scene));
                content_diagnostics = plan->diagnostics;
                WHALE_LOG_INFO("game.content", "{} cooked asset event(s), generation {}: {}", events.size(),
                             plan->generation, content_diagnostics.summary());
                log_content_fallbacks(content_diagnostics);
                renderer->queue_cooked_plan(std::move(plan));
                content->retire();
            }
        }

        if (options.bench && rendered_frames == bench_warmup) {
            const u64 first_measured = device.frame_index();
            profiler.set_collection_window(first_measured, first_measured + bench_measured - 1);
        }
        profiling::reset_frame_counters();
        if (!device.begin_frame()) {
            continue;
        }
        const u64 frame_number = device.frame_index();
        if (options.bench) {
            profiler.begin_frame(device, frame_number);
            const u64 resolved = profiler.last_resolved_frame();
            if (profiler.gpu_timing() && resolved != ~0ull) {
                bench_gpu_by_frame[resolved] = profiler.last_graph_gpu_ms();
            }
        }
        const bool frame_rendered =
            renderer->render(device.command_list(), camera,
                             mosaic != nullptr ? &mosaic_plan : nullptr);
        if (!frame_rendered) {
            WHALE_LOG_ERROR("game.app", "renderer failed during frame {}", rendered_frames);
        }
        if (draw_data != nullptr) {
            ui_renderer.render(device.command_list(), draw_data, ui_width, ui_height);
        }

        const bool final_frame = options.frames != 0 && rendered_frames + 1 >= options.frames;
        if (final_frame && !options.screenshot.empty()) {
            // Whale has no FApp::CanEverRender(): a created device with a real
            // swapchain is the closest honest "device usable" predicate here.
            screenshot_device_usable = device.width() != 0 && device.height() != 0;
            screenshot_frame_rendered = frame_rendered;
            if (screenshot_refusal_guard_enabled()) {
                // Device / frame failures are knowable before any allocation, so
                // refuse without ever staging a buffer or publishing a PNG.
                const ScreenshotDecision pre = evaluate_screenshot_capture(
                    screenshot_device_usable, screenshot_frame_rendered, true);
                if (!pre.accept) {
                    WHALE_LOG_ERROR("game.screenshot", "{}", pre.reason);
                    screenshot_exit = kScreenshotRefusalExit;
                } else {
                    const u64 size = static_cast<u64>(device.width()) * device.height() * 4;
                    capture_buffer = device.create_buffer(nullptr, size, rhi::BufferUsage::Staging);
                    const bool capture_accepted =
                        capture_buffer != nullptr &&
                        device.capture_texture(device.backbuffer(), *capture_buffer);
                    capture_recorded = capture_accepted;
                    screenshot_capture_accepted = capture_accepted;
                    // capture_texture is the only way to learn its verdict, so a
                    // rejected capture is staged then immediately released; no
                    // PNG is published and exactly one refusal is logged.
                    const ScreenshotDecision staged = evaluate_screenshot_capture(
                        screenshot_device_usable, screenshot_frame_rendered, capture_accepted);
                    if (!staged.accept) {
                        WHALE_LOG_ERROR("game.screenshot", "{}", staged.reason);
                        screenshot_exit = kScreenshotRefusalExit;
                        capture_buffer.reset();
                        capture_recorded = false;
                        screenshot_capture_accepted = false;
                    } else {
                        WHALE_LOG_INFO("game.app", "screenshot staged: {}", capture_recorded);
                    }
                }
            } else {
                const u64 size = static_cast<u64>(device.width()) * device.height() * 4;
                capture_buffer = device.create_buffer(nullptr, size, rhi::BufferUsage::Staging);
                capture_recorded =
                    capture_buffer != nullptr && device.capture_texture(device.backbuffer(), *capture_buffer);
                WHALE_LOG_INFO("game.app", "screenshot staged: {}", capture_recorded);
            }
        }
        // Profiler must store its record before the device retires the slot.
        if (options.bench) {
            profiler.end_frame();
        }
        device.end_frame();
        const auto frame_end = std::chrono::steady_clock::now();
        const u32 ordinal = rendered_frames;
        ++rendered_frames;

        if (options.bench && !bench_first_frame_recorded) {
            bench_first_frame_recorded = true;
            bench_report.first_frame_ms =
                std::chrono::duration<f64, std::milli>(frame_end - process_start).count();
            bench_report.load_ms = bench_report.first_frame_ms;
            WHALE_LOG_INFO("game.bench", "first frame after {:.2f} ms (load proxy)",
                         bench_report.first_frame_ms);
        }

        if (options.bench && ordinal >= bench_warmup && ordinal < bench_warmup + bench_measured) {
            const profiling::FrameCounters counters = profiling::snapshot_counters();
            profiling::FrameSample sample;
            sample.frame = frame_number;
            sample.cpu_ms = std::chrono::duration<f64, std::milli>(frame_end - frame_start).count();
            sample.sim_ms = std::chrono::duration<f64, std::milli>(sim_end - sim_start).count();
            sample.render_ms = std::max(0.0, sample.cpu_ms - sample.sim_ms);
            sample.draws = counters.draws;
            sample.instances = counters.instances;
            sample.triangles = counters.triangles;
            sample.vram_mb = static_cast<f64>(counters.tracked_bytes) / (1024.0 * 1024.0);
            sample.pso_creates = counters.pipes_created;
            sample.pso_compile_ms = counters.pipe_compile_ms;
            const auto gpu = bench_gpu_by_frame.find(sample.frame);
            if (gpu != bench_gpu_by_frame.end()) {
                sample.gpu_ms = gpu->second;
                sample.gpu_valid = profiler.gpu_timing() && sample.gpu_ms > 0.0;
            }
            bench_report.vram_peak_mb = std::max(bench_report.vram_peak_mb, sample.vram_mb);
            bench_report.vram_steady_mb = sample.vram_mb;
            bench_report.pso_creates += sample.pso_creates;
            bench_report.pso_compile_ms += sample.pso_compile_ms;
            bench_report.pso_compile_max_ms =
                std::max(bench_report.pso_compile_max_ms, counters.pipe_compile_max_ms);
            if (sample.pso_creates > 0) {
                ++bench_report.pso_hitch_frames;
            }
            bench_report.frames.push_back(sample);
        }

        if (options.bench) {
            if (rendered_frames >= bench_total) {
                break;
            }
        } else if (options.frames != 0 && rendered_frames >= options.frames) {
            break;
        }
    }

    device.wait_idle();

    // Timestamps resolve two or more frames after recording; the retire frames
    // above make every measured frame readable now. Join them after the loop
    // rather than at sample time, when the result may not exist yet.
    int bench_exit = 0;
    if (options.bench) {
        for (profiling::FrameSample& sample : bench_report.frames) {
            const auto gpu = bench_gpu_by_frame.find(sample.frame);
            if (gpu != bench_gpu_by_frame.end()) {
                sample.gpu_ms = gpu->second;
                sample.gpu_valid = profiler.gpu_timing() && sample.gpu_ms > 0.0;
            }
        }
        for (const renderer::Profiler::PassSummary& pass : profiler.summaries()) {
            profiling::PassTiming timing;
            timing.name = pass.name;
            timing.cpu_p50 = pass.cpu_p50;
            timing.cpu_p95 = pass.cpu_p95;
            timing.cpu_p99 = pass.cpu_p99;
            timing.cpu_max = pass.cpu_max;
            timing.gpu_p50 = pass.gpu_p50;
            timing.gpu_p95 = pass.gpu_p95;
            timing.gpu_p99 = pass.gpu_p99;
            timing.gpu_max = pass.gpu_max;
            bench_report.passes.push_back(std::move(timing));
        }

        if (bench_report.frames.size() < bench_measured) {
            bench_report.validity_reasons.push_back(
                "measured " + std::to_string(bench_report.frames.size()) + " of " +
                std::to_string(bench_measured) + " requested frames");
        }
        const profiling::Distribution cpu = bench_report.cpu();
        if (cpu.count == 0 || cpu.p50 <= 0.0) {
            bench_report.validity_reasons.push_back("cpu p50 is zero");
        }
        const bool drew_anything =
            std::any_of(bench_report.frames.begin(), bench_report.frames.end(),
                        [](const profiling::FrameSample& frame) { return frame.draws != 0; });
        if (!drew_anything) {
            bench_report.validity_reasons.push_back("scene drew no geometry");
        }
        if (!profiler.gpu_timing()) {
            WHALE_LOG_WARN("game.bench", "GPU timestamps unavailable; gpu_ms is marked invalid");
        }

        const profiling::Distribution gpu = bench_report.gpu();
        WHALE_LOG_INFO("game.bench",
                     "cpu p50 {:.3f} p95 {:.3f} p99 {:.3f} max {:.3f} ms | sim p50 {:.3f} | "
                     "gpu p50 {:.3f} p95 {:.3f} p99 {:.3f} ms ({} samples) | draws {} tri {} | "
                     "vram {:.1f} MB",
                     cpu.p50, cpu.p95, cpu.p99, cpu.max, bench_report.sim().p50, gpu.p50, gpu.p95,
                     gpu.p99, gpu.count,
                     bench_report.frames.empty() ? 0 : bench_report.frames.back().draws,
                     bench_report.frames.empty() ? 0 : bench_report.frames.back().triangles,
                     bench_report.vram_peak_mb);
        for (const profiling::PassTiming& pass : bench_report.passes) {
            WHALE_LOG_INFO("game.bench", "pass {:<18} cpu p50 {:.3f} gpu p50 {:.3f} p99 {:.3f} ms",
                         pass.name, pass.cpu_p50, pass.gpu_p50, pass.gpu_p99);
        }

        std::string error;
        if (!options.bench_csv.empty() &&
            !profiling::write_csv(options.bench_csv, bench_report, error)) {
            WHALE_LOG_ERROR("game.bench", "{}", error);
            bench_exit = 1;
        }
        if (!options.bench_json.empty() &&
            !profiling::write_json(options.bench_json, bench_report, error)) {
            WHALE_LOG_ERROR("game.bench", "{}", error);
            bench_exit = 1;
        }
        if (!options.bench_baseline.empty()) {
            profiling::Report baseline;
            if (!profiling::read_json(options.bench_baseline, baseline, error)) {
                WHALE_LOG_ERROR("game.bench", "{}", error);
                bench_exit = 3;
            } else {
                const profiling::CompareResult result = profiling::compare(bench_report, baseline);
                for (const std::string& warning : result.warnings) {
                    WHALE_LOG_WARN("game.bench", "{}", warning);
                }
                for (const std::string& failure : result.failures) {
                    WHALE_LOG_ERROR("game.bench", "{}", failure);
                }
                WHALE_LOG_INFO("game.bench", "baseline: {}", result.summary);
                if (bench_exit == 0) {
                    bench_exit = result.exit_code;
                }
            }
        } else if (bench_exit == 0) {
            bench_exit = profiling::validity_exit_code(bench_report);
        }
    }

    if (!options.screenshot.empty() && capture_recorded && capture_buffer && screenshot_exit == 0) {
        std::vector<u8> pixels;
        const u32 width = device.width();
        const u32 height = device.height();
        const u64 size = static_cast<u64>(width) * height * 4;
        pixels.resize(static_cast<usize>(size));
        if (capture_buffer->read(pixels.data(), size)) {
            const bool bgra = device.swapchain_format() == rhi::TextureFormat::Bgra8Srgb;
            const bool encode_ok = write_capture_png(options.screenshot, pixels, width, height, bgra);
            if (screenshot_refusal_guard_enabled()) {
                // Re-evaluate immediately before publishing: a readback that used
                // to be a silent skip, or a failed encode, is a refusal here.
                const ScreenshotDecision written = evaluate_screenshot_capture(
                    screenshot_device_usable, screenshot_frame_rendered,
                    screenshot_capture_accepted, true, encode_ok);
                if (!written.accept) {
                    WHALE_LOG_ERROR("game.screenshot", "{}", written.reason);
                    screenshot_exit = kScreenshotRefusalExit;
                    if (!encode_ok) {
                        // A failed encode must not leave a partial PNG where the
                        // caller might mistake it for a valid captured frame.
                        std::error_code ignored;
                        std::filesystem::remove(options.screenshot, ignored);
                    }
                } else {
                    WHALE_LOG_INFO("game.app", "wrote screenshot '{}'", options.screenshot);
                }
            } else {
                if (encode_ok) {
                    WHALE_LOG_INFO("game.app", "wrote screenshot '{}'", options.screenshot);
                } else {
                    WHALE_LOG_ERROR("game.app", "failed to write screenshot '{}'", options.screenshot);
                }
            }
        } else if (screenshot_refusal_guard_enabled()) {
            // Previously a silent skip; under the gate a failed readback refuses
            // the screenshot rather than leaving the caller without a file.
            const ScreenshotDecision unreadable = evaluate_screenshot_capture(
                screenshot_device_usable, screenshot_frame_rendered,
                screenshot_capture_accepted, false, true);
            WHALE_LOG_ERROR("game.screenshot", "{}", unreadable.reason);
            screenshot_exit = kScreenshotRefusalExit;
        }
    }
    if (screenshot_exit != 0 && bench_exit == 0) {
        bench_exit = screenshot_exit;
    }

    if (mosaic != nullptr) {
        mosaic->flush(mosaic_scene);
        const StreamingStats mosaic_stats = mosaic->partition().stats();
        WHALE_LOG_INFO("game.mosaic",
                     "session: loaded {} entities {} proxies {} cells +{} -{}; mode={}",
                     mosaic_stats.loaded_cells, mosaic_stats.owned_entities,
                     mosaic_stats.proxy_cells,
                     static_cast<unsigned long long>(mosaic_stats.cells_loaded),
                     static_cast<unsigned long long>(mosaic_stats.cells_unloaded),
                     mosaic->mode());
    }

    const f64 elapsed = std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
    WHALE_LOG_INFO("game.app", "rendered {} frame(s) in {:.2f}s", rendered_frames, elapsed);
    if (mosaic != nullptr) {
        WHALE_LOG_INFO("game.mosaic",
                     "draw: {} instance(s) in {} bucket(s) ({} mesh bucket(s)), {} streamed draw "
                     "call(s), {} shadow caster draw(s); plan detail {} proxy {} ground {} "
                     "(mesh detail {} proxy {}, missing {})",
                     renderer->mosaic_instance_count(), renderer->mosaic_bucket_count(),
                     mosaic_plan.mesh_buckets, renderer->mosaic_draw_count(),
                     renderer->mosaic_shadow_caster_count(), mosaic_plan.detail_instances,
                     mosaic_plan.proxy_instances, mosaic_plan.ground_instances,
                     mosaic_plan.detail_mesh_instances, mosaic_plan.proxy_mesh_instances,
                     mosaic_plan.missing_meshes);
        WHALE_LOG_INFO("game.mosaic",
                     "lod tiers: {} coarse cell(s), {} group cell(s) in {} block(s), hlod {}; "
                     "group products built {} hit {} skipped {} empty {} cached {}/{} bytes",
                     mosaic_plan.coarse_proxy_cells, mosaic_plan.group_proxy_cells,
                     mosaic_plan.group_proxy_instances,
                     mosaic->partition().config().hlod.enabled ? "on" : "off",
                     mosaic_plan.group_stats.group_products_built,
                     mosaic_plan.group_stats.group_cache_hits,
                     mosaic_plan.group_stats.group_skipped,
                     mosaic_plan.group_stats.group_empty_fallbacks,
                     mosaic_plan.group_stats.cached_group_products,
                     mosaic_plan.group_stats.cached_group_bytes);
    }
    if (options.print_stats) {
        if (mosaic != nullptr) {
            std::printf(
                "whale_game: frames=%u ticks=%llu elapsed=%.2fs avg=%.2fms player=(%.2f,%.2f,%.2f) "
                "mosaic_instances=%u mosaic_buckets=%u mosaic_draws=%u mosaic_shadow_draws=%u "
                "mosaic_loaded_cells=%u mosaic_proxy_cells=%u mosaic_detail=%u mosaic_proxy=%u "
                "mosaic_ground=%u mosaic_mesh_buckets=%u mosaic_detail_mesh=%u "
                "mosaic_proxy_mesh=%u mosaic_missing_meshes=%u "
                "mosaic_group_builds=%u mosaic_group_hits=%u mosaic_group_skips=%u "
                "mosaic_group_empty=%u mosaic_group_products=%u mosaic_group_bytes=%llu "
                "draws=%u\n",
                rendered_frames, static_cast<unsigned long long>(world->tick_count()), elapsed,
                rendered_frames > 0 ? elapsed * 1000.0 / rendered_frames : 0.0,
                static_cast<double>(world->player().position.x),
                static_cast<double>(world->player().position.y),
                static_cast<double>(world->player().position.z), renderer->mosaic_instance_count(),
                renderer->mosaic_bucket_count(), renderer->mosaic_draw_count(),
                renderer->mosaic_shadow_caster_count(), mosaic_plan.loaded_cells,
                mosaic_plan.proxy_cells, mosaic_plan.detail_instances,
                mosaic_plan.proxy_instances, mosaic_plan.ground_instances,
                mosaic_plan.mesh_buckets, mosaic_plan.detail_mesh_instances,
                mosaic_plan.proxy_mesh_instances, mosaic_plan.missing_meshes,
                mosaic_plan.group_stats.group_products_built,
                mosaic_plan.group_stats.group_cache_hits,
                mosaic_plan.group_stats.group_skipped,
                mosaic_plan.group_stats.group_empty_fallbacks,
                mosaic_plan.group_stats.cached_group_products,
                static_cast<unsigned long long>(mosaic_plan.group_stats.cached_group_bytes),
                renderer->draw_calls());
        } else {
            std::printf(
                "whale_game: frames=%u ticks=%llu elapsed=%.2fs avg=%.2fms player=(%.2f,%.2f,%.2f) "
                "draws=%u\n",
                rendered_frames, static_cast<unsigned long long>(world->tick_count()), elapsed,
                rendered_frames > 0 ? elapsed * 1000.0 / rendered_frames : 0.0,
                static_cast<double>(world->player().position.x),
                static_cast<double>(world->player().position.y),
                static_cast<double>(world->player().position.z), renderer->draw_calls());
        }
    }

    if (!options.bench) {
        std::string error;
        (void)settings.save(options.settings_path, &error);
    }
    if (audio_device) {
        audio_device->stop();
    }
    audio_device.reset();
    clips.reset();
    mixer.reset();
    capture_buffer.reset();
    renderer->destroy();
    renderer.reset();
    if (content != nullptr) {
        content->close();
        content.reset();
    }
    if (scripts != nullptr) {
        for (const std::string& line : scripts->reload_log()) {
            WHALE_LOG_INFO("game.scripts", "{}", line);
        }
        scripts->shutdown();
        scripts.reset();
    }
    // Flush progress while the filesystem and the catalog are still alive.
    shutdown_services();
    // Localisation CI gate: every key the UI asked for but no catalog provides is
    // reported here, and --strict-locale turns it into a failing launch.
    if (!localization.missing_keys().empty()) {
        for (const std::string& key : localization.missing_keys()) {
            WHALE_LOG_WARN("game.locale", "missing string '{}' in language '{}'", key,
                         localization.language());
        }
        if (options.strict_locale && bench_exit == 0) {
            bench_exit = 2;
        }
    }

    world.reset();
    // Release the cutscene frame texture while the UI backend can still forget
    // its descriptor and the device is still alive.
    stop_cutscene();
    ui_renderer.destroy();
    if (imgui != nullptr) {
        imgui->shutdown();
        imgui.reset();
    }
    device.destroy();
    window.destroy();
    platform::Window::shutdown();
    if (log) {
        log->close();
    }
    log.reset();
    return bench_exit;
}

GameApp::GameApp() : impl_(std::make_unique<Impl>()) {}
GameApp::~GameApp() = default;

int GameApp::run(const GameOptions& options) {
    return impl_->run(options);
}

} // namespace whale::game
