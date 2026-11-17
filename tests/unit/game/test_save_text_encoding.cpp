// Save-slot text encoding: UTF-8 stays byte-identical, UTF-16 survives atomic
// replacement, and BOMs never leak into the JSON parser.
//
// (localization UTF-8 default,

// for JSON save slots.

#include "test_framework.h"
#include "whale/game/ReplayTape.h"
#include "whale/game/SaveGame.h"
#include "whale/game/SaveIo.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::game;

namespace {

// Local copies of the fixtures from test_save_migration.cpp: this file builds
// as its own translation unit and must not depend on that test's symbols.
class TempDirectory {
public:
    TempDirectory() {
        path_ = std::filesystem::temp_directory_path() /
                ("whale-save-encoding-" +
                 std::to_string(static_cast<unsigned long long>(std::hash<std::string>{}(
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())))));
        std::filesystem::create_directories(path_);
    }
    ~TempDirectory() {
        std::error_code code;
        std::filesystem::remove_all(path_, code);
    }
    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

void write_bytes(const std::filesystem::path& path, std::string_view bytes) {
    std::error_code code;
    if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path(), code);
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

[[nodiscard]] std::string read_bytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

[[nodiscard]] SaveGame sample_state(u64 tick_count, std::string checkpoint) {
    SaveGame state;
    state.tick_count = tick_count;
    state.play_time_seconds = static_cast<f64>(tick_count) / 60.0;
    state.player_position = {3.5f, 0.05f, -7.25f};
    state.player_yaw = 0.75f;
    state.world_seed = 42;
    state.checkpoint = std::move(checkpoint);
    state.content_id = "cooked-gen-7";
    state.settings.resolution_scale = 0.6f;
    state.settings.vsync = false;
    state.settings.mouse_sensitivity = 1.75f;
    state.settings.master_volume = 0.4f;
    state.settings.display_mode = DisplayMode::Fullscreen;
    return state;
}

// Hand-built UTF-16 fixtures: deliberately independent of SaveIo's codec so a
// byte comparison can actually catch a codec regression. SaveGame's canonical
// JSON for these ASCII checkpoints is pure ASCII.
void append_utf16_unit(std::string& out, u16 unit, bool big_endian) {
    const char high = static_cast<char>(unit >> 8u);
    const char low = static_cast<char>(unit & 0xFFu);
    if (big_endian) {
        out.push_back(high);
        out.push_back(low);
    } else {
        out.push_back(low);
        out.push_back(high);
    }
}

void append_utf16_ascii(std::string& out, std::string_view text, bool big_endian) {
    for (const char c : text) {
        append_utf16_unit(out, static_cast<u16>(static_cast<unsigned char>(c)), big_endian);
    }
}

[[nodiscard]] std::string utf16_from_ascii(std::string_view text, bool big_endian) {
    std::string bytes(big_endian ? "\xFE\xFF" : "\xFF\xFE", 2);
    append_utf16_ascii(bytes, text, big_endian);
    return bytes;
}

} // namespace

TEST_CASE(save_text_encoding_new_slot_is_utf8_without_bom) {
    TempDirectory directory;
    const std::filesystem::path path = directory.path() / "slot0.json";
    const std::string text = "{\"checkpoint\":\"caf\xC3\xA9\"}";

    std::string error;
    REQUIRE(save_io::write_atomic(path, text, &error));
    CHECK(read_bytes(path) == text); // new files are byte-identical, no BOM
    CHECK(save_io::encoding_for_destination(path) == save_io::TextEncoding::Utf8NoBom);
    std::string decoded;
    REQUIRE(save_io::read_text(path, decoded, &error));
    CHECK(decoded == text);

    // Non-ASCII (including a non-BMP scalar) survives the SaveGame JSON path.
    const std::string checkpoint = "caf\xC3\xA9 \xF0\x9F\x98\x80";
    const std::filesystem::path slot = directory.path() / "slot1.json";
    REQUIRE(sample_state(101, checkpoint).save(slot, &error));
    const std::string raw = read_bytes(slot);
    CHECK(!raw.starts_with("\xEF\xBB\xBF"));
    CHECK(!raw.starts_with("\xFF\xFE"));
    SaveGame loaded;
    REQUIRE(loaded.load(slot, &error));
    CHECK(loaded.checkpoint == checkpoint);

    // A stale UTF-16 temporary must not change how the destination is encoded.
    const std::filesystem::path stale = directory.path() / "slot2.json";
    const std::string plain = "{\"checkpoint\":\"plain\"}";
    write_bytes(stale, plain);
    write_bytes(save_io::temporary_path(stale), "\xFF\xFE\x41\x00");
    REQUIRE(save_io::write_atomic(stale, plain, &error));
    CHECK(read_bytes(stale) == plain);
}

TEST_CASE(save_text_encoding_preserves_utf16le_on_save) {
    TempDirectory directory;
    const std::filesystem::path seed = directory.path() / "seed.json";
    const SaveGame state = sample_state(321, "le");
    std::string error;
    REQUIRE(state.save(seed, &error));
    const std::string json = read_bytes(seed);
    const std::string utf16 = utf16_from_ascii(json, false);

    const std::filesystem::path path = directory.path() / "slot0.json";
    write_bytes(path, utf16);
    CHECK(save_io::encoding_for_destination(path) == save_io::TextEncoding::Utf16LE);

    SaveGame loaded;
    REQUIRE(loaded.load(path, &error)); // BOM is decoded before JSON parsing
    CHECK(loaded.tick_count == 321u);
    CHECK(loaded.checkpoint == "le");

    REQUIRE(state.save(path, &error)); // same state -> same canonical JSON
    CHECK(read_bytes(path) == utf16);  // byte compare: BOM, order and units survive
    const std::filesystem::path backup = directory.path() / "slot0.json.bak";
    REQUIRE(std::filesystem::exists(backup));
    CHECK(read_bytes(backup) == utf16); // .bak rotation is still byte-preserving

    std::string text;
    REQUIRE(save_io::read_text(path, text, &error));
    CHECK(text == json);
}

TEST_CASE(save_text_encoding_preserves_utf16be_and_strips_utf8_bom) {
    TempDirectory directory;
    const std::filesystem::path seed = directory.path() / "seed.json";
    const SaveGame state = sample_state(654, "be");
    std::string error;
    REQUIRE(state.save(seed, &error));
    const std::string json = read_bytes(seed);
    const std::string utf16 = utf16_from_ascii(json, true);

    const std::filesystem::path path = directory.path() / "slot0.json";
    write_bytes(path, utf16);
    CHECK(save_io::encoding_for_destination(path) == save_io::TextEncoding::Utf16BE);
    SaveGame loaded;
    REQUIRE(loaded.load(path, &error));
    CHECK(loaded.tick_count == 654u);
    REQUIRE(state.save(path, &error));
    CHECK(read_bytes(path) == utf16);

    // A UTF-8 BOM on disk is normalized away on the next write, and a BOM in
    // the incoming text is dropped too (no double BOM, no U+FEFF in JSON).
    const std::filesystem::path bom = directory.path() / "bom.json";
    write_bytes(bom, "\xEF\xBB\xBF" + json);
    CHECK(save_io::encoding_for_destination(bom) == save_io::TextEncoding::Utf8NoBom);
    std::string decoded;
    REQUIRE(save_io::read_text(bom, decoded, &error));
    CHECK(decoded == json);
    REQUIRE(save_io::write_atomic(bom, json, &error));
    CHECK(read_bytes(bom) == json);
    REQUIRE(save_io::write_atomic(bom, "\xEF\xBB\xBF" + json, &error));
    CHECK(read_bytes(bom) == json);
}

TEST_CASE(save_text_encoding_unreadable_header_fails_safe_to_utf16le) {
    TempDirectory directory;

    // A directory cannot be opened as a header stream but does exist.
    const std::filesystem::path blocked = directory.path() / "unreadable.json";
    std::filesystem::create_directory(blocked);
    CHECK(save_io::encoding_for_destination(blocked) == save_io::TextEncoding::Utf16LE);

    // Missing destinations are new files, not read errors: stay UTF-8 no BOM.
    const std::filesystem::path fresh = directory.path() / "new" / "slot.json";
    CHECK(save_io::encoding_for_destination(fresh) == save_io::TextEncoding::Utf8NoBom);
    const std::filesystem::path short_file = directory.path() / "short.json";
    write_bytes(short_file, "x");
    CHECK(save_io::encoding_for_destination(short_file) == save_io::TextEncoding::Utf8NoBom);

    // The explicit writer honors that fail-safe encoding when called directly.
    const std::filesystem::path explicit_le = directory.path() / "explicit.json";
    const std::string text = "{\"a\":1}";
    std::string error;
    REQUIRE(save_io::write_atomic(explicit_le, text, save_io::TextEncoding::Utf16LE, &error));
    CHECK(read_bytes(explicit_le) == utf16_from_ascii(text, false));
}

TEST_CASE(save_text_encoding_recovery_promotes_utf16_backup_without_churn) {
    TempDirectory directory;
    const std::filesystem::path slot = directory.path() / "slot0.json";
    const std::filesystem::path backup = directory.path() / "slot0.json.bak";
    std::string error;

    const SaveGame older = sample_state(100, "older");
    const std::filesystem::path seed = directory.path() / "seed.json";
    REQUIRE(older.save(seed, &error));
    const std::string old_json = read_bytes(seed);
    const std::string old_utf16 = utf16_from_ascii(old_json, false);

    REQUIRE(older.save(slot, &error));
    REQUIRE(sample_state(200, "newer").save(slot, &error)); // creates the .bak
    write_bytes(backup, old_utf16);                         // known-good backup in UTF-16
    write_bytes(slot, "broken");

    SaveGame recovered;
    SaveLoadInfo info;
    bool did_recover = false;
    REQUIRE(recovered.load_with_recovery(slot, &error, &info, &did_recover));
    CHECK(did_recover);
    CHECK(recovered.tick_count == 100u);
    CHECK(recovered.checkpoint == "older");
    CHECK(info.checksum_verified);
    CHECK(std::filesystem::exists(directory.path() / "slot0.json.corrupt"));
    CHECK(read_bytes(backup) == old_utf16); // backup itself was not re-encoded

    // Promotion writes to the now-absent destination, so it is plain UTF-8.
    CHECK(save_io::encoding_for_destination(slot) == save_io::TextEncoding::Utf8NoBom);
    const std::string promoted = read_bytes(slot);
    CHECK(promoted == old_json);

    // A second load is an ordinary verified load: no rewrite, no encoding churn.
    SaveGame again;
    bool recovered_again = true;
    REQUIRE(again.load_with_recovery(slot, &error, nullptr, &recovered_again));
    CHECK(!recovered_again);
    CHECK(again.tick_count == 100u);
    CHECK(read_bytes(slot) == promoted);
    CHECK(read_bytes(backup) == old_utf16);
}

TEST_CASE(save_text_encoding_replay_tape_bytes_unchanged) {
    TempDirectory directory;

    ReplayTape tape;
    ReplayHeader header;
    header.seed = 0x1234u;
    header.tick_rate = 60;
    header.checkpoint_interval = 1;
    header.content_id = "encoding-test";
    tape.reset(header);
    ReplayFrame frame;
    frame.move = {0.25f, 0.0f};
    tape.record(frame);
    tape.checkpoint(1, 987654321ull);

    const std::vector<u8> serialized = tape.serialize();
    const std::string expected(reinterpret_cast<const char*>(serialized.data()), serialized.size());
    REQUIRE(expected.starts_with("WHLR")); // no BOM: save_io must not transcode tapes

    const std::filesystem::path path = directory.path() / "tape.replay";
    std::string error;
    REQUIRE(tape.save(path, &error));
    CHECK(read_bytes(path) == expected);
    REQUIRE(tape.save(path, &error)); // overwriting an existing no-BOM file too
    CHECK(read_bytes(path) == expected);

    ReplayTape loaded;
    ReplayLoadError load_error = ReplayLoadError::None;
    REQUIRE(loaded.load(path, &load_error, &error));
    CHECK(load_error == ReplayLoadError::None);
    CHECK(loaded.checksum() == tape.checksum());
}

TEST_CASE(save_text_encoding_surrogate_pairs_round_trip) {
    TempDirectory directory;
    // U+1F600 (D83D DE00) and U+00E9, in both byte orders.
    const std::string expected = "x=\xF0\x9F\x98\x80/e=\xC3\xA9";

    for (const bool big_endian : {false, true}) {
        std::string bytes(big_endian ? "\xFE\xFF" : "\xFF\xFE", 2);
        append_utf16_ascii(bytes, "x=", big_endian);
        append_utf16_unit(bytes, 0xD83Du, big_endian);
        append_utf16_unit(bytes, 0xDE00u, big_endian);
        append_utf16_ascii(bytes, "/e=", big_endian);
        append_utf16_unit(bytes, 0x00E9u, big_endian);

        const std::filesystem::path path = directory.path() / (big_endian ? "be.txt" : "le.txt");
        write_bytes(path, bytes);
        CHECK(save_io::encoding_for_destination(path) ==
              (big_endian ? save_io::TextEncoding::Utf16BE : save_io::TextEncoding::Utf16LE));
        std::string text;
        std::string error;
        REQUIRE(save_io::read_text(path, text, &error));
        CHECK(text == expected);
        REQUIRE(save_io::write_atomic(path, text, &error));
        CHECK(read_bytes(path) == bytes); // exact UTF-16 bytes, surrogate pair intact
    }

    const std::filesystem::path malformed = directory.path() / "odd.txt";
    write_bytes(malformed, "\xFF\xFE" "x"); // odd byte count after the BOM
    std::string out = "sentinel";
    std::string error;
    CHECK(!save_io::read_text(malformed, out, &error));
    CHECK(out.empty());
    CHECK(!error.empty());
}
