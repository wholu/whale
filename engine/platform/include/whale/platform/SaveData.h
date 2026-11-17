#pragma once

#include "whale/core/Config.h"

#include <filesystem>
#include <memory>
#include <span>

namespace whale::platform {

enum class SaveStatus : u8 {
    Ok = 0,
    NotFound,
    Corrupt,
    NoSpace,
    Denied,
    Unsupported,
    InvalidArgument,
    BufferTooSmall,
    IoError,
};

struct SaveInfo {
    u64 used_bytes = 0;
    u64 quota_bytes = 0;
    u32 slot_count = 0;
};

// Fixed-slot save storage shared by the runtime and the certification save/load
// flow. The interface is deliberately tiny: M27/G6 own versioning, migration,
// cloud conflict resolution, and asynchronous writes. This is the P4 stub seam.
class SaveStorage {
public:
    virtual ~SaveStorage() = default;

    [[nodiscard]] virtual SaveInfo info() const = 0;
    [[nodiscard]] virtual SaveStatus read(u32 slot, std::span<u8> out, usize& bytes_read) = 0;
    [[nodiscard]] virtual SaveStatus write(u32 slot, std::span<const u8> bytes) = 0;
    [[nodiscard]] virtual SaveStatus remove(u32 slot) = 0;
};

struct SaveStorageOptions {
    std::filesystem::path root;
    u64 quota_bytes = 64u * 1024u * 1024u;
    u32 slot_count = 4;
};

// Desktop backend: one `<root>/slot_NN.whalesave` file per slot. A write stages
// through `slot_NN.whalesave.tmp`, flushes, and atomically replaces the previous
// slot, so a crash can lose the newest save but never the previous one. Each
// file carries a 20-byte header (magic, format version, slot, payload size,
// CRC-32) that rejects truncated or corrupted payloads.
class FileSaveStorage final : public SaveStorage {
public:
    explicit FileSaveStorage(SaveStorageOptions options);

    [[nodiscard]] bool ready() const noexcept;
    [[nodiscard]] SaveInfo info() const override;
    [[nodiscard]] SaveStatus read(u32 slot, std::span<u8> out, usize& bytes_read) override;
    [[nodiscard]] SaveStatus write(u32 slot, std::span<const u8> bytes) override;
    [[nodiscard]] SaveStatus remove(u32 slot) override;

private:
    [[nodiscard]] std::filesystem::path slot_path(u32 slot) const;
    [[nodiscard]] u64 slot_size(u32 slot) const;

    SaveStorageOptions options_;
    bool ready_ = false;
};

// Adapter-backed storage for a build that registered a console adapter. Returns
// null on desktop (or when the adapter does not expose storage), so callers can
// fall back to FileSaveStorage without branching on platform strings.
[[nodiscard]] std::unique_ptr<SaveStorage> make_console_save_storage();

} // namespace whale::platform
