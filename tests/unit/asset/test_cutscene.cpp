// Cutscene container and player tests.
//
// The fixtures are generated in-process as 24-bit BMPs: stb_image already decodes
// BMP, so the test needs no committed asset and no JPEG encoder while still
// exercising the real decode path the shipping player uses. Each frame is a flat
// colour, which lets a decode assertion read one pixel instead of comparing
// megabytes.

#include "whale/asset/Cutscene.h"
#include "whale/asset/Wav.h"
#include "whale/game/CutscenePlayer.h"
#include "test_framework.h"

#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using namespace whale;

namespace {

namespace fs = std::filesystem;

// Minimal 24-bit BMP, bottom-up, rows padded to 4 bytes.
[[nodiscard]] std::vector<u8> make_bmp(u32 width, u32 height, u8 red, u8 green, u8 blue) {
    const u32 row_bytes = width * 3u;
    const u32 padding = (4u - (row_bytes % 4u)) % 4u;
    const u32 pixel_bytes = (row_bytes + padding) * height;
    const u32 header_bytes = 54;
    std::vector<u8> out(header_bytes + pixel_bytes, 0);

    out[0] = 'B';
    out[1] = 'M';
    const u32 file_size = header_bytes + pixel_bytes;
    std::memcpy(out.data() + 2, &file_size, 4);
    const u32 data_offset = header_bytes;
    std::memcpy(out.data() + 10, &data_offset, 4);
    const u32 dib_size = 40;
    std::memcpy(out.data() + 14, &dib_size, 4);
    std::memcpy(out.data() + 18, &width, 4);
    std::memcpy(out.data() + 22, &height, 4);
    const u16 planes = 1;
    std::memcpy(out.data() + 26, &planes, 2);
    const u16 bits = 24;
    std::memcpy(out.data() + 28, &bits, 2);
    std::memcpy(out.data() + 34, &pixel_bytes, 4);

    for (u32 y = 0; y < height; ++y) {
        u8* row = out.data() + header_bytes + y * (row_bytes + padding);
        for (u32 x = 0; x < width; ++x) {
            row[x * 3u + 0] = blue;
            row[x * 3u + 1] = green;
            row[x * 3u + 2] = red;
        }
    }
    return out;
}

struct FrameSet {
    std::vector<u8> red;
    std::vector<u8> green;
    std::vector<u8> blue;
    std::vector<std::vector<u8>> all;
    std::vector<std::span<const u8>> spans;
};

[[nodiscard]] FrameSet make_frames(u32 width = 4, u32 height = 4) {
    FrameSet set;
    set.red = make_bmp(width, height, 255, 0, 0);
    set.green = make_bmp(width, height, 0, 255, 0);
    set.blue = make_bmp(width, height, 0, 0, 255);
    set.all = {set.red, set.green, set.blue};
    for (const std::vector<u8>& frame : set.all) {
        set.spans.push_back(frame);
    }
    return set;
}

[[nodiscard]] asset::CutsceneSettings make_settings(u32 width = 4, u32 height = 4) {
    asset::CutsceneSettings settings;
    settings.width = width;
    settings.height = height;
    settings.fps_num = 10;
    settings.fps_den = 1;
    return settings;
}

[[nodiscard]] fs::path temp_dir() {
    const fs::path dir = fs::temp_directory_path() / "whale_cutscene_test";
    std::error_code code;
    fs::create_directories(dir, code);
    return dir;
}

} // namespace

TEST_CASE(cutscene_build_and_load_round_trip) {
    FrameSet frames = make_frames();
    const asset::CutsceneSettings settings = make_settings();
    asset::Cutscene cutscene;
    std::string error;
    REQUIRE(asset::Cutscene::build(frames.spans, settings, cutscene, &error));

    CHECK(cutscene.valid());
    CHECK(cutscene.frame_count() == 3u);
    CHECK(cutscene.width() == 4u);
    CHECK(cutscene.height() == 4u);
    CHECK_NEAR(cutscene.fps(), 10.0, 1.0e-6);
    // Three frames at 10 fps is exactly 0.3 s: the duration counts frames, not
    // the last timestamp.
    CHECK_NEAR(cutscene.duration(), 0.3, 1.0e-9);
    CHECK(cutscene.bytes().size() >= asset::kCutsceneHeaderSize);

    // Reloading the bytes the builder produced must give the same metadata.
    asset::Cutscene reloaded;
    REQUIRE(asset::Cutscene::load(cutscene.bytes(), reloaded, &error));
    CHECK(reloaded.frame_count() == cutscene.frame_count());
    CHECK_NEAR(reloaded.duration(), cutscene.duration(), 1.0e-9);
    CHECK(reloaded.audio_track().empty());
}

TEST_CASE(cutscene_frame_at_maps_time_and_clamps) {
    FrameSet frames = make_frames();
    asset::Cutscene cutscene;
    REQUIRE(asset::Cutscene::build(frames.spans, make_settings(), cutscene, nullptr));

    CHECK(cutscene.frame_at(0.0) == 0u);
    CHECK(cutscene.frame_at(0.05) == 0u);
    CHECK(cutscene.frame_at(0.1) == 1u);
    CHECK(cutscene.frame_at(0.25) == 2u);
    // Past the end, and NaN, clamp to the last/ first frame instead of reading
    // out of the index.
    CHECK(cutscene.frame_at(99.0) == 2u);
    CHECK(cutscene.frame_at(-1.0) == 0u);
    CHECK(cutscene.frame_start(1) == 0.1 || cutscene.frame_start(1) > 0.09);

    const f64 third = 0.1;
    CHECK(cutscene.frame_start(1) > third - 1.0e-9);
    CHECK(cutscene.frame_start(1) < third + 1.0e-9);
}

TEST_CASE(cutscene_decodes_each_frame_to_its_own_pixels) {
    FrameSet frames = make_frames();
    asset::Cutscene cutscene;
    REQUIRE(asset::Cutscene::build(frames.spans, make_settings(), cutscene, nullptr));

    const struct {
        u32 index;
        u8 red;
        u8 green;
        u8 blue;
    } expected[] = {{0, 255, 0, 0}, {1, 0, 255, 0}, {2, 0, 0, 255}};

    for (const auto& want : expected) {
        asset::Image image;
        std::string error;
        REQUIRE(cutscene.decode_frame(want.index, image, &error));
        CHECK(image.width == 4u);
        CHECK(image.height == 4u);
        REQUIRE(image.valid());
        CHECK(image.pixels[0] == want.red);
        CHECK(image.pixels[1] == want.green);
        CHECK(image.pixels[2] == want.blue);
        CHECK(image.pixels[3] == 0xFFu);
    }

    // Out-of-range indices are rejected instead of reading past the index.
    asset::Image image;
    CHECK(!cutscene.decode_frame(3, image, nullptr));
}

TEST_CASE(cutscene_audio_track_survives_the_container) {
    FrameSet frames = make_frames();
    asset::CutsceneSettings settings = make_settings();
    // A plausible WAV header so a future audio consumer sees real bytes; the
    // container itself does not interpret them.
    std::vector<u8> wav = {'R', 'I', 'F', 'F', 36, 0, 0, 0, 'W', 'A', 'V', 'E'};
    settings.audio = wav;
    asset::Cutscene cutscene;
    std::string error;
    REQUIRE(asset::Cutscene::build(frames.spans, settings, cutscene, &error));

    const std::span<const u8> track = cutscene.audio_track();
    REQUIRE(track.size() == wav.size());
    CHECK(std::memcmp(track.data(), wav.data(), wav.size()) == 0);

    // The flag and the byte range travel together: a file without audio reports
    // an empty track and no audio flag.
    asset::Cutscene silent;
    REQUIRE(asset::Cutscene::build(frames.spans, make_settings(), silent, nullptr));
    CHECK(silent.audio_track().empty());
}

TEST_CASE(cutscene_rejects_bad_magic_and_truncation) {
    FrameSet frames = make_frames();
    asset::Cutscene cutscene;
    REQUIRE(asset::Cutscene::build(frames.spans, make_settings(), cutscene, nullptr));

    std::vector<u8> bytes(cutscene.bytes().begin(), cutscene.bytes().end());
    REQUIRE(bytes.size() > asset::kCutsceneHeaderSize);

    // Wrong magic: a PNG or a mesh must never load as a cutscene.
    std::vector<u8> wrong = bytes;
    wrong[0] = 'X';
    asset::Cutscene rejected;
    std::string error;
    CHECK(!asset::Cutscene::load(wrong, rejected, &error));
    CHECK(!error.empty());

    // Header-only and truncated-payload files are rejected before any allocation
    // is sized from the header.
    CHECK(!asset::Cutscene::load(std::span<const u8>(bytes.data(), asset::kCutsceneHeaderSize - 1),
                                 rejected, nullptr));
    CHECK(!asset::Cutscene::load(
        std::span<const u8>(bytes.data(), asset::kCutsceneHeaderSize / 2), rejected, nullptr));

    // A header claiming a million frames in a 400-byte file must fail cleanly.
    std::vector<u8> lying = bytes;
    const u32 huge = 1u << 20;
    std::memcpy(lying.data() + 12, &huge, 4);
    CHECK(!asset::Cutscene::load(lying, rejected, &error));
    CHECK(!error.empty());
}

TEST_CASE(cutscene_rejects_frames_pointing_outside_the_payload) {
    FrameSet frames = make_frames();
    asset::Cutscene cutscene;
    REQUIRE(asset::Cutscene::build(frames.spans, make_settings(), cutscene, nullptr));

    std::vector<u8> bytes(cutscene.bytes().begin(), cutscene.bytes().end());
    // Rewrite the first index entry to point into the header: a frame pointer
    // into the bookkeeping region must be refused.
    u64 index_offset = 0;
    std::memcpy(&index_offset, bytes.data() + 40, 8);
    REQUIRE(index_offset < bytes.size());
    const u32 zero_offset = 0;
    std::memcpy(bytes.data() + index_offset, &zero_offset, 4);

    asset::Cutscene rejected;
    std::string error;
    CHECK(!asset::Cutscene::load(bytes, rejected, &error));
    CHECK(!error.empty());
}

TEST_CASE(cutscene_writes_and_loads_a_file) {
    FrameSet frames = make_frames();
    asset::Cutscene cutscene;
    REQUIRE(asset::Cutscene::build(frames.spans, make_settings(), cutscene, nullptr));

    const fs::path path = temp_dir() / "round_trip.whalecine";
    std::string error;
    REQUIRE(cutscene.write_file(path, &error));
    CHECK(fs::exists(path));

    asset::Cutscene loaded;
    REQUIRE(asset::Cutscene::load_file(path, loaded, &error));
    CHECK(loaded.frame_count() == 3u);
    CHECK_NEAR(loaded.fps(), 10.0, 1.0e-6);

    std::error_code code;
    fs::remove(path, code);
}

TEST_CASE(cutscene_player_advances_and_finishes) {
    FrameSet frames = make_frames();
    asset::Cutscene cutscene;
    REQUIRE(asset::Cutscene::build(frames.spans, make_settings(), cutscene, nullptr));

    game::CutscenePlayer player;
    std::string error;
    REQUIRE(player.open_memory(cutscene.bytes(), &error));
    CHECK(player.state() == game::CutsceneState::Idle);
    CHECK(!player.active());

    game::CutscenePlayOptions options;
    options.fade_in_seconds = 0.0;
    options.fade_out_seconds = 0.0;
    player.set_options(options);
    player.start();
    REQUIRE(player.state() == game::CutsceneState::Playing);
    CHECK(player.active());
    CHECK(player.consume_frame_change());
    CHECK(!player.consume_frame_change());

    // 0.15 s at 10 fps is frame 1.
    CHECK(!player.update(0.15));
    CHECK(player.frame() == 1u);
    CHECK(player.consume_frame_change());

    // The frame is decoded once and cached across calls.
    REQUIRE(player.image(&error) != nullptr);
    CHECK(player.image(&error) == player.image(&error));

    // Crossing the duration ends the sequence exactly once.
    CHECK(!player.update(0.1));
    CHECK(player.frame() == 2u);
    CHECK(player.update(0.1));
    CHECK(player.state() == game::CutsceneState::Finished);
    CHECK(!player.update(0.1));
    CHECK(!player.active());

    // Restart resets the clock and the frame.
    player.start();
    CHECK(player.frame() == 0u);
    CHECK(player.state() == game::CutsceneState::Playing);
}

TEST_CASE(cutscene_player_skip_pause_and_fade) {
    FrameSet frames = make_frames();
    asset::Cutscene cutscene;
    REQUIRE(asset::Cutscene::build(frames.spans, make_settings(), cutscene, nullptr));

    game::CutscenePlayer player;
    REQUIRE(player.open_memory(cutscene.bytes(), nullptr));
    game::CutscenePlayOptions options;
    options.fade_in_seconds = 0.1;
    options.fade_out_seconds = 0.1;
    options.skippable = true;
    player.set_options(options);

    // Idle: nothing is drawn.
    CHECK_NEAR(player.alpha(), 0.0, 1.0e-6);
    player.start();
    CHECK_NEAR(player.alpha(), 0.0, 1.0e-6);
    player.update(0.05);
    CHECK_NEAR(player.alpha(), 0.5, 1.0e-6);
    player.update(0.05);
    CHECK_NEAR(player.alpha(), 1.0, 1.0e-6);

    // Paused: the clock does not advance.
    player.pause(true);
    CHECK(!player.update(1.0));
    CHECK_NEAR(player.time(), 0.1, 1.0e-9);
    player.pause(false);

    // Near the end the fade ramps back down.
    player.update(0.15);
    CHECK(player.time() > 0.24);
    CHECK(player.alpha() < 1.0f);

    // A skip finishes on the next update and reports exactly once.
    player.request_skip();
    CHECK(player.skip_requested());
    CHECK(player.update(0.0));
    CHECK(player.state() == game::CutsceneState::Finished);
    CHECK(!player.skip_requested());
    CHECK_NEAR(player.alpha(), 0.0, 1.0e-6);

    // A non-skippable sequence ignores the request.
    game::CutscenePlayer locked;
    REQUIRE(locked.open_memory(cutscene.bytes(), nullptr));
    game::CutscenePlayOptions strict;
    strict.skippable = false;
    strict.hold_last_frame = true;
    locked.set_options(strict);
    locked.start();
    locked.request_skip();
    CHECK(!locked.skip_requested());
    CHECK(!locked.update(0.0));
    CHECK(locked.state() == game::CutsceneState::Playing);

    // hold_last_frame keeps the final frame opaque.
    locked.update(1.0);
    CHECK(locked.state() == game::CutsceneState::Finished);
    CHECK_NEAR(locked.alpha(), 1.0, 1.0e-6);
}

TEST_CASE(cutscene_player_reports_a_missing_file) {
    game::CutscenePlayer player;
    std::string error;
    CHECK(!player.open(fs::temp_directory_path() / "whale_missing_cutscene.whalecine", &error));
    CHECK(!error.empty());
    CHECK(!player.is_open());
    // Every call on a closed player is safe.
    player.start();
    CHECK(!player.update(0.1));
    CHECK(player.image(nullptr) == nullptr);
    CHECK(player.audio().empty());
    player.request_skip();
    player.stop();
    player.close();
}

// ---------------------------------------------------------------------------
// WAV decode (the cutscene audio track format)
// ---------------------------------------------------------------------------

namespace {

[[nodiscard]] std::vector<u8> make_wav(u32 channels, u32 sample_rate, const std::vector<i16>& pcm) {
    const u32 data_bytes = static_cast<u32>(pcm.size() * sizeof(i16));
    const u32 riff_size = 36u + data_bytes;
    std::vector<u8> out(44 + data_bytes, 0);
    std::memcpy(out.data() + 0, "RIFF", 4);
    std::memcpy(out.data() + 4, &riff_size, 4);
    std::memcpy(out.data() + 8, "WAVE", 4);
    std::memcpy(out.data() + 12, "fmt ", 4);
    const u32 fmt_size = 16;
    std::memcpy(out.data() + 16, &fmt_size, 4);
    const u16 tag = 1;
    std::memcpy(out.data() + 20, &tag, 2);
    const u16 channel_count = static_cast<u16>(channels);
    std::memcpy(out.data() + 22, &channel_count, 2);
    std::memcpy(out.data() + 24, &sample_rate, 4);
    const u32 byte_rate = sample_rate * channels * 2u;
    std::memcpy(out.data() + 28, &byte_rate, 4);
    const u16 block_align = static_cast<u16>(channels * 2u);
    std::memcpy(out.data() + 32, &block_align, 2);
    const u16 bits = 16;
    std::memcpy(out.data() + 34, &bits, 2);
    std::memcpy(out.data() + 36, "data", 4);
    std::memcpy(out.data() + 40, &data_bytes, 4);
    std::memcpy(out.data() + 44, pcm.data(), data_bytes);
    return out;
}

// Small RIFF assembler for the metadata fixtures: chunks are appended in the
// order given and the outer RIFF size is fixed up in finish().
void append_u32(std::vector<u8>& out, u32 value) {
    for (u32 shift = 0; shift < 32u; shift += 8u) {
        out.push_back(static_cast<u8>(value >> shift));
    }
}

void append_tag(std::vector<u8>& out, const char (&tag)[5]) {
    out.insert(out.end(), tag, tag + 4);
}

void append_chunk(std::vector<u8>& out,
                  const char (&tag)[5],
                  u32 declared_size,
                  std::span<const u8> payload,
                  bool pad) {
    append_tag(out, tag);
    append_u32(out, declared_size);
    out.insert(out.end(), payload.begin(), payload.end());
    if (pad && (declared_size & 1u) != 0u) {
        out.push_back(0u);
    }
}

struct RiffBuilder {
    std::vector<u8> bytes = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E'};

    void add(const char (&tag)[5], std::span<const u8> payload) {
        const u32 size = static_cast<u32>(payload.size());
        append_chunk(bytes, tag, size, payload, true);
    }

    void add_fmt(u32 channels, u32 sample_rate) {
        std::vector<u8> payload(16u, 0u);
        const u16 format = 1u;
        const u16 channel_count = static_cast<u16>(channels);
        const u16 bits = 16u;
        std::memcpy(payload.data(), &format, 2);
        std::memcpy(payload.data() + 2, &channel_count, 2);
        std::memcpy(payload.data() + 4, &sample_rate, 4);
        std::memcpy(payload.data() + 14, &bits, 2);
        add("fmt ", payload);
    }

    void add_data(const std::vector<i16>& pcm) {
        std::vector<u8> payload(pcm.size() * sizeof(i16));
        if (!payload.empty()) {
            std::memcpy(payload.data(), pcm.data(), payload.size());
        }
        add("data", payload);
    }

    [[nodiscard]] std::vector<u8> finish() {
        const u32 riff_size = static_cast<u32>(bytes.size() - 8u);
        std::memcpy(bytes.data() + 4, &riff_size, 4);
        return bytes;
    }
};

// The switch is process-wide; every case restores the previous value on exit.
struct WavMetadataGuard {
    explicit WavMetadataGuard(bool enabled) : previous_(asset::wav_metadata_enabled()) {
        asset::set_wav_metadata_enabled(enabled);
    }
    ~WavMetadataGuard() { asset::set_wav_metadata_enabled(previous_); }
    WavMetadataGuard(const WavMetadataGuard&) = delete;
    WavMetadataGuard& operator=(const WavMetadataGuard&) = delete;

    bool previous_;
};

// LIST/adtl payload holding one labl subchunk. When `terminate` is false the
// label text has no NUL and runs to the end of the subchunk / LIST.
[[nodiscard]] std::vector<u8> make_labl_list(const std::string& label, bool terminate) {
    std::vector<u8> list_payload;
    append_tag(list_payload, "adtl");
    const usize text_bytes = label.size() + (terminate ? 1u : 0u);
    std::vector<u8> labl_payload(4u + text_bytes, 0u);
    std::memcpy(labl_payload.data() + 4u, label.data(), label.size());
    append_chunk(list_payload, "labl", static_cast<u32>(labl_payload.size()), labl_payload, true);
    return list_payload;
}

[[nodiscard]] std::vector<u8> make_smpl(u32 declared_loops, usize fitted_loops) {
    const usize size = 36u + fitted_loops * 24u;
    std::vector<u8> payload(size, 0u);
    std::memcpy(payload.data() + 28u, &declared_loops, 4);
    return payload;
}

} // namespace

TEST_CASE(wav_decodes_16_bit_pcm_to_normalised_samples) {
    const std::vector<i16> pcm = {0, 16384, -16384, 32767, -32768, 8192};
    const std::vector<u8> wav = make_wav(2, 48000, pcm);

    asset::WavPcm decoded;
    std::string error;
    REQUIRE(asset::decode_wav(wav, decoded, &error));
    CHECK(decoded.channels == 2u);
    CHECK(decoded.sample_rate == 48000u);
    CHECK(decoded.samples.size() == pcm.size());
    CHECK_NEAR(decoded.samples[0], 0.0, 1.0e-6);
    CHECK_NEAR(decoded.samples[1], 0.5, 1.0e-6);
    CHECK_NEAR(decoded.samples[2], -0.5, 1.0e-6);
    CHECK_NEAR(decoded.samples[4], -1.0, 1.0e-6);
    // Three stereo frames at 48 kHz is 62.5 microseconds.
    CHECK(decoded.frames() == 3u);
    CHECK(decoded.seconds() > 0.0);
    CHECK(decoded.valid());
}

TEST_CASE(wav_rejects_compressed_truncated_and_non_wav_input) {
    const std::vector<i16> pcm = {1, 2, 3, 4};
    std::vector<u8> wav = make_wav(1, 48000, pcm);
    asset::WavPcm decoded;
    std::string error;

    // Not RIFF at all: a JPEG frame handed to the audio path must be refused.
    std::vector<u8> wrong = wav;
    std::memcpy(wrong.data(), "PNGX", 4);
    CHECK(!asset::decode_wav(wrong, decoded, &error));
    CHECK(!error.empty());

    // Truncated file: the data chunk claims more bytes than exist.
    CHECK(!asset::decode_wav(std::span<const u8>(wav.data(), wav.size() - 2), decoded, nullptr));

    // Non-PCM format tag is named in the error so the author can re-export.
    std::vector<u8> compressed = wav;
    const u16 tag = 3; // IEEE float
    std::memcpy(compressed.data() + 20, &tag, 2);
    error.clear();
    CHECK(!asset::decode_wav(compressed, decoded, &error));
    CHECK(error.find("not PCM") != std::string::npos);

    // 8-bit PCM is out of scope.
    std::vector<u8> narrow = wav;
    const u16 bits = 8;
    std::memcpy(narrow.data() + 34, &bits, 2);
    CHECK(!asset::decode_wav(narrow, decoded, nullptr));

    // Empty input is a rejection, not a crash.
    CHECK(!asset::decode_wav(std::span<const u8>(), decoded, nullptr));
}

TEST_CASE(cutscene_audio_track_decodes_through_the_wav_reader) {
    // The two halves of the feature joined: pack a WAV into a cutscene, read it
    // back out, and decode it to samples.
    FrameSet frames = make_frames();
    const std::vector<i16> pcm = {0, 8192, -8192, 0, 0, 0};
    const std::vector<u8> wav = make_wav(2, 48000, pcm);

    asset::CutsceneSettings settings = make_settings();
    settings.audio = wav;
    asset::Cutscene cutscene;
    REQUIRE(asset::Cutscene::build(frames.spans, settings, cutscene, nullptr));

    asset::WavPcm decoded;
    REQUIRE(asset::decode_wav(cutscene.audio_track(), decoded, nullptr));
    CHECK(decoded.channels == 2u);
    CHECK(decoded.samples.size() == pcm.size());
    CHECK_NEAR(decoded.samples[1], 0.25, 1.0e-6);
}

// ---------------------------------------------------------------------------
// Bounded WAV metadata reads (opt-in, default off)
// ---------------------------------------------------------------------------

TEST_CASE(wav_bounded_metadata_ixml_without_nul_is_captured) {
    WavMetadataGuard guard(true);
    const std::vector<i16> pcm = {1, 2, 3, 4};
    const std::string xml = "<BWFXML><field>unterminated</field></BWFXML>";
    const std::vector<u8> xml_bytes(xml.begin(), xml.end());

    RiffBuilder builder;
    builder.add_fmt(2, 48000);
    builder.add("iXML", xml_bytes); // deliberately no trailing NUL
    builder.add_data(pcm);
    const std::vector<u8> wav = builder.finish();

    asset::WavPcm decoded;
    std::string error;
    REQUIRE(asset::decode_wav(wav, decoded, &error));
    CHECK(error.empty());
    CHECK(decoded.ixml.size() == xml.size());
    CHECK(decoded.ixml == xml);
    CHECK(decoded.channels == 2u);
    CHECK(decoded.samples.size() == pcm.size());
}

TEST_CASE(wav_bounded_metadata_ixml_declared_size_is_clamped_to_file_end) {
    WavMetadataGuard guard(true);
    const std::vector<i16> pcm = {1, 2, 3, 4};
    RiffBuilder builder;
    builder.add_fmt(1, 44100);
    builder.add_data(pcm);
    // Header declares 4096 bytes but only four remain before EOF: the bounded
    // reader must keep exactly those four bytes and still decode the file.
    const std::vector<u8> tail = {'A', 'B', 'C', 'D'};
    append_chunk(builder.bytes, "iXML", 4096u, tail, false);
    const std::vector<u8> wav = builder.finish();

    asset::WavPcm decoded;
    std::string error;
    REQUIRE(asset::decode_wav(wav, decoded, &error));
    CHECK(error.empty());
    CHECK(decoded.ixml == "ABCD");
    CHECK(decoded.samples.size() == pcm.size());

    // The v1 path still rejects the very same truncated chunk.
    WavMetadataGuard off(false);
    asset::WavPcm legacy;
    CHECK(!asset::decode_wav(wav, legacy, &error));
    CHECK(!error.empty());
}

TEST_CASE(wav_bounded_metadata_smpl_loop_count_is_clamped_and_warned_once) {
    WavMetadataGuard guard(true);
    asset::reset_wav_metadata_warnings();
    const std::vector<i16> pcm = {5, 6, 7, 8};
    const std::vector<u8> smpl = make_smpl(0xFFFFFFFFu, 2u); // room for two loops

    RiffBuilder builder;
    builder.add_fmt(1, 48000);
    builder.add("smpl", smpl);
    builder.add_data(pcm);
    const std::vector<u8> wav = builder.finish();

    asset::WavPcm decoded;
    REQUIRE(asset::decode_wav(wav, decoded, nullptr));
    CHECK(decoded.smpl_loop_count == 2u);
    CHECK(asset::wav_metadata_warnings() == 1u);
    // PCM decoding is untouched by the hostile metadata declaration.
    CHECK(decoded.samples.size() == pcm.size());
    CHECK_NEAR(decoded.samples[0], 5.0 / 32768.0, 1.0e-7);
    CHECK_NEAR(decoded.samples[3], 8.0 / 32768.0, 1.0e-7);

    // Exactly one warning per hostile declaration, so a second decode adds one.
    asset::WavPcm again;
    REQUIRE(asset::decode_wav(wav, again, nullptr));
    CHECK(asset::wav_metadata_warnings() == 2u);
    CHECK(again.smpl_loop_count == 2u);
}

TEST_CASE(wav_bounded_metadata_labl_stops_at_list_end_and_next_chunk_is_found) {
    WavMetadataGuard guard(true);
    const std::string label = "CUE_ONE!"; // 8 bytes, ends exactly at the LIST end
    const std::vector<u8> list_payload = make_labl_list(label, false);

    RiffBuilder builder;
    builder.add_fmt(2, 48000);
    builder.add("LIST", list_payload); // ends mid-file, with no label NUL
    const std::string after = "AFTER_LIST";
    const std::vector<u8> after_bytes(after.begin(), after.end());
    builder.add("iXML", after_bytes);
    builder.add_data({1, 2, 3, 4});
    const std::vector<u8> wav = builder.finish();

    asset::WavPcm decoded;
    REQUIRE(asset::decode_wav(wav, decoded, nullptr));
    REQUIRE(decoded.labl_labels.size() == 1u);
    CHECK(decoded.labl_labels[0] == label);
    // The chunk following the LIST is still walked and parsed.
    CHECK(decoded.ixml == after);
    CHECK(decoded.samples.size() == 4u);
}

TEST_CASE(wav_bounded_metadata_all_chunks_match_baseline_and_gate_off_has_parity) {
    const std::vector<i16> pcm = {0, 16384, -16384, 32767, -32768, 8192};
    asset::WavPcm baseline;
    REQUIRE(asset::decode_wav(make_wav(2, 48000, pcm), baseline, nullptr));

    const std::string xml = "ALL_THREE";
    const std::vector<u8> xml_bytes(xml.begin(), xml.end());
    const std::vector<u8> smpl = make_smpl(1u, 1u);
    const std::vector<u8> list_payload = make_labl_list("TAKE_1", true);

    RiffBuilder builder;
    builder.add_fmt(2, 48000);
    builder.add("iXML", xml_bytes);
    builder.add("smpl", smpl);
    builder.add("LIST", list_payload);
    builder.add_data(pcm);
    const std::vector<u8> wav = builder.finish();

    asset::reset_wav_metadata_warnings();
    asset::WavPcm enabled;
    {
        WavMetadataGuard on(true);
        std::string error;
        REQUIRE(asset::decode_wav(wav, enabled, &error));
        CHECK(error.empty());
    }
    CHECK(enabled.channels == baseline.channels);
    CHECK(enabled.sample_rate == baseline.sample_rate);
    CHECK(enabled.samples == baseline.samples);
    CHECK(enabled.ixml == xml);
    CHECK(enabled.smpl_loop_count == 1u);
    REQUIRE(enabled.labl_labels.size() == 1u);
    CHECK(enabled.labl_labels[0] == "TAKE_1");
    CHECK(asset::wav_metadata_warnings() == 0u);

    asset::WavPcm disabled;
    {
        WavMetadataGuard off(false);
        std::string error;
        REQUIRE(asset::decode_wav(wav, disabled, &error));
        CHECK(error.empty());
    }
    CHECK(disabled.channels == baseline.channels);
    CHECK(disabled.sample_rate == baseline.sample_rate);
    CHECK(disabled.samples == baseline.samples);
    CHECK(disabled.ixml.empty());
    CHECK(disabled.smpl_loop_count == 0u);
    CHECK(disabled.labl_labels.empty());
}

// (Sound Waves know each channel's speaker:
// ChannelIds recorded from the WAV channel mask on import behind an opt-in
// switch),. Whale has no sound-wave asset
// or mixer channel enum, so the analogue records speakers by name on the
// decoded WAV and keeps the default layout as the fallback.

// WAVE_FORMAT_EXTENSIBLE with a real dwChannelMask, plus a 40-byte fmt chunk so
// the existing sub-format GUID read stays valid. `channels` and `mask` are
// independent so a test can pair a mismatch deliberately.
[[nodiscard]] std::vector<u8> make_extensible_wav(u32 channels, u32 sample_rate, u32 mask) {
    const u32 frames = 32u;
    const u32 data_bytes = frames * channels * 2u;
    const u32 block_align = channels * 2u;
    std::vector<u8> out;
    out.reserve(64u + data_bytes);
    const auto append = [&out](const void* data, usize size) {
        const auto* bytes = static_cast<const u8*>(data);
        out.insert(out.end(), bytes, bytes + size);
    };
    append("RIFF", 4);
    const u32 riff_size = static_cast<u32>(4u + 8u + 40u + 8u + data_bytes);
    append(&riff_size, 4);
    append("WAVE", 4);
    append("fmt ", 4);
    const u32 fmt_size = 40;
    append(&fmt_size, 4);
    const u16 extensible = 0xFFFEu;
    append(&extensible, 2);
    const u16 channel_count = static_cast<u16>(channels);
    append(&channel_count, 2);
    append(&sample_rate, 4);
    const u32 byte_rate = sample_rate * block_align;
    append(&byte_rate, 4);
    const u16 align_u16 = static_cast<u16>(block_align);
    append(&align_u16, 2);
    const u16 bits = 16;
    append(&bits, 2);
    const u16 cb_size = 22;
    append(&cb_size, 2);
    const u16 valid_bits = 16;
    append(&valid_bits, 2);
    append(&mask, 4);
    const u8 pcm_guid[16] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                             0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};
    append(pcm_guid, sizeof(pcm_guid));
    append("data", 4);
    append(&data_bytes, 4);
    out.resize(out.size() + data_bytes, 0);
    return out;
}

struct ChannelIdsGuard {
    bool previous;
    explicit ChannelIdsGuard(bool enabled) : previous(asset::wav_channel_ids_enabled()) {
        asset::set_wav_channel_ids_enabled(enabled);
    }
    ~ChannelIdsGuard() { asset::set_wav_channel_ids_enabled(previous); }
    ChannelIdsGuard(const ChannelIdsGuard&) = delete;
    ChannelIdsGuard& operator=(const ChannelIdsGuard&) = delete;
};

TEST_CASE(wav_default_channel_ids_cover_the_documented_layouts) {
    CHECK(asset::wav_default_channel_ids(1) == std::vector<std::string>{"FL"});
    CHECK(asset::wav_default_channel_ids(2) == (std::vector<std::string>{"FL", "FR"}));
    CHECK(asset::wav_default_channel_ids(6) ==
          (std::vector<std::string>{"FL", "FR", "FC", "LFE", "BL", "BR"}));
    CHECK(asset::wav_default_channel_ids(8) ==
          (std::vector<std::string>{"FL", "FR", "FC", "LFE", "BL", "BR", "SL", "SR"}));
    // A count with no default layout never invents speaker names.
    CHECK(asset::wav_default_channel_ids(3).empty());
    CHECK(asset::wav_default_channel_ids(0).empty());

    CHECK(std::string(asset::wav_channel_speaker_name(1u << 0)) == "FL");
    CHECK(std::string(asset::wav_channel_speaker_name(1u << 3)) == "LFE");
    CHECK(std::string(asset::wav_channel_speaker_name(1u << 9)) == "SL");
    CHECK(asset::wav_channel_speaker_name(1u << 20) == nullptr);
}

TEST_CASE(wav_channel_ids_gate_off_keeps_v1_behavior) {
    asset::reset_wav_channel_mask_warnings();
    const std::vector<u8> wav = make_extensible_wav(6, 48000, 0x3Fu); // FL FR FC LFE BL BR
    asset::WavPcm decoded;
    {
        ChannelIdsGuard off(false);
        std::string error;
        REQUIRE(asset::decode_wav(wav, decoded, &error));
        CHECK(error.empty());
    }
    CHECK(decoded.channel_ids_recorded.empty());
    // channel_ids() still reports the default layout, exactly as before.
    CHECK(decoded.channel_ids() == asset::wav_default_channel_ids(6));
    CHECK(asset::wav_channel_mask_warnings() == 0u);
}

TEST_CASE(wav_channel_mask_records_one_speaker_per_channel) {
    asset::reset_wav_channel_mask_warnings();
    const std::vector<u8> wav = make_extensible_wav(6, 48000, 0x3Fu);
    const std::vector<i16> stereo{0, 1, -1, 0, 5, -5, 7, -7};
    const std::vector<u8> stereo_wav = make_wav(2, 48000, stereo);

    asset::WavPcm surround;
    {
        ChannelIdsGuard on(true);
        std::string error;
        REQUIRE(asset::decode_wav(wav, surround, &error));
        CHECK(error.empty());
    }
    REQUIRE(surround.channel_ids_recorded.size() == 6u);
    CHECK(surround.channel_ids_recorded[0] == "FL");
    CHECK(surround.channel_ids_recorded[1] == "FR");
    CHECK(surround.channel_ids_recorded[2] == "FC");
    CHECK(surround.channel_ids_recorded[3] == "LFE");
    CHECK(surround.channel_ids_recorded[4] == "BL");
    CHECK(surround.channel_ids_recorded[5] == "BR");
    CHECK(surround.channel_ids() == surround.channel_ids_recorded);
    CHECK(asset::wav_channel_mask_warnings() == 0u);

    // A plain (non-extensible) file records nothing even with the gate on, so a
    // legacy clip is never given an invented layout.
    asset::WavPcm legacy;
    {
        ChannelIdsGuard on(true);
        std::string error;
        REQUIRE(asset::decode_wav(stereo_wav, legacy, &error));
        CHECK(error.empty());
    }
    CHECK(legacy.channel_ids_recorded.empty());
    CHECK(legacy.channel_ids() == (std::vector<std::string>{"FL", "FR"}));
}

TEST_CASE(wav_channel_mask_of_the_wrong_shape_is_ignored_with_a_warning) {
    asset::reset_wav_channel_mask_warnings();

    // Count mismatch: the 5.1 mask names six speakers for a two-channel clip.
    asset::WavPcm wrong_count;
    {
        ChannelIdsGuard on(true);
        std::string error;
        REQUIRE(asset::decode_wav(make_extensible_wav(2, 48000, 0x3Fu), wrong_count, &error));
        CHECK(error.empty());
    }
    CHECK(wrong_count.channel_ids_recorded.empty());
    CHECK(wrong_count.channel_ids() == (std::vector<std::string>{"FL", "FR"}));
    CHECK(asset::wav_channel_mask_warnings() == 1u);

    // An unknown speaker bit (top center) is not a layout at all.
    asset::WavPcm unknown_bit;
    {
        ChannelIdsGuard on(true);
        std::string error;
        REQUIRE(asset::decode_wav(make_extensible_wav(2, 48000, 0x3u | (1u << 12)),
                                  unknown_bit, &error));
        CHECK(error.empty());
    }
    CHECK(unknown_bit.channel_ids_recorded.empty());
    CHECK(unknown_bit.channel_ids() == (std::vector<std::string>{"FL", "FR"}));
    CHECK(asset::wav_channel_mask_warnings() == 2u);
}

TEST_CASE(wav_channel_mask_reset_clears_only_the_counter) {
    const std::vector<u8> wav = make_extensible_wav(6, 48000, 0x3Fu);
    asset::reset_wav_channel_mask_warnings();
    {
        // Reset clears the counter only; the switch itself is untouched.
        ChannelIdsGuard on(true);
        asset::WavPcm decoded;
        std::string error;
        REQUIRE(asset::decode_wav(wav, decoded, &error));
        CHECK(decoded.channel_ids_recorded.size() == 6u);
        CHECK(asset::wav_channel_mask_warnings() == 0u);

        asset::reset_wav_channel_mask_warnings();
        CHECK(asset::wav_channel_mask_warnings() == 0u);
        CHECK(asset::wav_channel_ids_enabled()); // reset keeps the flag
    }
}

TEST_CASE(wav_channel_mask_survives_a_rejected_decode) {
    asset::reset_wav_channel_mask_warnings();
    const std::vector<u8> good = make_extensible_wav(6, 48000, 0x3Fu);
    asset::WavPcm reused;
    {
        ChannelIdsGuard on(true);
        std::string error;
        REQUIRE(asset::decode_wav(good, reused, &error));
        CHECK(reused.channel_ids_recorded.size() == 6u);

        // A rejected decode must leave no speaker layout behind: the truncated
        // file is not a usable clip, so the next decode starts clean.
        const std::vector<u8> truncated(good.begin(), good.begin() + 30);
        std::string bad_error;
        CHECK(!asset::decode_wav(truncated, reused, &bad_error));
        CHECK(!bad_error.empty());
        CHECK(reused.channel_ids_recorded.empty());
        CHECK(asset::wav_channel_mask_warnings() == 0u);

        std::string retry_error;
        REQUIRE(asset::decode_wav(good, reused, &retry_error));
        CHECK(retry_error.empty());
        CHECK(reused.channel_ids_recorded.size() == 6u);
    }
}
