#include "whale/game/SaveGame.h"

#include "whale/game/Json.h"
#include "whale/game/SaveIo.h"
#include "whale/game/SavePaths.h"

#include <charconv>
#include <cmath>
#include <optional>
#include <system_error>
#include <utility>

namespace whale::game {
namespace {

constexpr std::string_view kSchemaPrefix = "whale.save/";
constexpr f64 kV1TicksPerSecond = 60.0; // GameWorld's fixed step.

[[nodiscard]] u32 checksum_of(std::string_view text) {
    // FNV-1a 32-bit: cheap, dependency-free document integrity check. It is not
    // a security primitive, only a truncation/edit detector.
    u32 hash = 2166136261u;
    for (const unsigned char byte : text) {
        hash ^= byte;
        hash *= 16777619u;
    }
    return hash;
}

void erase_member(json::Value& object, std::string_view key) {
    auto& members = object.object();
    for (auto iterator = members.begin(); iterator != members.end();) {
        if (iterator->first == key) {
            iterator = members.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

// ---- opaque payload retention (opt-in) -------------------------------------

// full. Whale has no property tags/native-serializer placeholders,
// so a private JSON DOM snapshot is the analogue.
struct RetainedMember {
    std::string key;
    json::Value value;
};

bool g_opaque_retention_enabled = false;
std::vector<RetainedMember> g_retained_root;
std::vector<RetainedMember> g_retained_player;
std::vector<RetainedMember> g_retained_settings;
SaveOpaqueRetentionStats g_opaque_stats{};

// json::Value holds decoded UTF-8 bytes; reject sequences that cannot be
// written back as a valid document (overlong forms, surrogates, out-of-range).
[[nodiscard]] bool valid_utf8(std::string_view text) noexcept {
    usize offset = 0;
    while (offset < text.size()) {
        const u8 lead = static_cast<u8>(text[offset]);
        if (lead < 0x80u) {
            ++offset;
            continue;
        }
        usize length = 0;
        u32 code_point = 0;
        if (lead >= 0xC2u && lead <= 0xDFu) {
            length = 2;
            code_point = lead & 0x1Fu;
        } else if (lead >= 0xE0u && lead <= 0xEFu) {
            length = 3;
            code_point = lead & 0x0Fu;
        } else if (lead >= 0xF0u && lead <= 0xF4u) {
            length = 4;
            code_point = lead & 0x07u;
        } else {
            return false;
        }
        if (offset + length > text.size()) {
            return false;
        }
        for (usize index = 1; index < length; ++index) {
            const u8 continuation = static_cast<u8>(text[offset + index]);
            if ((continuation & 0xC0u) != 0x80u) {
                return false;
            }
            code_point = (code_point << 6) | (continuation & 0x3Fu);
        }
        if ((length == 2 && code_point < 0x80u) || (length == 3 && code_point < 0x800u) ||
            (length == 4 && code_point < 0x10000u) ||
            (code_point >= 0xD800u && code_point <= 0xDFFFu) || code_point > 0x10FFFFu) {
            return false;
        }
        offset += length;
    }
    return true;
}

[[nodiscard]] bool representable(const json::Value& value) noexcept {
    switch (value.type()) {
    case json::Value::Type::Null:
    case json::Value::Type::Bool:
        return true;
    case json::Value::Type::Number:
        // json::parse already refuses non-finite literals; keep this so any
        // other source of a retained value cannot write invalid JSON.
        return std::isfinite(value.number_or(0.0));
    case json::Value::Type::String:
        return valid_utf8(value.string_or(std::string{}));
    case json::Value::Type::Array:
        for (const json::Value& element : value.array()) {
            if (!representable(element)) {
                return false;
            }
        }
        return true;
    case json::Value::Type::Object:
        for (const auto& [key, member] : value.object()) {
            if (!valid_utf8(key) || !representable(member)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

[[nodiscard]] bool known_root_key(std::string_view key) noexcept {
    return key == "schema" || key == "version" || key == "tick_count" || key == "play_time_seconds" ||
           key == "world_seed" || key == "player" || key == "checkpoint" || key == "content_id" ||
           key == "world_state_hash" || key == "simulator_snapshot" || key == "settings" ||
           key == "checksum";
}

[[nodiscard]] bool known_player_key(std::string_view key) noexcept {
    return key == "position" || key == "yaw";
}

// SaveGame's settings snapshot reads only these five fields; `language` is a
// Settings concern and is therefore opaque here (it is retained, not dropped).
[[nodiscard]] bool known_settings_key(std::string_view key) noexcept {
    return key == "resolution_scale" || key == "vsync" || key == "mouse_sensitivity" ||
           key == "master_volume" || key == "display_mode";
}

// Snapshot in document order before migration. Known-named members are kept in
// the snapshot too so to_json can report them as collision drops and remove
// them; only the opaque ones survive into a later write.
void capture_members(const json::Value& object, std::vector<RetainedMember>& into,
                     bool (*known)(std::string_view)) {
    if (!object.is_object()) {
        return;
    }
    for (const auto& [key, value] : object.object()) {
        if (!valid_utf8(key) || !representable(value)) {
            ++g_opaque_stats.rejected;
            continue;
        }
        if (!known(key)) {
            ++g_opaque_stats.retained;
        }
        into.push_back({key, value});
    }
}

void merge_members(json::Value& destination, std::vector<RetainedMember>& retained,
                   bool (*known)(std::string_view)) {
    std::vector<RetainedMember> survivors;
    survivors.reserve(retained.size());
    for (RetainedMember& member : retained) {
        if (known(member.key)) {
            ++g_opaque_stats.conflict_drops;
            continue;
        }
        if (!valid_utf8(member.key) || !representable(member.value)) {
            ++g_opaque_stats.rejected;
            continue;
        }
        destination.set(member.key, member.value);
        survivors.push_back(std::move(member));
    }
    retained.swap(survivors);
}

void note_load_rejection() noexcept {
    if (g_opaque_retention_enabled) {
        ++g_opaque_stats.rejected;
    }
}

[[nodiscard]] std::optional<u32> parse_schema_version(const json::Value& root, std::string* error) {
    const json::Value* schema = root.find("schema");
    if (schema == nullptr) {
        return std::nullopt;
    }
    if (!schema->is_string()) {
        if (error != nullptr) {
            *error = "save schema is not a string";
        }
        return std::nullopt;
    }
    const std::string text = schema->string_or("");
    if (text.rfind(kSchemaPrefix, 0) != 0) {
        if (error != nullptr) {
            *error = "unsupported save schema '" + text + "'";
        }
        return std::nullopt;
    }
    const std::string_view digits(text.data() + kSchemaPrefix.size(), text.size() - kSchemaPrefix.size());
    u32 version = 0;
    const auto result = std::from_chars(digits.data(), digits.data() + digits.size(), version);
    if (digits.empty() || result.ec != std::errc{} || result.ptr != digits.data() + digits.size()) {
        if (error != nullptr) {
            *error = "invalid save schema version in '" + text + "'";
        }
        return std::nullopt;
    }
    return version;
}

[[nodiscard]] bool document_version(const json::Value& root, u32& version, std::string* error) {
    std::optional<u32> schema_version;
    if (root.find("schema") != nullptr) {
        schema_version = parse_schema_version(root, error);
        if (!schema_version.has_value()) {
            return false;
        }
    }

    std::optional<u32> explicit_version;
    if (const json::Value* field = root.find("version"); field != nullptr) {
        if (!field->is_number()) {
            if (error != nullptr) {
                *error = "save version is not a number";
            }
            return false;
        }
        const f64 raw = field->number_or(-1.0);
        if (!(raw >= 0.0 && raw <= 4294967295.0) || raw != std::floor(raw)) {
            if (error != nullptr) {
                *error = "save version is not a valid integer";
            }
            return false;
        }
        explicit_version = static_cast<u32>(raw);
    }

    if (explicit_version.has_value() && schema_version.has_value() && *explicit_version != *schema_version) {
        if (error != nullptr) {
            *error = "save version " + std::to_string(*explicit_version) + " does not match schema " +
                     std::to_string(*schema_version);
        }
        return false;
    }

    version = explicit_version.has_value() ? *explicit_version
              : schema_version.has_value() ? *schema_version
                                           : 1u;
    if (version == 0 || version > kSaveFormatVersion) {
        if (error != nullptr) {
            *error = "unsupported save version " + std::to_string(version);
        }
        return false;
    }
    return true;
}

[[nodiscard]] bool verify_checksum(const json::Value& root, bool& verified, std::string* error) {
    verified = false;
    const json::Value* checksum = root.find("checksum");
    if (checksum == nullptr) {
        // v1/v2 documents predate checksums and are accepted as-is.
        return true;
    }
    if (!checksum->is_number()) {
        if (error != nullptr) {
            *error = "save checksum is not a number";
        }
        return false;
    }
    const f64 raw_checksum = checksum->number_or(-1.0);
    if (!(raw_checksum >= 0.0 && raw_checksum <= 4294967295.0) || raw_checksum != std::floor(raw_checksum)) {
        if (error != nullptr) {
            *error = "save checksum is not a valid integer";
        }
        return false;
    }
    json::Value payload = root;
    erase_member(payload, "checksum");
    const u32 expected = static_cast<u32>(raw_checksum);
    const u32 actual = checksum_of(json::stringify(payload, 0));
    if (expected != actual) {
        if (error != nullptr) {
            *error = "save checksum mismatch";
        }
        return false;
    }
    verified = true;
    return true;
}

// Each step adds the fields introduced by the next version. Missing older
// fields already have defaults in SaveGame, so migration only has to derive
// values that must not silently reset (v1 -> v2 play time) or name new content
// (v2 -> v3 checkpoint).
void migrate_1_to_2(json::Value& root) {
    const f64 ticks = root.find("tick_count") != nullptr ? root.find("tick_count")->number_or(0.0) : 0.0;
    if (root.find("play_time_seconds") == nullptr) {
        root.set("play_time_seconds", json::Value::make_number(ticks / kV1TicksPerSecond));
    }
    if (root.find("world_seed") == nullptr) {
        root.set("world_seed", json::Value::make_number(0.0));
    }
}

void migrate_2_to_3(json::Value& root) {
    if (root.find("checkpoint") == nullptr) {
        root.set("checkpoint", json::Value::make_string("start"));
    }
    if (root.find("content_id") == nullptr) {
        root.set("content_id", json::Value::make_string(""));
    }
}

void migrate_3_to_4(json::Value& root) {
    // The state hash cannot be recomputed from a progress document, so an older
    // save gets the "not recorded" sentinel rather than a hash of nothing.
    if (root.find("world_state_hash") == nullptr) {
        root.set("world_state_hash", json::Value::make_string("0"));
    }
}

void migrate_4_to_5(json::Value& root) {
    // Older documents have no simulator snapshot; an empty string decodes to
    // "no blob", which is the v1-v4 progress-only behavior.
    if (root.find("simulator_snapshot") == nullptr) {
        root.set("simulator_snapshot", json::Value::make_string(""));
    }
}

[[nodiscard]] bool migrate(json::Value& root, u32 from, std::string* error) {
    u32 version = from;
    while (version < kSaveFormatVersion) {
        switch (version) {
        case 1:
            migrate_1_to_2(root);
            version = 2;
            break;
        case 2:
            migrate_2_to_3(root);
            version = 3;
            break;
        case 3:
            migrate_3_to_4(root);
            version = 4;
            break;
        case 4:
            migrate_4_to_5(root);
            version = 5;
            break;
        default:
            if (error != nullptr) {
                *error = "no migration from save version " + std::to_string(version);
            }
            return false;
        }
    }
    return true;
}

[[nodiscard]] json::Value number_array(const Vec3& value) {
    json::Value array = json::Value::make_array();
    array.push(json::Value::make_number(value.x));
    array.push(json::Value::make_number(value.y));
    array.push(json::Value::make_number(value.z));
    return array;
}

[[nodiscard]] Vec3 vec3_from(const json::Value* value, const Vec3& fallback) {
    if (value == nullptr || !value->is_array() || value->array().size() < 3) {
        return fallback;
    }
    return {value->array()[0].f32_or(fallback.x), value->array()[1].f32_or(fallback.y),
            value->array()[2].f32_or(fallback.z)};
}

[[nodiscard]] u64 u64_from(const json::Value* value, u64 fallback) {
    if (value == nullptr) {
        return fallback;
    }
    // Preferred form: decimal string. The f64 DOM cannot represent u64 above
    // 2^53 (and rejects anything >= 2^64 below), so full-range u64 values such
    // as a random world_seed are serialized as strings.
    if (value->is_string()) {
        const std::string text = value->string_or({});
        u64 parsed = 0;
        if (text.empty()) {
            return fallback;
        }
        const char* begin = text.data();
        const char* end = begin + text.size();
        const auto result = std::from_chars(begin, end, parsed);
        if (result.ec != std::errc{} || result.ptr != end) {
            return fallback;
        }
        return parsed;
    }
    if (!value->is_number()) {
        return fallback;
    }
    const f64 number = value->number_or(0.0);
    // 2^64 is the first double that no longer fits in u64.
    if (!(number >= 0.0) || number >= 18446744073709551616.0) {
        return fallback;
    }
    return static_cast<u64>(number);
}

[[nodiscard]] json::Value settings_to_json(const Settings& settings) {
    json::Value value = json::Value::make_object();
    value.set("resolution_scale", json::Value::make_number(settings.resolution_scale));
    value.set("vsync", json::Value::make_bool(settings.vsync));
    value.set("mouse_sensitivity", json::Value::make_number(settings.mouse_sensitivity));
    value.set("master_volume", json::Value::make_number(settings.master_volume));
    value.set("display_mode", json::Value::make_string(display_mode_name(settings.display_mode)));
    return value;
}

[[nodiscard]] Settings settings_from_json(const json::Value* value) {
    Settings loaded = Settings::defaults();
    if (value == nullptr || !value->is_object()) {
        return loaded;
    }
    if (const json::Value* field = value->find("resolution_scale")) {
        loaded.resolution_scale = field->f32_or(loaded.resolution_scale);
    }
    if (const json::Value* field = value->find("vsync")) {
        loaded.vsync = field->boolean_or(loaded.vsync);
    }
    if (const json::Value* field = value->find("mouse_sensitivity")) {
        loaded.mouse_sensitivity = field->f32_or(loaded.mouse_sensitivity);
    }
    if (const json::Value* field = value->find("master_volume")) {
        loaded.master_volume = field->f32_or(loaded.master_volume);
    }
    if (const json::Value* field = value->find("display_mode")) {
        loaded.display_mode = display_mode_from_name(field->string_or("windowed"));
    }
    loaded.clamp();
    return loaded;
}

} // namespace

void set_save_opaque_retention(bool enabled) noexcept {
    g_opaque_retention_enabled = enabled;
    if (!enabled) {
        clear_save_opaque_retention();
    }
}

bool save_opaque_retention_enabled() noexcept {
    return g_opaque_retention_enabled;
}

SaveOpaqueRetentionStats save_opaque_retention_stats() noexcept {
    return g_opaque_stats;
}

void reset_save_opaque_retention_stats() noexcept {
    g_opaque_stats = {};
}

void clear_save_opaque_retention() noexcept {
    g_retained_root.clear();
    g_retained_player.clear();
    g_retained_settings.clear();
    g_opaque_stats = {};
}

std::filesystem::path SaveGame::default_path() {
    return slot_path(0, default_save_directory());
}

std::filesystem::path SaveGame::slot_path(u32 slot, const std::filesystem::path& directory) {
    return slot_file(directory, slot);
}

bool SaveGame::load(const std::filesystem::path& path, std::string* error, SaveLoadInfo* info) {
    std::string text;
    if (!save_io::read_text(path, text, error)) {
        return false;
    }
    return load_text(text, error, info);
}

bool SaveGame::load_with_recovery(const std::filesystem::path& path, std::string* error, SaveLoadInfo* info,
                                  bool* recovered) {
    if (recovered != nullptr) {
        *recovered = false;
    }

    std::string primary_error;
    if (load(path, &primary_error, info)) {
        // Match SaveManager: persist an upgraded document so the migration is
        // paid once and the checksum protects subsequent loads.
        if (info != nullptr && info->migrated()) {
            std::string ignored;
            (void)save(path, &ignored);
        }
        return true;
    }

    const std::filesystem::path backup = save_io::backup_path(path);
    std::error_code exists_code;
    if (!std::filesystem::exists(backup, exists_code)) {
        if (error != nullptr) {
            *error = primary_error;
        }
        return false;
    }

    SaveGame fallback;
    SaveLoadInfo fallback_info;
    std::string backup_error;
    if (!fallback.load(backup, &backup_error, &fallback_info)) {
        if (error != nullptr) {
            *error = primary_error + "; backup is also unreadable: " + backup_error;
        }
        return false;
    }

    // Keep the bad document for diagnosis, then put the known-good backup back
    // in place so the next launch is a normal load.
    const std::filesystem::path corrupt = save_io::corrupt_path(path);
    std::filesystem::remove(corrupt, exists_code);
    std::filesystem::rename(path, corrupt, exists_code);
    if (exists_code) {
        exists_code.clear();
        std::filesystem::copy_file(path, corrupt, std::filesystem::copy_options::overwrite_existing,
                                   exists_code);
    }

    std::string promotion_error;
    std::string text;
    if (save_io::read_text(backup, text, &promotion_error)) {
        (void)save_io::write_atomic(path, text, &promotion_error, false);
    }

    if (recovered != nullptr) {
        *recovered = true;
    }
    if (info != nullptr) {
        *info = fallback_info;
    }
    *this = std::move(fallback);
    return true;
}

bool SaveGame::load_text(std::string_view text, std::string* error, SaveLoadInfo* info) {
    // Every load, including a refused one, releases the previous snapshot. A
    // schema mismatch or any other pre-capture rejection therefore retains
    // nothing from the earlier document.
    clear_save_opaque_retention();

    json::Value root;
    if (!json::parse(text, root, error)) {
        note_load_rejection(); // e.g. a non-finite literal never reaches the DOM
        return false;
    }
    if (!root.is_object()) {
        if (error != nullptr) {
            *error = "save root is not an object";
        }
        note_load_rejection();
        return false;
    }

    u32 source_version = 1;
    if (!document_version(root, source_version, error)) {
        note_load_rejection(); // schema/version mismatch retains nothing
        return false;
    }

    bool checksum_verified = false;
    if (!verify_checksum(root, checksum_verified, error)) {
        note_load_rejection();
        return false;
    }

    // Snapshot BEFORE migration: fields added by migrate() are schema-owned,
    // not payloads from the document the program was handed.
    if (g_opaque_retention_enabled) {
        capture_members(root, g_retained_root, &known_root_key);
        if (const json::Value* player = root.find("player")) {
            capture_members(*player, g_retained_player, &known_player_key);
        }
        if (const json::Value* settings = root.find("settings")) {
            capture_members(*settings, g_retained_settings, &known_settings_key);
        }
    }

    if (!migrate(root, source_version, error)) {
        note_load_rejection();
        return false;
    }

    SaveGame loaded;
    if (const json::Value* field = root.find("tick_count")) {
        loaded.tick_count = u64_from(field, 0);
    }
    if (const json::Value* field = root.find("play_time_seconds")) {
        loaded.play_time_seconds = field->number_or(loaded.play_time_seconds);
    }
    if (const json::Value* field = root.find("world_seed")) {
        loaded.world_seed = u64_from(field, loaded.world_seed);
    }
    if (const json::Value* player = root.find("player"); player != nullptr) {
        loaded.player_position = vec3_from(player->find("position"), loaded.player_position);
        if (const json::Value* yaw = player->find("yaw"); yaw != nullptr) {
            loaded.player_yaw = yaw->f32_or(loaded.player_yaw);
        }
    }
    if (const json::Value* field = root.find("checkpoint")) {
        loaded.checkpoint = field->string_or(loaded.checkpoint);
    }
    if (const json::Value* field = root.find("content_id")) {
        loaded.content_id = field->string_or(loaded.content_id);
    }
    if (const json::Value* field = root.find("world_state_hash")) {
        loaded.world_state_hash = u64_from(field, loaded.world_state_hash);
    }
    if (const json::Value* field = root.find("simulator_snapshot"); field != nullptr &&
                                                              field->is_string()) {
        if (const auto bytes = hex_decode(field->string_or({})); bytes.has_value()) {
            loaded.simulator_snapshot_blob = std::move(*bytes);
        }
    }
    loaded.settings = settings_from_json(root.find("settings"));

    if (info != nullptr) {
        info->source_version = source_version;
        info->target_version = kSaveFormatVersion;
        info->checksum_verified = checksum_verified;
    }
    *this = std::move(loaded);
    return true;
}

std::string SaveGame::to_json() const {
    json::Value root = json::Value::make_object();
    root.set("schema", json::Value::make_string("whale.save/" + std::to_string(kSaveFormatVersion)));
    root.set("version", json::Value::make_number(kSaveFormatVersion));
    // Full-range u64 values are serialized as decimal strings: the JSON DOM
    // stores numbers as f64, which loses precision above 2^53 and rejects
    // anything >= 2^64. A random world_seed (any of the 2^64 values) must
    // round-trip bit-exactly or the generated world silently changes.
    root.set("tick_count", json::Value::make_string(std::to_string(tick_count)));
    root.set("play_time_seconds", json::Value::make_number(play_time_seconds));
    root.set("world_seed", json::Value::make_string(std::to_string(world_seed)));

    json::Value player = json::Value::make_object();
    player.set("position", number_array(player_position));
    player.set("yaw", json::Value::make_number(player_yaw));
    root.set("player", std::move(player));

    root.set("checkpoint", json::Value::make_string(checkpoint));
    root.set("content_id", json::Value::make_string(content_id));
    root.set("world_state_hash", json::Value::make_string(std::to_string(world_state_hash)));
    root.set("simulator_snapshot", json::Value::make_string(hex_encode(simulator_snapshot_blob)));
    root.set("settings", settings_to_json(settings));

    if (g_opaque_retention_enabled) {
        // Known keys above are authoritative; opaque members are appended in
        // their original relative order, and accumulated collision copies are
        // removed permanently so a second save cannot resurrect them.
        merge_members(root, g_retained_root, &known_root_key);
        if (json::Value* player = root.find("player")) {
            merge_members(*player, g_retained_player, &known_player_key);
        }
        if (json::Value* settings = root.find("settings")) {
            merge_members(*settings, g_retained_settings, &known_settings_key);
        }
    }

    // The checksum is appended last and excluded from its own payload. Object
    // insertion order is preserved on parse, so the canonical text is stable.
    // With retention ON this is computed ONCE, over the already-merged document.
    const u32 checksum = checksum_of(json::stringify(root, 0));
    root.set("checksum", json::Value::make_number(checksum));
    return json::stringify(root);
}

bool SaveGame::save(const std::filesystem::path& path, std::string* error) const {
    return save_io::write_atomic(path, to_json(), error, true);
}

} // namespace whale::game
