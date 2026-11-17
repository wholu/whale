#include "whale/game/SaveManager.h"

#include "whale/game/SaveIo.h"

#include <algorithm>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>

namespace whale::game {
namespace {

[[nodiscard]] bool path_exists(const std::filesystem::path& path) {
    std::error_code code;
    return std::filesystem::exists(path, code);
}

[[nodiscard]] bool quarantine(const std::filesystem::path& primary) {
    if (!path_exists(primary)) {
        return false;
    }
    const std::filesystem::path corrupt = save_io::corrupt_path(primary);
    std::error_code code;
    std::filesystem::remove(corrupt, code);
    std::filesystem::rename(primary, corrupt, code);
    if (!code) {
        return true;
    }
    code.clear();
    std::filesystem::copy_file(primary, corrupt, std::filesystem::copy_options::overwrite_existing, code);
    return !code;
}

} // namespace

SaveManager::SaveManager(std::filesystem::path directory) : directory_(std::move(directory)) {}

SaveManager::~SaveManager() {
    if (writer_) {
        writer_->close();
    }
}

std::filesystem::path SaveManager::slot_path(u32 slot) const {
    return SaveGame::slot_path(slot, directory_);
}

AsyncSaveWriter& SaveManager::writer() {
    if (!writer_) {
        writer_ = std::make_unique<AsyncSaveWriter>();
    }
    return *writer_;
}

SaveLoadResult SaveManager::load(u32 slot) {
    SaveLoadResult result;
    result.path = slot_path(slot);

    const std::filesystem::path backup = save_io::backup_path(result.path);
    const bool primary_present = path_exists(result.path);
    const bool backup_present = path_exists(backup);

    if (!primary_present) {
        if (backup_present) {
            (void)recover_from_backup(result, "primary slot is missing");
            return result;
        }
        result.status = SaveSlotStatus::NotFound;
        return result;
    }

    SaveGame state;
    SaveLoadInfo info;
    std::string error;
    if (!state.load(result.path, &error, &info)) {
        (void)recover_from_backup(result, error);
        return result;
    }

    result.state = std::move(state);
    result.info = info;
    if (!info.migrated()) {
        result.status = SaveSlotStatus::Ok;
        return result;
    }

    // Persist the migration so later loads are cheap and the checksum protects
    // the upgraded document. The pre-migration file becomes the .bak.
    std::string rewrite_error;
    if (result.state.save(result.path, &rewrite_error)) {
        result.status = SaveSlotStatus::Migrated;
    } else {
        result.status = SaveSlotStatus::Migrated;
        result.error = "migrated in memory but could not rewrite slot: " + rewrite_error;
    }
    return result;
}

bool SaveManager::recover_from_backup(SaveLoadResult& result, const std::string& primary_error) {

    // stale queued save could otherwise run after promotion and overwrite the
    // recovered document. Gate-off does nothing and stays byte-identical.
    if (writer_ != nullptr && save_writer_arbitration_enabled()) {
        const SaveRecoveryArbitration arbitration = writer_->arbitrate_recovery(result.path);
        if (arbitration.refused) {
            result.status = SaveSlotStatus::Corrupt;
            result.error = arbitration.diagnostic;
            return false;
        }
    }

    const std::filesystem::path backup = save_io::backup_path(result.path);
    if (!path_exists(backup)) {
        result.status = SaveSlotStatus::Corrupt;
        result.error = primary_error;
        return false;
    }

    SaveGame state;
    SaveLoadInfo info;
    std::string backup_error;
    if (!state.load(backup, &backup_error, &info)) {
        result.status = SaveSlotStatus::Corrupt;
        result.error = primary_error + "; backup is also unreadable: " + backup_error;
        return false;
    }

    const bool quarantined = quarantine(result.path);

    std::string promotion_error;
    bool promoted = false;
    std::string text;
    if (save_io::read_text(backup, text, &promotion_error)) {
        promoted = save_io::write_atomic(result.path, text, &promotion_error, false);
    }

    result.state = std::move(state);
    result.info = info;
    result.status = SaveSlotStatus::Recovered;
    result.error = "primary unreadable (" + primary_error + "); recovered from backup";
    if (quarantined) {
        result.error += "; corrupt file kept as " + save_io::corrupt_path(result.path).string();
    }
    if (!promoted) {
        result.error += "; could not promote backup: " + promotion_error;
    }

    if (info.migrated() && promoted) {
        std::string rewrite_error;
        if (!result.state.save(result.path, &rewrite_error)) {
            result.error += "; could not rewrite migrated backup: " + rewrite_error;
        }
    }
    return true;
}

bool SaveManager::save(u32 slot, const SaveGame& state, std::string* error) {
    return state.save(slot_path(slot), error);
}

bool SaveManager::save_async(u32 slot, const SaveGame& state, AsyncSaveWriter::Completion completion,
                             std::string* error) {
    if (!writer().enqueue(slot_path(slot), state.to_json(), std::move(completion))) {
        if (error != nullptr) {
            *error = "save writer is closed";
        }
        return false;
    }
    return true;
}

void SaveManager::flush() {
    if (writer_) {
        writer_->flush();
    }
}

std::size_t SaveManager::pending_writes() const {
    return writer_ ? writer_->pending() : 0;
}

std::vector<SaveSlotInfo> SaveManager::list() const {
    std::vector<SaveSlotInfo> slots;
    std::error_code code;
    if (!std::filesystem::is_directory(directory_, code)) {
        return slots;
    }

    std::set<u32> seen;
    for (std::filesystem::directory_iterator iterator(directory_, code), end; iterator != end && !code;
         iterator.increment(code)) {
        const std::filesystem::path candidate = iterator->path();
        u32 slot = 0;
        if (parse_slot_file(candidate, slot)) {
            if (!seen.insert(slot).second) {
                continue;
            }
            std::error_code status_code;
            if (!iterator->is_regular_file(status_code) || status_code) {
                continue;
            }

            SaveSlotInfo info;
            info.slot = slot;
            info.path = candidate;
            info.present = true;
            info.backup_present = path_exists(save_io::backup_path(info.path));
            info.byte_size = iterator->file_size(status_code);
            if (status_code) {
                info.byte_size = 0;
            }
            info.modified = std::filesystem::last_write_time(info.path, status_code);

            SaveGame state;
            SaveLoadInfo load_info;
            std::string load_error;
            if (state.load(info.path, &load_error, &load_info)) {
                info.readable = true;
                info.version = load_info.source_version;
                info.tick_count = state.tick_count;
                info.checkpoint = state.checkpoint;
            }
            slots.push_back(std::move(info));
            continue;
        }

        // A crash between "rename primary -> .bak" and "rename .tmp -> primary"
        // leaves only the backup. Surface that slot so recovery is reachable.
        const std::string filename = candidate.filename().string();
        constexpr std::string_view backup_suffix = ".bak";
        if (filename.size() <= backup_suffix.size() ||
            filename.compare(filename.size() - backup_suffix.size(), backup_suffix.size(),
                             backup_suffix.data(), backup_suffix.size()) != 0) {
            continue;
        }
        std::filesystem::path primary = candidate;
        primary.replace_extension();
        if (!parse_slot_file(primary, slot) || path_exists(primary) || !seen.insert(slot).second) {
            continue;
        }
        SaveSlotInfo info;
        info.slot = slot;
        info.path = primary;
        info.backup_present = true;
        std::error_code status_code;
        info.byte_size = iterator->file_size(status_code);
        if (status_code) {
            info.byte_size = 0;
        }
        info.modified = std::filesystem::last_write_time(candidate, status_code);
        slots.push_back(std::move(info));
    }

    std::sort(slots.begin(), slots.end(),
              [](const SaveSlotInfo& left, const SaveSlotInfo& right) { return left.slot < right.slot; });
    return slots;
}

bool SaveManager::remove(u32 slot, std::string* error) {
    // Cancel queued writes for this slot: a queued save_async would otherwise
    // recreate the slot right after the files are deleted. Under the
    // arbitration gate spelling-equivalent destinations are cancelled too;
    // gate-off keeps raw path equality. A write that is already executing
    // cannot be cancelled here (its completion callback may still run);
    // flush() before remove() when that matters.
    if (writer_ != nullptr) {
        writer_->cancel_path(slot_path(slot));
    }

    const std::filesystem::path primary = slot_path(slot);
    const std::filesystem::path paths[] = {
        primary,
        save_io::backup_path(primary),
        save_io::temporary_path(primary),
        save_io::corrupt_path(primary),
    };

    bool removed = false;
    for (const std::filesystem::path& path : paths) {
        std::error_code code;
        removed = std::filesystem::remove(path, code) || removed;
        if (code && error != nullptr) {
            *error = "cannot remove '" + path.string() + "': " + code.message();
        }
    }
    return removed;
}

} // namespace whale::game
