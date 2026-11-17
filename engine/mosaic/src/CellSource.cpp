#include "whale/mosaic/Mosaic.h"

#include "whale/core/AtomicFile.h"

#include <algorithm>
#include <fstream>
#include <span>
#include <system_error>
#include <utility>

namespace whale {

// ---------------------------------------------------------------------------
// InMemoryCellSource
// ---------------------------------------------------------------------------

void InMemoryCellSource::set_cell(const CellCoord& cell, std::vector<u8> bytes) {
    std::lock_guard lock(mutex_);
    cells_[cell] = std::move(bytes);
}

bool InMemoryCellSource::has_cell(const CellCoord& cell) const {
    std::lock_guard lock(mutex_);
    return cells_.find(cell) != cells_.end();
}

std::vector<u8> InMemoryCellSource::cell_bytes(const CellCoord& cell) const {
    std::lock_guard lock(mutex_);
    const auto found = cells_.find(cell);
    return found == cells_.end() ? std::vector<u8>{} : found->second;
}

usize InMemoryCellSource::cell_count() const {
    std::lock_guard lock(mutex_);
    return cells_.size();
}

CellReadResult InMemoryCellSource::read(const CellCoord& cell) {
    std::lock_guard lock(mutex_);
    CellReadResult result;
    if (fail_reads_.load()) {
        result.status = CellReadStatus::Error;
        result.error = "memory cell source read failure was requested";
        return result;
    }
    const auto found = cells_.find(cell);
    if (found == cells_.end()) {
        result.status = CellReadStatus::Missing;
        return result;
    }
    result.status = CellReadStatus::Ok;
    result.bytes = found->second;
    return result;
}

bool InMemoryCellSource::write(const CellCoord& cell, std::span<const u8> bytes, std::string* error) {
    std::lock_guard lock(mutex_);
    if (fail_writes_.load()) {
        if (error != nullptr) {
            *error = "memory cell source write failure was requested";
        }
        return false;
    }
    cells_[cell].assign(bytes.begin(), bytes.end());
    return true;
}

// ---------------------------------------------------------------------------
// DirectoryCellSource
// ---------------------------------------------------------------------------

DirectoryCellSource::DirectoryCellSource(std::filesystem::path root, std::string extension)
    : root_(std::move(root)), extension_(std::move(extension)) {
    if (!extension_.empty() && extension_.front() != '.') {
        extension_.insert(extension_.begin(), '.');
    }
}

std::filesystem::path DirectoryCellSource::cell_path(const CellCoord& cell) const {
    std::string name = "cell_";
    name += std::to_string(cell.x);
    name += '_';
    name += std::to_string(cell.z);
    name += extension_;
    return root_ / name;
}

CellReadResult DirectoryCellSource::read(const CellCoord& cell) {
    std::lock_guard lock(mutex_);
    CellReadResult result;
    const std::filesystem::path path = cell_path(cell);

    std::error_code status_error;
    const std::filesystem::file_status status = std::filesystem::status(path, status_error);
    if (status_error || !std::filesystem::exists(status)) {
        result.status = CellReadStatus::Missing;
        return result;
    }

    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        result.status = CellReadStatus::Error;
        result.error = "could not open cell file " + path.string();
        return result;
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        result.status = CellReadStatus::Error;
        result.error = "could not size cell file " + path.string();
        return result;
    }
    file.seekg(0, std::ios::beg);
    result.bytes.resize(static_cast<usize>(size));
    if (size > 0) {
        file.read(reinterpret_cast<char*>(result.bytes.data()), size);
        if (!file) {
            result.status = CellReadStatus::Error;
            result.error = "short read from cell file " + path.string();
            result.bytes.clear();
            return result;
        }
    }
    result.status = CellReadStatus::Ok;
    return result;
}

bool DirectoryCellSource::write(const CellCoord& cell, std::span<const u8> bytes, std::string* error) {
    std::lock_guard lock(mutex_);
    // Publish atomically: the helper creates the directory, writes and flushes a sibling, then
    // replaces the cell file in one primitive. A crash never leaves a missing or half-written
    // cell.
    return whale::core::write_file_atomic(cell_path(cell), bytes, error);
}

} // namespace whale
