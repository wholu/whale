#include "whale/asset/FileWatcher.h"

#include <fstream>
#include <utility>

namespace whale::asset {
namespace {

bool read_file(const std::filesystem::path& path, std::vector<u8>& bytes) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        return false;
    }
    file.seekg(0, std::ios::beg);
    bytes.resize(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
        if (!file) {
            return false;
        }
    }
    return true;
}

} // namespace

FileWatcher::FileWatcher(FileWatcherConfig config) : config_(config) {}

std::string FileWatcher::normalize(const std::filesystem::path& path) {
    std::error_code code;
    std::filesystem::path absolute = std::filesystem::absolute(path, code);
    if (code) {
        absolute = path;
    }
    return absolute.lexically_normal().generic_string();
}

void FileWatcher::watch(const std::filesystem::path& path) {
    // try_emplace keeps an existing baseline. Re-watching a file must not hide
    // a modification that has not been polled yet.
    const auto [iterator, inserted] = entries_.try_emplace(normalize(path));
    if (!inserted) {
        return;
    }

    Entry& entry = iterator->second;
    const std::filesystem::path resolved(iterator->first);

    std::error_code code;
    if (!std::filesystem::is_regular_file(resolved, code) || code) {
        return; // Missing files are watched and reported as Added when they appear.
    }

    const std::filesystem::file_time_type mtime = std::filesystem::last_write_time(resolved, code);
    if (code) {
        return;
    }
    const u64 size = static_cast<u64>(std::filesystem::file_size(resolved, code));
    if (code) {
        return;
    }

    entry.exists = true;
    entry.mtime = mtime;
    entry.size = size;

    std::vector<u8> bytes;
    if (!read_file(resolved, bytes)) {
        entry.dirty = true; // Retry on the next poll.
        return;
    }

    entry.has_hash = true;
    entry.dirty = false;
    entry.hash = hash128(bytes);
}

void FileWatcher::unwatch(const std::filesystem::path& path) {
    entries_.erase(normalize(path));
}

void FileWatcher::clear() {
    entries_.clear();
}

void FileWatcher::invalidate(const std::filesystem::path& path) {
    const auto found = entries_.find(normalize(path));
    if (found != entries_.end()) {
        found->second.dirty = true;
    }
}

bool FileWatcher::watching(const std::filesystem::path& path) const {
    return entries_.find(normalize(path)) != entries_.end();
}

std::size_t FileWatcher::watched_count() const {
    return entries_.size();
}

std::vector<FileChange> FileWatcher::poll() {
    std::vector<FileChange> changes;

    for (auto& [key, entry] : entries_) {
        const std::filesystem::path path(key);

        std::error_code code;
        const bool exists = std::filesystem::is_regular_file(path, code) && !code;
        if (!exists) {
            if (entry.exists) {
                entry.exists = false;
                entry.has_hash = false;
                entry.dirty = false;
                entry.size = 0;
                changes.push_back(FileChange{path, FileChangeKind::Removed, Hash128{}});
            }
            continue;
        }

        const std::filesystem::file_time_type mtime = std::filesystem::last_write_time(path, code);
        if (code) {
            continue;
        }
        const u64 size = static_cast<u64>(std::filesystem::file_size(path, code));
        if (code) {
            continue;
        }

        const bool metadata_changed =
            !entry.exists || !entry.has_hash || entry.dirty || mtime != entry.mtime || size != entry.size;
        if (!metadata_changed && !config_.hash_every_poll) {
            continue;
        }

        std::vector<u8> bytes;
        if (!read_file(path, bytes)) {
            entry.dirty = true;
            continue;
        }

        const Hash128 hash = hash128(bytes);
        const bool had_content = entry.exists && entry.has_hash;
        const bool content_changed = !had_content || hash != entry.hash;
        const bool was_present = entry.exists;

        entry.exists = true;
        entry.has_hash = true;
        entry.dirty = false;
        entry.mtime = mtime;
        entry.size = size;
        entry.hash = hash;

        if (content_changed) {
            changes.push_back(
                FileChange{path, was_present ? FileChangeKind::Modified : FileChangeKind::Added, hash});
        }
    }

    return changes;
}

} // namespace whale::asset
