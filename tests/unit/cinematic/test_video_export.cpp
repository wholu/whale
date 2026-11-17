#include "whale/automation/Json.h"
#include "whale/cinematic/CinematicTimeline.h"
#include "whale/cinematic/VideoExporter.h"
#include "whale/editor/Sequence.h"
#include "whale/editor/SequenceIO.h"
#include "whale/editor/Sequencer.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::editor;
using namespace whale::cinematic;

namespace {

fs::path temp_path(const char* name) {
    return fs::temp_directory_path() / name;
}

} // namespace

TEST_CASE(video_tick_mapping_exact) {
    Scene scene;
    UndoStack undo;
    CinematicTimeline timeline(scene, undo);
    std::string error;

    REQUIRE(timeline.configure(60u, 0u, 60u, &error));
    CHECK(error.empty());
    CHECK(timeline.tick_for_frame(1u) == 400);
    CHECK(timeline.tick_for_frame(60u) == 24000);
    CHECK_NEAR(timeline.time_for_frame(1u), 1.0 / 60.0, 1.0e-12);
    CHECK_NEAR(timeline.time_for_frame(60u), 1.0, 1.0e-12);

    REQUIRE(timeline.configure(24u, 0u, 10u, &error));
    CHECK(timeline.tick_for_frame(1u) == 1000);
    CHECK_NEAR(timeline.time_for_frame(1u), 1.0 / 24.0, 1.0e-12);
}

TEST_CASE(video_timeline_plan_deterministic) {
    Scene scene;
    const Entity camera = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(camera, NameComponent{"VideoCamera"});
    UndoStack undo;
    Sequencer sequencer(scene, undo);
    sequencer.sequence().name = "Determinism";
    sequencer.sequence().duration_ticks = 48000;
    sequencer.sequence().display_rate = 60;

    const u64 binding = sequencer.add_binding(camera, "VideoCamera");
    REQUIRE(binding != 0);
    REQUIRE(sequencer.key_transform(binding, 0));
    scene.transforms().set_local(camera, Vec3{5.0f, 0.0f, 0.0f}, Quat::identity(), Vec3::one());
    REQUIRE(sequencer.key_transform(binding, 12000));
    scene.transforms().set_local(camera, Vec3{10.0f, 0.0f, 0.0f}, Quat::identity(), Vec3::one());
    REQUIRE(sequencer.key_transform(binding, 24000));
    REQUIRE(sequencer.key_camera_cut(binding, 0, 48000));
    REQUIRE(sequencer.key_event(binding, 800, "marker", "payload-A"));

    const fs::path path = temp_path("whale_video_plan_test.seq");
    std::string error;
    REQUIRE(sequencer.save(path, &error));
    CHECK(error.empty());

    Scene replay;
    const Entity replay_camera = replay.create_with_transform();
    replay.registry().emplace<NameComponent>(replay_camera, NameComponent{"VideoCamera"});
    UndoStack replay_undo;
    CinematicTimeline timeline(replay, replay_undo);
    REQUIRE(timeline.open(path, &error));
    CHECK(error.empty());
    REQUIRE(timeline.configure(60u, 0u, 4u, &error));
    CHECK(timeline.frame_count() == 4u);

    const std::vector<CinematicFrame> first = timeline.plan();
    const std::vector<CinematicFrame> second = timeline.plan();
    REQUIRE(first.size() == 4u);
    REQUIRE(second.size() == first.size());

    for (usize index = 0; index < first.size(); ++index) {
        const CinematicFrame& a = first[index];
        const CinematicFrame& b = second[index];
        CHECK(a.index == b.index);
        CHECK(a.tick == b.tick);
        CHECK_NEAR(a.time_seconds, b.time_seconds, 1.0e-12);
        CHECK(a.camera.has_value() == b.camera.has_value());
        if (a.camera.has_value() && b.camera.has_value()) {
            CHECK_NEAR(a.camera->position.x, b.camera->position.x, 1.0e-6);
            CHECK_NEAR(a.camera->yaw, b.camera->yaw, 1.0e-6);
        }
        REQUIRE(a.events.size() == b.events.size());
        for (usize event = 0; event < a.events.size(); ++event) {
            CHECK(a.events[event].tick == b.events[event].tick);
            CHECK(a.events[event].name == b.events[event].name);
            CHECK(a.events[event].payload == b.events[event].payload);
        }
        CHECK(a.audio.size() == b.audio.size());
    }
    CHECK(first[2u].events.size() == 1u);
    CHECK(first[2u].events[0u].payload == "payload-A");

    fs::remove(path);
}

TEST_CASE(video_visibility_event_counts) {
    Scene scene;
    UndoStack undo;
    CinematicTimeline timeline(scene, undo);

    CinematicFrame hidden;
    hidden.events.push_back(SequenceFiredEvent{0u, 100, "set_visibility", "42:0"});
    u32 enabled = 0;
    u32 disabled = 0;
    timeline.apply_visibility(hidden, enabled, disabled);
    CHECK(enabled == 0u);
    CHECK(disabled == 1u);

    CinematicFrame shown;
    shown.events.push_back(SequenceFiredEvent{0u, 100, "set_visibility", "visible=true"});
    u32 shown_enabled = 0;
    u32 shown_disabled = 0;
    timeline.apply_visibility(shown, shown_enabled, shown_disabled);
    CHECK(shown_enabled == 1u);
    CHECK(shown_disabled == 0u);

    CinematicFrame malformed;
    malformed.events.push_back(SequenceFiredEvent{0u, 100, "set_visibility", "not a payload"});
    malformed.events.push_back(SequenceFiredEvent{0u, 100, "set_visibility", "42:maybe"});
    malformed.events.push_back(SequenceFiredEvent{0u, 100, "other_event", "42:0"});
    u32 bad_enabled = 0;
    u32 bad_disabled = 0;
    timeline.apply_visibility(malformed, bad_enabled, bad_disabled);
    CHECK(bad_enabled == 0u);
    CHECK(bad_disabled == 0u);
}

TEST_CASE(video_frame_writer_and_manifest) {
    std::vector<fs::path> paths;
    std::vector<usize> sizes;
    const FrameWriter writer = [&paths, &sizes](const fs::path& path, u32, u32,
                                                std::span<const u8> rgba, std::string*) {
        paths.push_back(path);
        sizes.push_back(rgba.size());
        return true;
    };

    VideoExporter exporter(writer);
    VideoExportConfig config;
    config.output_dir = temp_path("whale_video_frames_test");
    config.width = 4u;
    config.height = 4u;
    fs::remove_all(config.output_dir);

    std::string error;
    REQUIRE(exporter.begin(config, &error));
    CHECK(error.empty());

    const std::vector<u8> rgba(4u * 4u * 4u, 7u);
    for (u32 index = 0; index < 3u; ++index) {
        REQUIRE(exporter.write_frame(index, rgba, &error));
    }
    CHECK(exporter.stats().frames_written == 3u);
    CHECK(exporter.stats().bytes_written == 3u * 64u);
    REQUIRE(paths.size() == 3u);
    CHECK(paths[0u].filename() == "frame_00000.png");
    CHECK(paths[1u].filename() == "frame_00001.png");
    CHECK(paths[2u].filename() == "frame_00002.png");
    REQUIRE(sizes.size() == 3u);
    CHECK(sizes[0u] == 64u);

    std::vector<CinematicFrame> frames(3u);
    for (u32 index = 0; index < 3u; ++index) {
        frames[index].index = index;
        frames[index].tick = static_cast<i64>(index) * 400;
        frames[index].time_seconds = static_cast<f64>(index) / 60.0;
    }
    REQUIRE(exporter.write_manifest(frames, &error));
    CHECK(exporter.stats().manifest_written);

    std::ifstream stream(config.output_dir / "manifest.json");
    REQUIRE(stream.good());
    const std::string manifest((std::istreambuf_iterator<char>(stream)),
                               std::istreambuf_iterator<char>());
    std::string json_error;
    const automation::Json parsed = automation::Json::parse(manifest, &json_error);
    REQUIRE(parsed.is_object());
    const automation::Json* frame_count = parsed.find("frame_count");
    REQUIRE(frame_count != nullptr);
    CHECK(frame_count->as_u64() == 3u);
    const automation::Json* fps = parsed.find("fps");
    REQUIRE(fps != nullptr);
    CHECK(fps->as_number() == 60.0);
    CHECK(parsed.find("format") != nullptr);

    stream.close();
    fs::remove_all(config.output_dir);
}

TEST_CASE(video_ffmpeg_command_shape) {
    VideoExportConfig config;
    config.output_dir = "frames";
    config.width = 1280u;
    config.height = 720u;
    config.fps = 60u;
    config.audio = "shot.wav";
    config.ffmpeg = "ffmpeg";
    config.mp4 = "shot.mp4";

    VideoExporter exporter;
    std::string error;
    REQUIRE(exporter.begin(config, &error));
    const std::string command = exporter.ffmpeg_command();
    CHECK(command.find("-framerate 60") != std::string::npos);
    CHECK(command.find("-start_number 0") != std::string::npos);
    CHECK(command.find("frame_%05d.png") != std::string::npos);
    CHECK(command.find("shot.wav") != std::string::npos);
    CHECK(command.find("-c:v libx264") != std::string::npos);
    CHECK(command.find("-pix_fmt yuv420p") != std::string::npos);
    CHECK(command.find("-c:a aac") != std::string::npos);
    CHECK(command.find("-shortest") != std::string::npos);
    CHECK(command.find("shot.mp4") != std::string::npos);

    VideoExportConfig no_mp4 = config;
    no_mp4.mp4.clear();
    VideoExporter no_mp4_exporter;
    CHECK(!no_mp4_exporter.mux(&error));
    CHECK(!error.empty());
}


// frames says why; lost frames are tallied by reason and a combined mp4 with
// missing footage is marked partial
// Whale has no PlayCheck players or PIE recorder, so the rules are applied to
// one export run at the shipped `whale_video` choke.

std::vector<CinematicFrame> planned_frames(u32 count) {
    std::vector<CinematicFrame> frames(count);
    for (u32 index = 0; index < count; ++index) {
        frames[index].index = index;
        frames[index].tick = static_cast<i64>(index) * 400;
        frames[index].time_seconds = static_cast<f64>(index) / 60.0;
    }
    return frames;
}

automation::Json read_manifest(const fs::path& output_dir) {
    std::ifstream stream(output_dir / "manifest.json");
    if (!stream.good()) {
        return automation::Json();
    }
    const std::string text((std::istreambuf_iterator<char>(stream)),
                           std::istreambuf_iterator<char>());
    return automation::Json::parse(text, nullptr);
}

TEST_CASE(video_gate_off_fail_fast_keeps_v1_manifest) {
    VideoExportConfig config;
    config.output_dir = temp_path("whale_video_v1_parity_test");
    config.width = 2u;
    config.height = 2u;
    CHECK(!config.diagnose_losses);
    fs::remove_all(config.output_dir);

    u32 calls = 0;
    const FrameWriter writer = [&calls](const fs::path&, u32, u32, std::span<const u8>,
                                        std::string* error) {
        if (calls++ == 1u) {
            if (error != nullptr) {
                *error = "synthetic writer failure";
            }
            return false;
        }
        return true;
    };
    VideoExporter exporter(writer);
    std::string error;
    REQUIRE(exporter.begin(config, &error));
    const std::vector<u8> rgba(16u, 7u);
    REQUIRE(exporter.write_frame(0u, rgba, &error));
    std::string frame_error;
    CHECK(!exporter.write_frame(1u, rgba, &frame_error));
    CHECK(frame_error == "synthetic writer failure");

    CHECK(exporter.stats().lost_frames == 0u);
    CHECK(exporter.failure_cause().empty());
    CHECK(exporter.lost_frame_reasons().empty());
    CHECK(exporter.mux_status() == "ok");

    const std::vector<CinematicFrame> frames = planned_frames(2u);
    REQUIRE(exporter.write_manifest(frames, &error));
    const automation::Json manifest = read_manifest(config.output_dir);
    REQUIRE(manifest.is_object());
    REQUIRE(manifest.find("frame_count") != nullptr);
    CHECK(manifest.find("frame_count")->as_u64() == 2u); // planned count, byte-identical to v1
    CHECK(manifest.find("missing_frames") == nullptr);
    CHECK(manifest.find("missing_frame_reasons") == nullptr);
    CHECK(manifest.find("failure_cause") == nullptr);
    CHECK(manifest.find("mp4_status") == nullptr);
    fs::remove_all(config.output_dir);
}

TEST_CASE(video_lost_frame_reason_ledger_counts_by_reason_and_earliest) {
    VideoExportConfig config;
    config.output_dir = temp_path("whale_video_loss_ledger_test");
    config.width = 2u;
    config.height = 2u;
    config.diagnose_losses = true;
    fs::remove_all(config.output_dir);

    u32 calls = 0;
    const FrameWriter writer = [&calls](const fs::path&, u32, u32, std::span<const u8>,
                                        std::string* error) {
        const u32 current = calls++;
        if (current == 2u || current == 4u) {
            if (error != nullptr) {
                *error = "synthetic writer failure";
            }
            return false;
        }
        return true;
    };
    VideoExporter exporter(writer);
    std::string error;
    REQUIRE(exporter.begin(config, &error));
    exporter.set_requested_frames(6u);
    const std::vector<u8> rgba(16u, 7u);
    for (u32 index = 0; index < 6u; ++index) {
        std::string frame_error;
        (void)exporter.write_frame(index, rgba, &frame_error);
    }

    CHECK(exporter.stats().frames_written == 4u);
    CHECK(exporter.stats().lost_frames == 2u);
    REQUIRE(exporter.lost_frame_indices().size() == 2u);
    CHECK(exporter.lost_frame_indices()[0u] == 2u);
    CHECK(exporter.lost_frame_indices()[1u] == 4u);
    REQUIRE(exporter.lost_frame_reasons().size() == 1u);
    CHECK(exporter.lost_frame_reasons()[0u].reason == "frame_writer_failed");
    CHECK(exporter.lost_frame_reasons()[0u].count == 2u);
    CHECK(exporter.earliest_lost_frame() == "2 (frame_writer_failed)");

    const std::string cause = exporter.failure_cause();
    CHECK(cause.find("2 of 6 requested frames were lost") == 0u);
    CHECK(cause.find("frame_writer_failed=2") != std::string::npos);
    CHECK(cause.find("the earliest was 2 (frame_writer_failed)") != std::string::npos);

    const std::vector<CinematicFrame> frames = planned_frames(6u);
    REQUIRE(exporter.write_manifest(frames, &error));
    const automation::Json manifest = read_manifest(config.output_dir);
    REQUIRE(manifest.is_object());
    CHECK(manifest.find("frame_count")->as_u64() == 4u);
    CHECK(manifest.find("planned_frames")->as_u64() == 6u);
    const automation::Json* missing = manifest.find("missing_frames");
    REQUIRE(missing != nullptr);
    REQUIRE(missing->as_array().size() == 2u);
    CHECK(missing->as_array()[0u].as_u64() == 2u);
    const automation::Json* reasons = manifest.find("missing_frame_reasons");
    REQUIRE(reasons != nullptr);
    const automation::Json* tally = reasons->find("frame_writer_failed");
    REQUIRE(tally != nullptr);
    CHECK(tally->as_u64() == 2u);
    CHECK(manifest.find("failure_cause")->as_string() == cause);
    fs::remove_all(config.output_dir);
}

TEST_CASE(video_external_render_loss_reasons_are_tallied) {
    VideoExportConfig config;
    config.output_dir = temp_path("whale_video_external_loss_test");
    config.width = 2u;
    config.height = 2u;
    config.diagnose_losses = true;
    fs::remove_all(config.output_dir);

    const FrameWriter writer = [](const fs::path&, u32, u32, std::span<const u8>, std::string*) {
        return true;
    };
    VideoExporter exporter(writer);
    std::string error;
    REQUIRE(exporter.begin(config, &error));
    exporter.set_requested_frames(5u);
    exporter.note_lost_frame(1u, "render_status_nonzero", "3");
    exporter.note_lost_frame(3u, "render_output_missing", "frame_00003.png");
    exporter.note_lost_frame(3u, "render_output_missing", "frame_00003.png");
    exporter.note_lost_frame(4u, "render_output_empty", "frame_00004.png");

    CHECK(exporter.stats().lost_frames == 4u);
    REQUIRE(exporter.lost_frame_reasons().size() == 3u);
    CHECK(exporter.lost_frame_reasons()[0u].reason == "render_status_nonzero");
    CHECK(exporter.lost_frame_reasons()[0u].count == 1u);
    CHECK(exporter.lost_frame_reasons()[1u].reason == "render_output_missing");
    CHECK(exporter.lost_frame_reasons()[1u].count == 2u);
    CHECK(exporter.lost_frame_reasons()[2u].reason == "render_output_empty");
    CHECK(exporter.earliest_lost_frame() == "1 (render_status_nonzero)");
    const std::string cause = exporter.failure_cause();
    CHECK(cause.find("4 of 5 requested frames were lost") == 0u);
    CHECK(cause.find("render_output_missing=2") != std::string::npos);

    // Note: a real render-cmd failure is counted at the CLI choke; this test
    // exercises the same ledger entry points the CLI calls.
    fs::remove_all(config.output_dir);
}

TEST_CASE(video_partial_mux_status_publishes_missing_frames) {
    VideoExportConfig config;
    config.output_dir = temp_path("whale_video_partial_mux_test");
    config.width = 2u;
    config.height = 2u;
    config.diagnose_losses = true;
    config.ffmpeg = "ffmpeg";
    config.mp4 = "shot.mp4";
    fs::remove_all(config.output_dir);

    const FrameWriter writer = [](const fs::path&, u32, u32, std::span<const u8>, std::string*) {
        return true;
    };
    VideoExporter exporter(writer);
    std::string error;
    REQUIRE(exporter.begin(config, &error));
    exporter.set_requested_frames(3u);
    exporter.note_lost_frame(1u, "render_status_nonzero", "7");
    const std::vector<u8> rgba(16u, 7u);
    REQUIRE(exporter.write_frame(0u, rgba, &error));
    REQUIRE(exporter.write_frame(2u, rgba, &error));

    const std::vector<CinematicFrame> frames = planned_frames(3u);
    REQUIRE(exporter.write_manifest(frames, &error));
    CHECK(exporter.mux_status() == "partial");
    const automation::Json manifest = read_manifest(config.output_dir);
    REQUIRE(manifest.is_object());
    CHECK(manifest.find("mp4_status")->as_string() == "partial");
    CHECK(manifest.find("frame_count")->as_u64() == 2u);
    CHECK(exporter.stats().manifest_written);
    // ffmpeg is optional and absent on this host; the partial status is still
    // published by the manifest, so a failed mux cannot masquerade as success.
    CHECK(!exporter.mux(&error));
    CHECK(exporter.mux_status() == "partial");
    fs::remove_all(config.output_dir);
}

TEST_CASE(video_zero_delivered_frames_reports_a_cause) {
    VideoExportConfig config;
    config.output_dir = temp_path("whale_video_zero_frames_test");
    config.width = 2u;
    config.height = 2u;
    config.diagnose_losses = true;
    fs::remove_all(config.output_dir);

    VideoExporter exporter;
    std::string error;
    REQUIRE(exporter.begin(config, &error));
    exporter.set_requested_frames(3u);
    exporter.note_lost_frame(0u, "render_status_nonzero", "1");
    exporter.note_lost_frame(1u, "render_status_nonzero", "1");
    exporter.note_lost_frame(2u, "render_status_nonzero", "1");

    CHECK(exporter.stats().frames_written == 0u);
    const std::string cause = exporter.failure_cause();
    CHECK(cause.find("3 of 3 requested frames were lost") == 0u);
    REQUIRE(exporter.write_manifest(planned_frames(3u), &error));
    const automation::Json manifest = read_manifest(config.output_dir);
    REQUIRE(manifest.is_object());
    CHECK(manifest.find("frame_count")->as_u64() == 0u);
    CHECK(manifest.find("failure_cause")->as_string() == cause);
    CHECK(manifest.find("missing_frames")->as_array().size() == 3u);
    fs::remove_all(config.output_dir);
}

TEST_CASE(video_placeholder_frame_deterministic) {
    const std::vector<u8> first = VideoExporter::make_placeholder_frame(0u, 16u, 8u);
    const std::vector<u8> again = VideoExporter::make_placeholder_frame(0u, 16u, 8u);
    const std::vector<u8> moved = VideoExporter::make_placeholder_frame(1u, 16u, 8u);

    CHECK(first.size() == 16u * 8u * 4u);
    CHECK(first == again);
    CHECK(first != moved);
    CHECK(first[3u] == 255u);
}
