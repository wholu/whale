#pragma once

#include "whale/core/Config.h"
#include "whale/game/Settings.h"
#include "whale/game/SimulatorSnapshotCodec.h"
#include "whale/math/Vec.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace whale::game {

// Current on-disk document version. Version history:
//   v1: schema, tick_count, player position/yaw, settings.
//   v2: adds play_time_seconds and world_seed (derived from v1 ticks/seed).
//   v3: adds checkpoint and content_id, plus a payload checksum.
//   v4: adds world_state_hash, the hash of the simulated state the document was
//       written from (0 = not recorded, which is what every migrated document
//       gets: the hash cannot be derived from a progress document alone).
//   v5: adds an optional binary SimulatorSnapshot blob (hex in JSON), so a save
//       can carry a full mid-flight rewind of physics, animation, navigation and
//       RNG instead of only a progress label.
inline constexpr u32 kSaveFormatVersion = 5;

struct SaveLoadInfo {
    u32 source_version = kSaveFormatVersion;
    u32 target_version = kSaveFormatVersion;
    bool checksum_verified = false;

    [[nodiscard]] bool migrated() const noexcept { return source_version != target_version; }
};

// Minimal progress document. The player transform, fixed-tick clock, and a
// settings snapshot are enough to relaunch into the same courtyard state.
// Loading a v1/v2 document runs the migration chain in SaveGame.cpp.
struct SaveGame {
    u64 tick_count = 0;
    Vec3 player_position{0.0f, 0.05f, 12.0f};
    f32 player_yaw = 0.0f;
    // v2+
    f64 play_time_seconds = 0.0;
    u64 world_seed = 0;
    // v3+
    std::string checkpoint = "start";
    std::string content_id;
    // v4+ - hash_world_state() at the moment of writing, or 0 when the caller did
    // not record one. A save is a progress document, not a simulator snapshot, so
    // the hash is a *label* for a replay: record a tape next to the save and the
    // hash says whether the replay arrived at the same place.
    u64 world_state_hash = 0;
    Settings settings = Settings::defaults();
    // v5+: optional full simulator snapshot blob. Empty when the save is a
    // pure progress document (all v1-v4 saves migrate to this form).
    std::vector<u8> simulator_snapshot_blob{};

    // Stores a full mid-flight rewind in this document. A snapshot whose state
    // contains non-finite values cannot be encoded and leaves the save untouched.
    [[nodiscard]] bool attach_simulator_snapshot(const SimulatorSnapshot& snapshot) {
        auto bytes = encode_simulator_snapshot(snapshot);
        if (bytes.empty()) {
            return false;
        }
        simulator_snapshot_blob = std::move(bytes);
        return true;
    }

    // Decodes the embedded snapshot. Returns nullopt when the blob is absent or
    // corrupt; a corrupt blob never mutates `this`.
    [[nodiscard]] std::optional<SimulatorSnapshot> extract_simulator_snapshot() const {
        if (simulator_snapshot_blob.empty()) {
            return std::nullopt;
        }
        return decode_simulator_snapshot(simulator_snapshot_blob);
    }

    // slot0.json inside the platform save directory.
    static std::filesystem::path default_path();
    static std::filesystem::path slot_path(u32 slot, const std::filesystem::path& directory);

    // Atomic write through a .tmp sibling; the previous document is kept as
    // .bak so a failed or interrupted save still has a fallback.
    [[nodiscard]] bool save(const std::filesystem::path& path, std::string* error = nullptr) const;

    [[nodiscard]] bool load(const std::filesystem::path& path, std::string* error = nullptr,
                            SaveLoadInfo* info = nullptr);
    // load(), then falls back to path.bak when the primary is unreadable. A
    // recovered primary is quarantined as path.corrupt and the backup is
    // promoted into place.
    [[nodiscard]] bool load_with_recovery(const std::filesystem::path& path, std::string* error = nullptr,
                                          SaveLoadInfo* info = nullptr, bool* recovered = nullptr);
    // Parses, verifies checksum (when present), and migrates a document held in
    // memory. Leaves `this` unchanged on failure.
    [[nodiscard]] bool load_text(std::string_view text, std::string* error = nullptr,
                                 SaveLoadInfo* info = nullptr);

    [[nodiscard]] std::string to_json() const;
};

// ---- opaque payload retention across load -> save (opt-in, default OFF) -----


// payloads of native serializers whose classes the running program does not
// link, so a write-back cannot silently drop them. Whale has no UObject
// property tags or native-serializer placeholders: the JSON DOM is the analogue.
// This is DISTINCT from the earlier settings-only unknown-key port
// (e535c940eb84, Settings::load/save): that one covered Settings files, not
// save documents, migration rewrites, or the nested player/settings objects.
// No placeholder/property-tag parity is claimed here.
//
// With the gate ON, load_text() snapshots the parsed document (top level and
// the children of `player`/`settings`) into a private DOM BEFORE migration.
// to_json() emits the known fields from the SaveGame struct authoritatively and
// re-appends only the opaque members in their original relative order, computes
// ONE checksum over the merged document, and then appends that checksum. With
// the gate OFF both paths are byte-identical to v1 and every counter stays zero.
void set_save_opaque_retention(bool enabled) noexcept;
[[nodiscard]] bool save_opaque_retention_enabled() noexcept;

// Counters are process-wide and resettable (see the two seams below):
//   retained       - opaque members captured by gate-on loads since the last reset
//   conflict_drops - captured members whose key is owned by the current schema,
//                    dropped on write so no duplicate key is emitted
//   rejected       - members with unsafe values (malformed UTF-8 / non-finite
//                    numbers), plus one per load rejected before capture
struct SaveOpaqueRetentionStats {
    u64 retained = 0;
    u64 conflict_drops = 0;
    u64 rejected = 0;
};

[[nodiscard]] SaveOpaqueRetentionStats save_opaque_retention_stats() noexcept;
void reset_save_opaque_retention_stats() noexcept;
// Release seam: discards any retained DOM and zeroes the counters. Turning the
// gate OFF calls it too, so a later gate-off save cannot revive old payloads.
void clear_save_opaque_retention() noexcept;

[[nodiscard]] inline u64 save_opaque_retained() noexcept { return save_opaque_retention_stats().retained; }
[[nodiscard]] inline u64 save_opaque_conflict_drops() noexcept {
    return save_opaque_retention_stats().conflict_drops;
}
[[nodiscard]] inline u64 save_opaque_rejected() noexcept { return save_opaque_retention_stats().rejected; }

} // namespace whale::game
