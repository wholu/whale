// whale_video - authors a cinematic sequence from a small JSON spec, inspects
// it frame by frame, and exports PNG frames + manifest (optionally muxed to
// MP4). Deterministic and graphics-free except for the PNG encoder.
//
//   whale_video author --spec video/example.cinematic.json --out shot.seq
//   whale_video inspect --sequence shot.seq --fps 60
//   whale_video export --sequence shot.seq --out shot_frames --fps 60 --frames 120
//   whale_video export --sequence shot.seq --out shot_frames \
//       --render-cmd "my_renderer --frame {index} --out \"{out}\""

#include "whale/automation/Json.h"
#include "whale/cinematic/CinematicTimeline.h"
#include "whale/cinematic/VideoExporter.h"
#include "whale/editor/Sequence.h"
#include "whale/editor/SequenceIO.h"
#include "whale/editor/Sequencer.h"
#include "whale/editor/UndoStack.h"
#include "whale/golden/Image.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;

using whale::Entity;
using whale::Quat;
using whale::Scene;
using whale::Transform;
using whale::Vec3;
using whale::f32;
using whale::f64;
using whale::i64;
using whale::u8;
using whale::u32;
using whale::u64;
using whale::usize;
using whale::editor::Sequence;
using whale::editor::Sequencer;
using whale::editor::UndoStack;
using whale::automation::Json;

constexpr f64 kDegToRad = 3.14159265358979323846 / 180.0;
constexpr i64 kTickResolution = static_cast<i64>(whale::editor::kSequenceTickResolution);

void usage() {
    std::printf(
        "usage:\n"
        "  whale_video --help\n"
        "  whale_video author --spec <json> --out <sequence.json>\n"
        "  whale_video inspect --sequence <seq> [--fps 60] [--frames N]\n"
        "  whale_video export --sequence <seq> --out <dir> [--fps 60] "
        "[--width 1280] [--height 720] [--frames N]\n"
        "                     [--audio <wav>] [--ffmpeg <path>] [--mp4 <file>] "
        "[--render-cmd <template>] [--diagnose-losses]\n"
        "\n"
        "export substitutes {index}, {tick}, {time} and {out} in --render-cmd. The\n"
        "command must write the PNG at {out}; without it a deterministic placeholder\n"
        "frame is generated instead.\n");
}

// Always reports a command failure and returns the process exit code.
int fail(const std::string& message) {
    std::fprintf(stderr, "whale_video: %s\n", message.c_str());
    return 1;
}

// Finds `--name value` among arguments starting at argv[2]. An empty `error`
// means "not present"; a present flag without a value sets an error.
bool option(int argc, char** argv, const char* name, std::string& value, std::string& error) {
    value.clear();
    for (int index = 2; index < argc; ++index) {
        if (std::string_view(argv[index]) != name) {
            continue;
        }
        if (index + 1 >= argc) {
            error = std::string(name) + " needs a value";
            return false;
        }
        value = argv[index + 1];
        return true;
    }
    return false;
}

// Valueless opt-in flag. Default OFF keeps the v1 fail-fast CLI unchanged.
bool has_flag(int argc, char** argv, const char* name) {
    for (int index = 2; index < argc; ++index) {
        if (std::string_view(argv[index]) == name) {
            return true;
        }
    }
    return false;
}

bool parse_u32(const std::string& text, u32& out) {
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    const unsigned long value = std::strtoul(text.c_str(), &end, 10);
    if (end != text.c_str() + text.size() || value == 0ul ||
        value > static_cast<unsigned long>(std::numeric_limits<u32>::max())) {
        return false;
    }
    out = static_cast<u32>(value);
    return true;
}

bool parse_optional_u32(int argc, char** argv, const char* name, u32 fallback, u32& out,
                        std::string& error) {
    std::string text;
    if (!option(argc, argv, name, text, error)) {
        if (!error.empty()) {
            return false;
        }
        out = fallback;
        return true;
    }
    return parse_u32(text, out);
}

const Json* member(const Json& object, const char* key) {
    return object.is_object() ? object.find(key) : nullptr;
}

u32 uint_or(const Json* value, u32 fallback) {
    if (value == nullptr || !value->is_number()) {
        return fallback;
    }
    const f64 number = value->as_number();
    if (!(number >= 0.0) || number > static_cast<f64>(std::numeric_limits<u32>::max())) {
        return fallback;
    }
    return static_cast<u32>(number);
}

f64 double_or(const Json* value, f64 fallback) {
    if (value == nullptr || !value->is_number()) {
        return fallback;
    }
    return value->as_number();
}

std::string string_or(const Json* value, std::string fallback) {
    if (value == nullptr || !value->is_string()) {
        return fallback;
    }
    return value->as_string();
}

bool bool_or(const Json* value, bool fallback) {
    if (value == nullptr || !value->is_bool()) {
        return fallback;
    }
    return value->as_bool();
}

i64 tick_at(const Json& entry) {
    const f64 tick = double_or(member(entry, "tick"), 0.0);
    if (!(tick > 0.0)) {
        return 0;
    }
    return static_cast<i64>(tick + 0.5);
}

Entity ensure_named_entity(Scene& scene, const std::string& name) {
    for (Entity candidate : scene.registry().entities()) {
        const whale::NameComponent* component =
            scene.registry().try_get<whale::NameComponent>(candidate);
        if (component != nullptr && component->name == name) {
            return candidate;
        }
    }
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<whale::NameComponent>(entity,
                                                   whale::NameComponent{name});
    return entity;
}

bool read_text(const fs::path& path, std::string& text, std::string& error) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        error = "cannot open '" + path.string() + "'";
        return false;
    }
    text.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    return true;
}

// Rebuilds a minimal scene from a sequence's bindings so Sequencer's ByHandle
// binding and camera cuts resolve when the sequence is opened later.
bool prepare_scene(const fs::path& path, Scene& scene, Sequence& seed, std::string& error) {
    if (!whale::editor::load_sequence_file(seed, path, &error)) {
        return false;
    }
    for (const whale::editor::SequenceBinding& binding : seed.bindings) {
        ensure_named_entity(scene, binding.name.empty() ? "Binding" : binding.name);
    }
    return true;
}

u32 default_frame_count(const Sequence& sequence, u32 fps) {
    const i64 duration = std::max<i64>(sequence.duration_ticks, 0);
    const f64 available = std::ceil(static_cast<f64>(duration) * static_cast<f64>(fps) /
                                    static_cast<f64>(kTickResolution));
    if (!(available > 0.0) || available > static_cast<f64>(std::numeric_limits<u32>::max())) {
        return 1;
    }
    return static_cast<u32>(available);
}

int command_author(int argc, char** argv) {
    std::string error;
    std::string spec_path;
    std::string out_path;
    if (!option(argc, argv, "--spec", spec_path, error) || !error.empty()) {
        return fail(error.empty() ? "--spec is required" : error);
    }
    if (!option(argc, argv, "--out", out_path, error) || !error.empty()) {
        return fail(error.empty() ? "--out is required" : error);
    }

    std::string text;
    if (!read_text(spec_path, text, error)) {
        return fail(error);
    }
    const Json spec = Json::parse(text, &error);
    if (!spec.is_object()) {
        return fail(error.empty() ? "spec must be a JSON object" : error);
    }

    const u32 fps = uint_or(member(spec, "fps"), 60u);
    const f64 duration_seconds = double_or(member(spec, "duration_seconds"), 2.0);
    const std::string name = string_or(member(spec, "name"), "Cinematic");
    if (fps == 0 || !(duration_seconds > 0.0)) {
        return fail("fps and duration_seconds must be positive");
    }
    const i64 duration_ticks = static_cast<i64>(duration_seconds * static_cast<f64>(kTickResolution) +
                                                0.5);

    Scene scene;
    UndoStack undo;
    Sequencer sequencer(scene, undo);
    sequencer.sequence().name = name;
    sequencer.sequence().duration_ticks = duration_ticks;
    sequencer.sequence().display_rate = fps;

    // One transform binding for the shot camera. A camera cut is added so
    // SequencePlayer::camera_pose() reports a pose during inspect/export.
    const Json* camera = member(spec, "camera");
    const std::string camera_name = string_or(camera != nullptr ? member(*camera, "name") : nullptr,
                                              "ShotCamera");
    const Entity camera_entity = ensure_named_entity(scene, camera_name);
    const u64 camera_binding = sequencer.add_binding(camera_entity, camera_name);
    if (camera_binding == 0) {
        return fail("could not create the camera binding");
    }

    const Json* keys = camera != nullptr ? member(*camera, "keys") : nullptr;
    if (keys == nullptr) {
        keys = member(spec, "keys");
    }
    if (keys != nullptr && keys->is_array()) {
        for (const Json& key : keys->as_array()) {
            const i64 tick = std::min<i64>(tick_at(key), duration_ticks);
            const Json* position = member(key, "position");
            Transform transform;
            if (position != nullptr && position->is_array() && position->as_array().size() >= 3u) {
                const auto& values = position->as_array();
                transform.position = Vec3{static_cast<f32>(values[0].as_number()),
                                          static_cast<f32>(values[1].as_number()),
                                          static_cast<f32>(values[2].as_number())};
            }
            const f64 yaw = double_or(member(key, "yaw"), 0.0);
            const f64 pitch = double_or(member(key, "pitch"), 0.0);
            transform.rotation = Quat::from_euler(static_cast<f32>(pitch * kDegToRad),
                                                  static_cast<f32>(yaw * kDegToRad), 0.0f);
            scene.transforms().set_local(camera_entity, transform);
            if (!sequencer.key_transform(camera_binding, tick)) {
                return fail("could not key transform at tick " + std::to_string(tick));
            }
        }
    }
    if (!sequencer.key_camera_cut(camera_binding, 0, duration_ticks)) {
        return fail("could not add the camera cut");
    }

    const Json* visibility = member(spec, "visibility");
    if (visibility != nullptr && visibility->is_array()) {
        for (const Json& entry : visibility->as_array()) {
            const std::string entity_name = string_or(member(entry, "entity"), "Hero");
            const bool visible = bool_or(member(entry, "visible"), true);
            const Entity target = ensure_named_entity(scene, entity_name);
            u64 binding = sequencer.binding_for_entity(target);
            if (binding == 0) {
                binding = sequencer.add_binding(target, entity_name);
            }
            const std::string payload =
                std::to_string(target) + ":" + (visible ? "1" : "0");
            const i64 tick = std::min<i64>(tick_at(entry), duration_ticks);
            if (!sequencer.key_event(binding, tick, "set_visibility", payload)) {
                return fail("could not key visibility event at tick " + std::to_string(tick));
            }
        }
    }

    const Json* audio = member(spec, "audio");
    if (audio != nullptr && audio->is_array()) {
        for (const Json& cue : audio->as_array()) {
            const i64 start_tick = std::min<i64>(tick_at(cue), duration_ticks);
            const f64 seconds = double_or(member(cue, "duration_seconds"), 1.0);
            const i64 length = static_cast<i64>(std::max(seconds, 0.0) *
                                                    static_cast<f64>(kTickResolution) + 0.5);
            const std::string asset = string_or(member(cue, "asset"), "");
            const f32 volume = static_cast<f32>(double_or(member(cue, "volume"), 1.0));
            const f32 pitch = static_cast<f32>(double_or(member(cue, "pitch"), 1.0));
            if (!sequencer.key_audio(camera_binding, start_tick, length, asset, volume, pitch)) {
                return fail("could not key audio cue at tick " + std::to_string(start_tick));
            }
        }
    }

    const fs::path parent = fs::path(out_path).parent_path();
    if (!parent.empty()) {
        std::error_code code;
        fs::create_directories(parent, code);
    }
    if (!sequencer.save(out_path, &error)) {
        return fail(error.empty() ? "could not save sequence" : error);
    }
    std::printf("wrote '%s': %u fps, %.3f s, %u binding(s)\n", out_path.c_str(), fps,
                duration_seconds, static_cast<u32>(sequencer.sequence().bindings.size()));
    return 0;
}

int command_inspect(int argc, char** argv) {
    std::string error;
    std::string sequence_path;
    if (!option(argc, argv, "--sequence", sequence_path, error) || !error.empty()) {
        return fail(error.empty() ? "--sequence is required" : error);
    }
    u32 fps = 60;
    u32 requested = 0;
    if (!parse_optional_u32(argc, argv, "--fps", 60, fps, error) || !error.empty()) {
        return fail(error.empty() ? "--fps needs a positive integer" : error);
    }
    std::string frames_text;
    if (option(argc, argv, "--frames", frames_text, error)) {
        if (!parse_u32(frames_text, requested)) {
            return fail("--frames needs a positive integer");
        }
    }
    if (!error.empty()) {
        return fail(error);
    }

    Scene scene;
    Sequence seed;
    if (!prepare_scene(sequence_path, scene, seed, error)) {
        return fail(error);
    }
    UndoStack undo;
    whale::cinematic::CinematicTimeline timeline(scene, undo);
    if (!timeline.open(sequence_path, &error)) {
        return fail(error);
    }
    const u32 count = requested != 0 ? requested : default_frame_count(seed, fps);
    if (!timeline.configure(fps, 0, count, &error)) {
        return fail(error);
    }

    for (const whale::cinematic::CinematicFrame& frame : timeline.plan()) {
        if (frame.camera.has_value()) {
            const auto& pose = *frame.camera;
            std::printf("%u %lld %.6f camera(%.2f,%.2f,%.2f,%.3f,%.3f) events=%zu audio=%zu\n",
                        frame.index, static_cast<long long>(frame.tick), frame.time_seconds,
                        pose.position.x, pose.position.y, pose.position.z, pose.yaw, pose.pitch,
                        frame.events.size(), frame.audio.size());
        } else {
            std::printf("%u %lld %.6f camera(none) events=%zu audio=%zu\n", frame.index,
                        static_cast<long long>(frame.tick), frame.time_seconds,
                        frame.events.size(), frame.audio.size());
        }
    }
    return 0;
}

std::string substitute_render_command(std::string command, u32 index,
                                       const whale::cinematic::CinematicFrame& frame,
                                       const fs::path& output) {
    const auto replace = [&command](std::string_view token, const std::string& value) {
        usize position = 0;
        while ((position = command.find(token, position)) != std::string::npos) {
            command.replace(position, token.size(), value);
            position += value.size();
        }
    };
    char time_buffer[64] = {};
    std::snprintf(time_buffer, sizeof time_buffer, "%.6f", frame.time_seconds);
    replace("{index}", std::to_string(index));
    replace("{tick}", std::to_string(frame.tick));
    replace("{time}", time_buffer);
    replace("{out}", output.string());
    return command;
}

int command_export(int argc, char** argv) {
    std::string error;
    std::string sequence_path;
    std::string out_path;
    if (!option(argc, argv, "--sequence", sequence_path, error) || !error.empty()) {
        return fail(error.empty() ? "--sequence is required" : error);
    }
    if (!option(argc, argv, "--out", out_path, error) || !error.empty()) {
        return fail(error.empty() ? "--out is required" : error);
    }

    u32 fps = 60;
    u32 width = 1280;
    u32 height = 720;
    u32 requested = 0;
    if (!parse_optional_u32(argc, argv, "--fps", 60, fps, error) ||
        !parse_optional_u32(argc, argv, "--width", 1280, width, error) ||
        !parse_optional_u32(argc, argv, "--height", 720, height, error) || !error.empty()) {
        return fail(error.empty() ? "--fps/--width/--height need positive integers" : error);
    }
    std::string text;
    if (option(argc, argv, "--frames", text, error)) {
        if (!parse_u32(text, requested)) {
            return fail("--frames needs a positive integer");
        }
    }
    if (!error.empty()) {
        return fail(error);
    }

    const bool diagnose_losses = has_flag(argc, argv, "--diagnose-losses");
    std::string render_command;
    const bool has_render = option(argc, argv, "--render-cmd", render_command, error);
    if (!error.empty()) {
        return fail(error);
    }
    std::string audio_path;
    const bool has_audio = option(argc, argv, "--audio", audio_path, error);
    if (!error.empty()) {
        return fail(error);
    }
    std::string ffmpeg_path;
    std::string mp4_path;
    const bool has_ffmpeg = option(argc, argv, "--ffmpeg", ffmpeg_path, error);
    const bool has_mp4 = option(argc, argv, "--mp4", mp4_path, error);
    if (!error.empty()) {
        return fail(error);
    }
    if (has_ffmpeg != has_mp4) {
        return fail("--ffmpeg and --mp4 must be supplied together");
    }

    Scene scene;
    Sequence seed;
    if (!prepare_scene(sequence_path, scene, seed, error)) {
        return fail(error);
    }
    UndoStack undo;
    whale::cinematic::CinematicTimeline timeline(scene, undo);
    if (!timeline.open(sequence_path, &error)) {
        return fail(error);
    }
    const u32 count = requested != 0 ? requested : default_frame_count(seed, fps);
    if (!timeline.configure(fps, 0, count, &error)) {
        return fail(error);
    }

    whale::cinematic::VideoExportConfig config;
    config.output_dir = out_path;
    config.width = width;
    config.height = height;
    config.fps = fps;
    config.start_frame = timeline.start_frame();
    if (has_audio) {
        config.audio = audio_path;
    }
    if (has_ffmpeg) {
        config.ffmpeg = ffmpeg_path;
        config.mp4 = mp4_path;
    } else {
        config.ffmpeg.clear();
    }
    config.diagnose_losses = diagnose_losses;

    const whale::cinematic::FrameWriter writer =
        [](const fs::path& path, u32 frame_width, u32 frame_height,
           std::span<const whale::u8> rgba, std::string* writer_error) {
            return whale::golden::write_png(path, frame_width, frame_height, rgba, false,
                                             writer_error);
        };
    whale::cinematic::VideoExporter exporter(writer);
    if (!exporter.begin(config, &error)) {
        return fail(error);
    }
    if (diagnose_losses) {
        exporter.set_requested_frames(count);
    }

    std::vector<whale::cinematic::CinematicFrame> frames;
    frames.reserve(timeline.frame_count());
    u32 enabled = 0;
    u32 disabled = 0;
    for (u32 index = 0; index < timeline.frame_count(); ++index) {
        whale::cinematic::CinematicFrame frame = timeline.evaluate(index);
        timeline.apply_visibility(frame, enabled, disabled);

        const fs::path target = exporter.frame_path(index);
        if (has_render) {
            const std::string command = substitute_render_command(render_command, index, frame, target);
            const int status = std::system(command.c_str());
            if (status != 0) {
                if (!diagnose_losses) {
                    return fail("render command exited with status " + std::to_string(status));
                }
                exporter.note_lost_frame(index, "render_status_nonzero", std::to_string(status));
            } else {
                std::error_code code;
                if (!fs::exists(target, code)) {
                    if (!diagnose_losses) {
                        return fail("render command did not produce '" + target.string() + "'");
                    }
                    exporter.note_lost_frame(index, "render_output_missing", target.string());
                } else {
                    const u64 bytes = static_cast<u64>(fs::file_size(target, code));
                    if (diagnose_losses && (code || bytes == 0u)) {
                        exporter.note_lost_frame(index, "render_output_empty", target.string());
                    } else {
                        exporter.note_external_frame(code ? 0u : bytes);
                    }
                }
            }
        } else {
            const std::vector<whale::u8> rgba =
                whale::cinematic::VideoExporter::make_placeholder_frame(index, width, height);
            if (!exporter.write_frame(index, rgba, &error)) {
                if (!diagnose_losses) {
                    return fail(error);
                }
                // write_frame already recorded the reason in the loss ledger.
            }
        }
        frames.push_back(std::move(frame));
    }

    if (config.write_manifest && !exporter.write_manifest(frames, &error)) {
        return fail(error);
    }
    if (has_ffmpeg && !exporter.mux(&error)) {
        return fail(error);
    }

    const whale::cinematic::VideoExportStats& stats = exporter.stats();
    std::printf("frames=%llu bytes=%llu manifest=%s visibility(on=%u off=%u) audio_cues=%llu\n",
                static_cast<unsigned long long>(stats.frames_written),
                static_cast<unsigned long long>(stats.bytes_written),
                stats.manifest_written ? "yes" : "no", enabled, disabled,
                static_cast<unsigned long long>(stats.audio_cues));
    if (diagnose_losses) {
        const std::string cause = exporter.failure_cause();
        std::printf("lost_frames=%llu mp4_status=%s cause=%s\n",
                    static_cast<unsigned long long>(stats.lost_frames),
                    exporter.mux_status().c_str(), cause.c_str());
        if (!cause.empty()) {
            // The manifest and mux are still published as evidence; the run is
            // reported as failed with the cause appended after the v1 prefix.
            return fail(cause);
        }
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        usage();
        return 2;
    }
    const std::string command = argv[1];
    if (command == "--help" || command == "-h" || command == "help") {
        usage();
        return 0;
    }
    if (command == "author") {
        return command_author(argc, argv);
    }
    if (command == "inspect") {
        return command_inspect(argc, argv);
    }
    if (command == "export") {
        return command_export(argc, argv);
    }
    std::fprintf(stderr, "whale_video: unknown command '%s'\n", command.c_str());
    usage();
    return 2;
}
