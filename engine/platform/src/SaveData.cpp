#include "whale/platform/SaveData.h"

#include "whale/core/AtomicFile.h"
#include "whale/platform/Console.h"

#include <cstring>
#include <fstream>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace whale::platform {
namespace {

constexpr u32 kSaveMagic = 0x454C4E53u; // "WHALES" in little-endian byte order.
constexpr u16 kSaveVersion = 1;
constexpr usize kSaveHeaderSize = 20;

constexpr usize kMagicOffset = 0;
constexpr usize kVersionOffset = 4;
constexpr usize kSlotOffset = 8;
constexpr usize kSizeOffset = 12;
constexpr usize kCrcOffset = 16;

void put_u16(u8* out, u16 value) {
    out[0] = static_cast<u8>(value & 0xFFu);
    out[1] = static_cast<u8>((value >> 8u) & 0xFFu);
}

void put_u32(u8* out, u32 value) {
    out[0] = static_cast<u8>(value & 0xFFu);
    out[1] = static_cast<u8>((value >> 8u) & 0xFFu);
    out[2] = static_cast<u8>((value >> 16u) & 0xFFu);
    out[3] = static_cast<u8>((value >> 24u) & 0xFFu);
}

[[nodiscard]] u16 get_u16(const u8* in) {
    return static_cast<u16>(in[0]) | (static_cast<u16>(in[1]) << 8u);
}

[[nodiscard]] u32 get_u32(const u8* in) {
    return static_cast<u32>(in[0]) | (static_cast<u32>(in[1]) << 8u) | (static_cast<u32>(in[2]) << 16u) |
           (static_cast<u32>(in[3]) << 24u);
}

// IEEE 802.3 CRC-32, computed over the payload only.
[[nodiscard]] u32 crc32(std::span<const u8> data) {
    u32 crc = 0xFFFFFFFFu;
    for (const u8 byte : data) {
        crc ^= static_cast<u32>(byte);
        for (int bit = 0; bit < 8; ++bit) {
            const u32 mask = 0u - (crc & 1u);
            crc = (crc >> 1u) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

[[nodiscard]] SaveStatus map_console_status(ConsoleStatus status) {
    switch (status) {
    case ConsoleStatus::Ok:
        return SaveStatus::Ok;
    case ConsoleStatus::NotFound:
        return SaveStatus::NotFound;
    case ConsoleStatus::NoSpace:
        return SaveStatus::NoSpace;
    case ConsoleStatus::Denied:
    case ConsoleStatus::SignedOut:
        return SaveStatus::Denied;
    case ConsoleStatus::Corrupt:
        return SaveStatus::Corrupt;
    case ConsoleStatus::InvalidArgument:
        return SaveStatus::InvalidArgument;
    case ConsoleStatus::BufferTooSmall:
        return SaveStatus::BufferTooSmall;
    case ConsoleStatus::Unsupported:
    case ConsoleStatus::NotInitialized:
    case ConsoleStatus::Offline:
    case ConsoleStatus::Busy:
        return SaveStatus::Unsupported;
    }
    return SaveStatus::Unsupported;
}

// Forwards to a registered console adapter. The adapter owns durability,
// quotas, and certification storage; this class only maps the public tables.
class ConsoleSaveStorage final : public SaveStorage {
public:
    [[nodiscard]] SaveInfo info() const override {
        ConsoleStorageInfo console_info{};
        if (Console::storage_info(console_info) != ConsoleStatus::Ok) {
            return {};
        }
        return SaveInfo{
            .used_bytes = console_info.used_bytes,
            .quota_bytes = console_info.quota_bytes,
            .slot_count = console_info.slot_count,
        };
    }

    [[nodiscard]] SaveStatus read(u32 slot, std::span<u8> out, usize& bytes_read) override {
        usize read = 0;
        const ConsoleStatus status = Console::storage_read(slot, out.data(), out.size(), read);
        if (status == ConsoleStatus::Ok) {
            bytes_read = read;
        }
        return map_console_status(status);
    }

    [[nodiscard]] SaveStatus write(u32 slot, std::span<const u8> bytes) override {
        return map_console_status(Console::storage_write(slot, bytes.data(), bytes.size()));
    }

    [[nodiscard]] SaveStatus remove(u32 slot) override {
        return map_console_status(Console::storage_remove(slot));
    }
};

} // namespace

FileSaveStorage::FileSaveStorage(SaveStorageOptions options) : options_(std::move(options)) {
    if (options_.root.empty() || options_.slot_count == 0) {
        return;
    }
    std::error_code error;
    std::filesystem::create_directories(options_.root, error);
    ready_ = !error && std::filesystem::is_directory(options_.root, error);
}

bool FileSaveStorage::ready() const noexcept {
    return ready_;
}

std::filesystem::path FileSaveStorage::slot_path(u32 slot) const {
    return options_.root / ("slot_" + std::to_string(slot) + ".whalesave");
}

u64 FileSaveStorage::slot_size(u32 slot) const {
    std::error_code error;
    const u64 size = std::filesystem::file_size(slot_path(slot), error);
    return error ? 0 : size;
}

SaveInfo FileSaveStorage::info() const {
    SaveInfo result{
        .used_bytes = 0,
        .quota_bytes = options_.quota_bytes,
        .slot_count = options_.slot_count,
    };
    for (u32 slot = 0; slot < options_.slot_count; ++slot) {
        result.used_bytes += slot_size(slot);
    }
    return result;
}

SaveStatus FileSaveStorage::read(u32 slot, std::span<u8> out, usize& bytes_read) {
    if (!ready_) {
        return SaveStatus::Denied;
    }
    if (slot >= options_.slot_count) {
        return SaveStatus::InvalidArgument;
    }

    std::ifstream file(slot_path(slot), std::ios::binary);
    if (!file) {
        return SaveStatus::NotFound;
    }

    u8 header[kSaveHeaderSize]{};
    file.read(reinterpret_cast<char*>(header), static_cast<std::streamsize>(kSaveHeaderSize));
    if (file.gcount() != static_cast<std::streamsize>(kSaveHeaderSize)) {
        return SaveStatus::Corrupt;
    }
    if (get_u32(header + kMagicOffset) != kSaveMagic || get_u16(header + kVersionOffset) != kSaveVersion ||
        get_u32(header + kSlotOffset) != slot) {
        return SaveStatus::Corrupt;
    }

    const u32 payload_size = get_u32(header + kSizeOffset);
    if (payload_size > out.size()) {
        return SaveStatus::BufferTooSmall;
    }

    file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(payload_size));
    if (payload_size != 0 && file.gcount() != static_cast<std::streamsize>(payload_size)) {
        return SaveStatus::Corrupt;
    }
    if (crc32(out.first(payload_size)) != get_u32(header + kCrcOffset)) {
        return SaveStatus::Corrupt;
    }

    bytes_read = payload_size;
    return SaveStatus::Ok;
}

SaveStatus FileSaveStorage::write(u32 slot, std::span<const u8> bytes) {
    if (!ready_) {
        return SaveStatus::Denied;
    }
    if (slot >= options_.slot_count) {
        return SaveStatus::InvalidArgument;
    }
    if (bytes.size() > 0xFFFFFFFFu) {
        return SaveStatus::InvalidArgument;
    }

    const u64 new_slot_size = kSaveHeaderSize + static_cast<u64>(bytes.size());
    const u64 used = info().used_bytes;
    const u64 old_slot_size = slot_size(slot);
    if (used - old_slot_size + new_slot_size > options_.quota_bytes) {
        return SaveStatus::NoSpace;
    }

    const std::filesystem::path destination = slot_path(slot);

    u8 header[kSaveHeaderSize]{};
    put_u32(header + kMagicOffset, kSaveMagic);
    put_u16(header + kVersionOffset, kSaveVersion);
    put_u16(header + kVersionOffset + 2, 0);
    put_u32(header + kSlotOffset, slot);
    put_u32(header + kSizeOffset, static_cast<u32>(bytes.size()));
    put_u32(header + kCrcOffset, crc32(bytes));

    // One contiguous payload so the shared helper can flush and replace the slot in one
    // primitive; the fixed `.tmp` name allowed two writers to clobber each other.
    std::vector<u8> payload(kSaveHeaderSize + bytes.size());
    std::memcpy(payload.data(), header, kSaveHeaderSize);
    if (!bytes.empty()) {
        std::memcpy(payload.data() + kSaveHeaderSize, bytes.data(), bytes.size());
    }
    if (!whale::core::write_file_atomic(destination, payload, nullptr)) {
        return SaveStatus::IoError;
    }
    return SaveStatus::Ok;
}

SaveStatus FileSaveStorage::remove(u32 slot) {
    if (!ready_) {
        return SaveStatus::Denied;
    }
    if (slot >= options_.slot_count) {
        return SaveStatus::InvalidArgument;
    }
    std::error_code error;
    if (!std::filesystem::exists(slot_path(slot), error)) {
        return SaveStatus::NotFound;
    }
    std::filesystem::remove(slot_path(slot), error);
    return error ? SaveStatus::IoError : SaveStatus::Ok;
}

std::unique_ptr<SaveStorage> make_console_save_storage() {
    if (!console_adapter_registered()) {
        return nullptr;
    }
    return std::make_unique<ConsoleSaveStorage>();
}

} // namespace whale::platform
