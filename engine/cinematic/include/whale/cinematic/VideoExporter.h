#pragma once

#include "whale/cinematic/CinematicTimeline.h"
#include "whale/core/Config.h"

#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::cinematic {

namespace fs = std::filesystem;

struct VideoExportConfig {
    fs::path output_dir;
    u32 width = 1280;
    u32 height = 720;
    u32 fps = 60;
    u32 start_frame = 0;
    fs::path audio;
    fs::path mp4;
    fs::path ffmpeg = "ffmpeg";
    bool write_manifest = true;
    // Opt-in loss diagnostics (default OFF). With it on a lost frame is counted
    // by reason, the earliest is remembered, the manifest is still written and
    // an ffmpeg output over gaps is marked `partial` instead of `ok`.
    // (PlayCheck: a run that loses
    // frames says why; lost-frame reason counts are published even on runs that
    // did not fail; combined mp4 with missing players is marked partial).
    // Whale has no PlayCheck players, PIE recorder or Slate capture, so the
    // rules are applied to one export run at the shipped CLI choke.
    bool diagnose_losses = false;
};

// Injected PNG encoder. The module is graphics-free: callers pass
// golden::write_png in the tool and a recording lambda in tests.
using FrameWriter =
    std::function<bool(const fs::path&, u32, u32, std::span<const u8>, std::string*)>;

struct VideoExportStats {
    u64 frames_written = 0;
    u64 bytes_written = 0;
    bool manifest_written = false;
    u64 visibility_events = 0;
    u64 audio_cues = 0;
    u64 lost_frames = 0;
    u64 partial_muxes = 0;
};

// One reason in the loss ledger. Insertion order is stable so manifests are
// reproducible; the count is the number of frames lost for that reason.
struct LostFrameReasonCount {
    std::string reason;
    u64 count = 0;
};

// Writes a numbered PNG sequence, a JSON manifest, and (optionally) invokes
// ffmpeg to mux the frames with an audio track. No graphics dependency.
class VideoExporter {
public:
    explicit VideoExporter(FrameWriter writer = {}) : writer_(std::move(writer)) {}

    bool begin(const VideoExportConfig& config, std::string* error = nullptr);

    // `index` is relative to config.start_frame; the file name uses the
    // absolute frame number so ffmpeg's -start_number matches the first file.
    bool write_frame(u32 index, std::span<const u8> rgba, std::string* error = nullptr);

    bool write_manifest(const std::vector<CinematicFrame>& frames, std::string* error = nullptr);

    [[nodiscard]] std::string ffmpeg_command() const;
    bool mux(std::string* error = nullptr);

    [[nodiscard]] const VideoExportStats& stats() const noexcept { return stats_; }
    [[nodiscard]] const VideoExportConfig& config() const noexcept { return config_; }

    [[nodiscard]] fs::path frame_path(u32 index) const;

    // Counts a frame produced by an external --render-cmd rather than by the
    // injected writer. Bytes are optional because the exporter never sees them.
    void note_external_frame(u64 bytes = 0) {
        ++stats_.frames_written;
        stats_.bytes_written += bytes;
    }

    // Planned frame count. Used by the cause text as the denominator; zero
    // falls back to delivered + lost frames.
    void set_requested_frames(u32 count) noexcept { requested_frames_ = count; }

    // One choke for every lost frame: records the index, tallies the reason and
    // keeps the earliest loss. No-op when loss diagnostics are off.
    void note_lost_frame(u32 index, std::string_view reason, std::string_view detail = {});

    // "<lost> of <requested> requested frames were lost (<reason>=<count>, ...);
    // the earliest was <index> (<reason>)". Empty when there is no loss or the
    // gate is off.
    [[nodiscard]] std::string failure_cause() const;

    [[nodiscard]] const std::vector<LostFrameReasonCount>& lost_frame_reasons() const noexcept {
        return lost_reasons_;
    }
    [[nodiscard]] const std::vector<u32>& lost_frame_indices() const noexcept {
        return lost_indices_;
    }
    [[nodiscard]] const std::string& earliest_lost_frame() const noexcept {
        return earliest_lost_;
    }
    [[nodiscard]] const std::string& mux_status() const noexcept { return mux_status_; }

    // Deterministic gradient + moving bar. A test/placeholder source only: the
    // tool's real frames come from --render-cmd (GPU renderer) or the caller's
    // injected writer.
    [[nodiscard]] static std::vector<u8> make_placeholder_frame(u32 index, u32 width,
                                                                u32 height);

private:
    FrameWriter writer_;
    VideoExportConfig config_;
    VideoExportStats stats_;
    u32 requested_frames_ = 0;
    std::vector<u32> lost_indices_;
    std::vector<LostFrameReasonCount> lost_reasons_;
    std::string earliest_lost_;
    std::string mux_status_ = "ok";
};

} // namespace whale::cinematic
