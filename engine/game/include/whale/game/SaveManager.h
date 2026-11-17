#pragma once

#include "whale/core/Config.h"
#include "whale/game/AsyncSaveWriter.h"
#include "whale/game/SaveGame.h"
#include "whale/game/SavePaths.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace whale::game {

enum class SaveSlotStatus : u8 {
    Ok,        // Read at the current version.
    Migrated,  // Read an older version; the slot was rewritten at v3.
    Recovered, // Primary was unreadable; the .bak document was promoted.
    NotFound,
    Corrupt, // Primary and backup were both unreadable.
};

struct SaveLoadResult {
    SaveSlotStatus status = SaveSlotStatus::NotFound;
    SaveGame state;
    SaveLoadInfo info;
    std::filesystem::path path;
    std::string error;

    [[nodiscard]] bool ok() const noexcept {
        return status == SaveSlotStatus::Ok || status == SaveSlotStatus::Migrated ||
               status == SaveSlotStatus::Recovered;
    }
};

struct SaveSlotInfo {
    u32 slot = 0;
    std::filesystem::path path;
    bool present = false;        // primary slotN.json exists
    bool backup_present = false; // slotN.json.bak exists
    bool readable = false;       // primary parsed at any supported version
    u32 version = 0;
    u64 tick_count = 0;
    std::string checkpoint;
    u64 byte_size = 0;
    std::filesystem::file_time_type modified{};
};

// Owns a save directory: versioned slot files, backups, migration on load,
// corruption recovery, and optional background writes. Reads are synchronous;
// writes can be queued on the shared AsyncSaveWriter.
class SaveManager {
public:
    explicit SaveManager(std::filesystem::path directory = default_save_directory());
    ~SaveManager();

    SaveManager(const SaveManager&) = delete;
    SaveManager& operator=(const SaveManager&) = delete;
    SaveManager(SaveManager&&) = delete;
    SaveManager& operator=(SaveManager&&) = delete;

    [[nodiscard]] const std::filesystem::path& directory() const noexcept { return directory_; }
    [[nodiscard]] std::filesystem::path slot_path(u32 slot) const;

    // On migration the slot is rewritten at the current version (the old file
    // is kept as .bak). On primary corruption the .bak is promoted and the
    // primary is quarantined as .corrupt.
    [[nodiscard]] SaveLoadResult load(u32 slot);

    [[nodiscard]] bool save(u32 slot, const SaveGame& state, std::string* error = nullptr);

    // Serializes on the caller thread, then writes on the manager's worker.
    // The completion callback runs on that worker thread.
    [[nodiscard]] bool save_async(u32 slot, const SaveGame& state,
                                  AsyncSaveWriter::Completion completion = {}, std::string* error = nullptr);

    void flush();
    [[nodiscard]] std::size_t pending_writes() const;

    [[nodiscard]] std::vector<SaveSlotInfo> list() const;

    // Removes the primary, backup, temporary, and quarantined files.
    [[nodiscard]] bool remove(u32 slot, std::string* error = nullptr);

private:
    [[nodiscard]] AsyncSaveWriter& writer();
    // Under the AsyncSaveWriter arbitration gate, recovery first erases stale
    // queued writes for the destination (keeping the earliest payload) and
    // refuses when a write is already executing. See AsyncSaveWriter.h for

    [[nodiscard]] bool recover_from_backup(SaveLoadResult& result, const std::string& primary_error);

    std::filesystem::path directory_;
    mutable std::unique_ptr<AsyncSaveWriter> writer_;
};

} // namespace whale::game
