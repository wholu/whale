#include "whale/cinematic/VideoExporter.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string_view>
#include <utility>

namespace whale::cinematic {

namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

std::string quoted(const fs::path& path) {
    return '"' + path.string() + '"';
}

std::string frame_number(u64 absolute) {
    std::string text = std::to_string(absolute);
    if (text.size() < 5u) {
        text.insert(0, 5u - text.size(), '0');
    }
    return text;
}

void append_json_string(std::string& out, std::string_view value) {
    out.push_back('"');
    char buffer[8] = {};
    for (const unsigned char byte : value) {
        switch (byte) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (byte < 0x20) {
                std::snprintf(buffer, sizeof buffer, "\\u%04x", static_cast<unsigned>(byte));
                out += buffer;
            } else {
                out.push_back(static_cast<char>(byte));
            }
            break;
        }
    }
    out.push_back('"');
}

void append_json_number(std::string& out, f64 value) {
    char buffer[64] = {};
    std::snprintf(buffer, sizeof buffer, "%.6f", value);
    out += buffer;
}

void tally_reason(std::vector<LostFrameReasonCount>& reasons, std::string_view reason) {
    for (LostFrameReasonCount& entry : reasons) {
        if (entry.reason == reason) {
            ++entry.count;
            return;
        }
    }
    reasons.push_back(LostFrameReasonCount{std::string(reason), 1u});
}

std::string lost_reasons_json(const std::vector<LostFrameReasonCount>& reasons) {
    std::string out = "{";
    for (usize index = 0; index < reasons.size(); ++index) {
        if (index != 0) {
            out += ',';
        }
        append_json_string(out, reasons[index].reason);
        out += ':';
        out += std::to_string(reasons[index].count);
    }
    out.push_back('}');
    return out;
}

std::string lost_indices_json(const std::vector<u32>& indices) {
    std::string out = "[";
    for (usize index = 0; index < indices.size(); ++index) {
        if (index != 0) {
            out += ',';
        }
        out += std::to_string(indices[index]);
    }
    out.push_back(']');
    return out;
}

void append_camera(std::string& out, const std::optional<SequenceCameraPose>& camera) {
    if (!camera.has_value()) {
        out += "null";
        return;
    }
    out += "{\"x\":";
    append_json_number(out, camera->position.x);
    out += ",\"y\":";
    append_json_number(out, camera->position.y);
    out += ",\"z\":";
    append_json_number(out, camera->position.z);
    out += ",\"yaw\":";
    append_json_number(out, camera->yaw);
    out += ",\"pitch\":";
    append_json_number(out, camera->pitch);
    out.push_back('}');
}

} // namespace

bool VideoExporter::begin(const VideoExportConfig& config, std::string* error) {
    if (config.output_dir.empty()) {
        set_error(error, "output_dir is empty");
        return false;
    }
    if (config.width == 0 || config.height == 0) {
        set_error(error, "width and height must be greater than zero");
        return false;
    }
    if (config.fps == 0) {
        set_error(error, "fps must be greater than zero");
        return false;
    }

    std::error_code code;
    fs::create_directories(config.output_dir, code);
    if (code) {
        set_error(error, "cannot create output directory '" + config.output_dir.string() +
                             "': " + code.message());
        return false;
    }

    config_ = config;
    stats_ = VideoExportStats{};
    requested_frames_ = 0;
    lost_indices_.clear();
    lost_reasons_.clear();
    earliest_lost_.clear();
    mux_status_ = "ok";
    return true;
}

fs::path VideoExporter::frame_path(u32 index) const {
    const u64 absolute = static_cast<u64>(config_.start_frame) + static_cast<u64>(index);
    return config_.output_dir / ("frame_" + frame_number(absolute) + ".png");
}

void VideoExporter::note_lost_frame(u32 index, std::string_view reason, std::string_view detail) {
    if (!config_.diagnose_losses) {
        return;
    }
    (void)detail; // reserved for a host log sink; the ledger itself stays deterministic
    lost_indices_.push_back(index);
    tally_reason(lost_reasons_, reason);
    ++stats_.lost_frames;
    if (earliest_lost_.empty()) {
        earliest_lost_ = std::to_string(index) + " (" + std::string(reason) + ")";
    }
}

std::string VideoExporter::failure_cause() const {
    if (!config_.diagnose_losses || lost_indices_.empty()) {
        return {};
    }
    const u64 planned = requested_frames_ != 0
                            ? static_cast<u64>(requested_frames_)
                            : stats_.frames_written + stats_.lost_frames;
    std::string text = std::to_string(stats_.lost_frames) + " of " + std::to_string(planned) +
                       " requested frames were lost (";
    for (usize index = 0; index < lost_reasons_.size(); ++index) {
        if (index != 0) {
            text += ", ";
        }
        text += lost_reasons_[index].reason + "=" + std::to_string(lost_reasons_[index].count);
    }
    text += "); the earliest was " + earliest_lost_;
    return text;
}

bool VideoExporter::write_frame(u32 index, std::span<const u8> rgba, std::string* error) {
    if (!writer_) {
        note_lost_frame(index, "no_frame_writer");
        set_error(error, "no frame writer was supplied to VideoExporter");
        return false;
    }
    const u64 expected = static_cast<u64>(config_.width) * static_cast<u64>(config_.height) * 4u;
    if (static_cast<u64>(rgba.size()) != expected) {
        note_lost_frame(index, "frame_size_mismatch");
        set_error(error, "frame " + std::to_string(index) + " has " +
                             std::to_string(rgba.size()) + " bytes, expected " +
                             std::to_string(expected));
        return false;
    }

    const fs::path path = frame_path(index);
    if (!writer_(path, config_.width, config_.height, rgba, error)) {
        note_lost_frame(index, "frame_writer_failed");
        if (error != nullptr && error->empty()) {
            set_error(error, "frame writer failed for '" + path.string() + "'");
        }
        return false;
    }

    ++stats_.frames_written;
    stats_.bytes_written += static_cast<u64>(rgba.size());
    return true;
}

bool VideoExporter::write_manifest(const std::vector<CinematicFrame>& frames,
                                   std::string* error) {
    std::string json;
    json += "{\n";
    json += "  \"format\": \"whale-video-manifest\",\n";
    json += "  \"fps\": " + std::to_string(config_.fps) + ",\n";
    json += "  \"width\": " + std::to_string(config_.width) + ",\n";
    json += "  \"height\": " + std::to_string(config_.height) + ",\n";
    // Gate-off publishes the planned count, byte-identical to v1. Under the
    // diagnostic gate the honest count is what actually reached disk.
    const u64 reported_frames =
        config_.diagnose_losses ? stats_.frames_written : static_cast<u64>(frames.size());
    json += "  \"frame_count\": " + std::to_string(reported_frames) + ",\n";
    json += "  \"audio\": ";
    append_json_string(json, config_.audio.string());
    json += ",\n";
    if (config_.diagnose_losses) {
        mux_status_ = !config_.mp4.empty() && !lost_indices_.empty() ? "partial" : "ok";
        json += "  \"planned_frames\": " + std::to_string(requested_frames_) + ",\n";
        json += "  \"missing_frames\": " + lost_indices_json(lost_indices_) + ",\n";
        json += "  \"missing_frame_reasons\": " + lost_reasons_json(lost_reasons_) + ",\n";
        json += "  \"failure_cause\": ";
        append_json_string(json, failure_cause());
        json += ",\n";
        json += "  \"mp4_status\": ";
        append_json_string(json, mux_status_);
        json += ",\n";
    }
    json += "  \"frames\": [\n";

    for (usize index = 0; index < frames.size(); ++index) {
        const CinematicFrame& frame = frames[index];
        for (const SequenceFiredEvent& event : frame.events) {
            if (event.name == "set_visibility") {
                ++stats_.visibility_events;
            }
        }
        stats_.audio_cues += frame.audio.size();

        json += "    {\"index\":" + std::to_string(frame.index);
        json += ",\"tick\":" + std::to_string(frame.tick);
        json += ",\"time\":";
        append_json_number(json, frame.time_seconds);
        json += ",\"camera\":";
        append_camera(json, frame.camera);

        json += ",\"events\":[";
        for (usize event_index = 0; event_index < frame.events.size(); ++event_index) {
            if (event_index != 0) {
                json += ',';
            }
            const SequenceFiredEvent& event = frame.events[event_index];
            json += "{\"tick\":" + std::to_string(event.tick);
            json += ",\"name\":";
            append_json_string(json, event.name);
            json += ",\"payload\":";
            append_json_string(json, event.payload);
            json.push_back('}');
        }
        json += "],\"audio_cues\":[";
        for (usize cue_index = 0; cue_index < frame.audio.size(); ++cue_index) {
            if (cue_index != 0) {
                json += ',';
            }
            const SequenceAudioCommand& cue = frame.audio[cue_index];
            json += "{\"kind\":" + std::to_string(static_cast<int>(cue.kind));
            json += ",\"asset\":";
            append_json_string(json, cue.asset);
            json += ",\"volume\":";
            append_json_number(json, cue.volume);
            json += ",\"pitch\":";
            append_json_number(json, cue.pitch);
            json.push_back('}');
        }
        json += "]}";
        if (index + 1u != frames.size()) {
            json += ',';
        }
        json += '\n';
    }

    json += "  ]\n}\n";

    const fs::path path = config_.output_dir / "manifest.json";
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        set_error(error, "cannot open manifest '" + path.string() + "' for writing");
        return false;
    }
    stream.write(json.data(), static_cast<std::streamsize>(json.size()));
    if (!stream) {
        set_error(error, "cannot write manifest '" + path.string() + "'");
        return false;
    }

    stats_.manifest_written = true;
    return true;
}

std::string VideoExporter::ffmpeg_command() const {
    std::string command = quoted(config_.ffmpeg);
    command += " -y -framerate " + std::to_string(config_.fps);
    command += " -start_number " + std::to_string(config_.start_frame);
    command += " -i " + quoted(config_.output_dir / "frame_%05d.png");
    const bool has_audio = !config_.audio.empty();
    if (has_audio) {
        command += " -i " + quoted(config_.audio);
    }
    command += " -c:v libx264 -pix_fmt yuv420p";
    if (has_audio) {
        command += " -c:a aac -shortest";
    }
    command += " " + quoted(config_.mp4);
    return command;
}

bool VideoExporter::mux(std::string* error) {
    if (config_.mp4.empty()) {
        set_error(error, "mp4 output path is empty; nothing to mux");
        return false;
    }
    if (config_.ffmpeg.empty()) {
        set_error(error, "ffmpeg path is empty; cannot mux");
        return false;
    }

    const std::string command = ffmpeg_command();
    const int status = std::system(command.c_str());
    if (status != 0) {
        set_error(error, "ffmpeg exited with status " + std::to_string(status) +
                             " while running: " + command);
        return false;
    }
    if (config_.diagnose_losses) {
        // A file still exists, but gaps mean it cannot be reported as a clean
        // mux. The manifest has already published `partial` and the reasons.
        mux_status_ = !config_.mp4.empty() && !lost_indices_.empty() ? "partial" : "ok";
        if (mux_status_ == "partial") {
            ++stats_.partial_muxes;
        }
    }
    return true;
}

std::vector<u8> VideoExporter::make_placeholder_frame(u32 index, u32 width, u32 height) {
    const usize pixels = static_cast<usize>(width) * static_cast<usize>(height) * 4u;
    std::vector<u8> rgba(pixels, 0);

    const u32 width_extent = width > 1u ? width - 1u : 1u;
    const u32 height_extent = height > 1u ? height - 1u : 1u;
    const u32 bar_width = std::max<u32>(width / 10u, 1u);
    const u32 bar_x = static_cast<u32>((static_cast<u64>(index) * 17u) % std::max<u64>(width, 1u));

    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const usize offset = (static_cast<usize>(y) * width + x) * 4u;
            u32 red = (static_cast<u64>(x) * 255u) / width_extent;
            u32 green = (static_cast<u64>(y) * 255u) / height_extent;
            u32 blue = static_cast<u32>(static_cast<u64>(index) * 37u) & 0xFFu;
            red = static_cast<u32>((static_cast<u64>(red) + static_cast<u64>(index) * 13u) & 0xFFu);
            green = static_cast<u32>((static_cast<u64>(green) + static_cast<u64>(index) * 29u) &
                                     0xFFu);
            if (x >= bar_x && x < bar_x + bar_width) {
                red = 255u;
                green = 255u;
                blue = 255u;
            }
            rgba[offset + 0u] = static_cast<u8>(red);
            rgba[offset + 1u] = static_cast<u8>(green);
            rgba[offset + 2u] = static_cast<u8>(blue);
            rgba[offset + 3u] = 255u;
        }
    }
    return rgba;
}

} // namespace whale::cinematic
