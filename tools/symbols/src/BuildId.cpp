#include "whale/symbols/BuildId.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace whale::symbols {
namespace {

[[nodiscard]] u16 read_u16(const std::vector<u8>& bytes, usize offset, bool big_endian) {
    if (offset + 2 > bytes.size()) {
        return 0;
    }
    if (big_endian) {
        return static_cast<u16>((bytes[offset] << 8) | bytes[offset + 1]);
    }
    return static_cast<u16>(bytes[offset] | (bytes[offset + 1] << 8));
}

[[nodiscard]] u32 read_u32(const std::vector<u8>& bytes, usize offset, bool big_endian) {
    if (offset + 4 > bytes.size()) {
        return 0;
    }
    if (big_endian) {
        return (static_cast<u32>(bytes[offset]) << 24) |
               (static_cast<u32>(bytes[offset + 1]) << 16) |
               (static_cast<u32>(bytes[offset + 2]) << 8) |
               static_cast<u32>(bytes[offset + 3]);
    }
    return static_cast<u32>(bytes[offset]) |
           (static_cast<u32>(bytes[offset + 1]) << 8) |
           (static_cast<u32>(bytes[offset + 2]) << 16) |
           (static_cast<u32>(bytes[offset + 3]) << 24);
}

[[nodiscard]] u64 read_u64(const std::vector<u8>& bytes, usize offset, bool big_endian) {
    if (offset + 8 > bytes.size()) {
        return 0;
    }
    u64 value = 0;
    if (big_endian) {
        for (int index = 0; index < 8; ++index) {
            value = (value << 8) | bytes[offset + static_cast<usize>(index)];
        }
    } else {
        for (int index = 7; index >= 0; --index) {
            value = (value << 8) | bytes[offset + static_cast<usize>(index)];
        }
    }
    return value;
}

[[nodiscard]] std::string hex_encode(std::span<const u8> bytes) {
    static constexpr char kDigits[] = "0123456789ABCDEF";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (const u8 byte : bytes) {
        result.push_back(kDigits[byte >> 4]);
        result.push_back(kDigits[byte & 0x0F]);
    }
    return result;
}

[[nodiscard]] bool read_file(const std::string& path,
                             std::vector<u8>& bytes,
                             std::string& error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        error = "failed to open " + path;
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        error = "failed to size " + path;
        return false;
    }
    file.seekg(0, std::ios::beg);
    bytes.resize(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
        if (!file) {
            error = "failed to read " + path;
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool elf_build_id(const std::vector<u8>& bytes, std::string& id) {
    if (bytes.size() < 52 || bytes[0] != 0x7F || bytes[1] != 'E' || bytes[2] != 'L' ||
        bytes[3] != 'F') {
        return false;
    }
    const u8 elf_class = bytes[4];
    const bool big_endian = bytes[5] == 2;
    const bool is_64 = elf_class == 2;
    if (!is_64 && elf_class != 1) {
        return false;
    }
    const u64 phoff = is_64 ? read_u64(bytes, 32, big_endian) : read_u32(bytes, 28, big_endian);
    const u16 phentsize = is_64 ? read_u16(bytes, 54, big_endian) : read_u16(bytes, 42, big_endian);
    const u16 phnum = is_64 ? read_u16(bytes, 56, big_endian) : read_u16(bytes, 44, big_endian);
    if (phentsize == 0) {
        return false;
    }
    for (u16 index = 0; index < phnum; ++index) {
        const u64 entry = phoff + static_cast<u64>(index) * phentsize;
        if (entry + phentsize > bytes.size()) {
            break;
        }
        const usize offset = static_cast<usize>(entry);
        const u32 type = read_u32(bytes, offset, big_endian);
        if (type != 4) { // PT_NOTE
            continue;
        }
        const u64 note_offset = is_64 ? read_u64(bytes, offset + 8, big_endian)
                                      : read_u32(bytes, offset + 4, big_endian);
        const u64 note_size = is_64 ? read_u64(bytes, offset + 32, big_endian)
                                    : read_u32(bytes, offset + 16, big_endian);
        if (note_offset + note_size > bytes.size()) {
            continue;
        }
        usize note = static_cast<usize>(note_offset);
        const usize end = static_cast<usize>(note_offset + note_size);
        while (note + 12 <= end) {
            const u32 name_size = read_u32(bytes, note, big_endian);
            const u32 desc_size = read_u32(bytes, note + 4, big_endian);
            const u32 note_type = read_u32(bytes, note + 8, big_endian);
            const usize name_start = note + 12;
            const usize desc_start = name_start + ((static_cast<usize>(name_size) + 3) & ~static_cast<usize>(3));
            const usize next = desc_start + ((static_cast<usize>(desc_size) + 3) & ~static_cast<usize>(3));
            if (desc_start + desc_size > end || next > end) {
                break;
            }
            const std::string_view name(reinterpret_cast<const char*>(bytes.data() + name_start),
                                        name_size);
            if (note_type == 3 && name.starts_with("GNU")) {
                id = hex_encode(std::span<const u8>(bytes.data() + desc_start, desc_size));
                return !id.empty();
            }
            note = next;
        }
    }
    return false;
}

[[nodiscard]] bool macho_uuid(const std::vector<u8>& bytes, std::string& id) {
    if (bytes.size() < 28) {
        return false;
    }
    const u32 magic = read_u32(bytes, 0, false);
    const bool swapped = magic == 0xCFFAEDFE || magic == 0xCEFAEDFE;
    const bool is_64 = magic == 0xFEEDFACF || magic == 0xCFFAEDFE;
    if (magic != 0xFEEDFACF && magic != 0xCFFAEDFE && magic != 0xFEEDFACE &&
        magic != 0xCEFAEDFE) {
        return false;
    }
    const u32 ncmds = read_u32(bytes, 16, swapped);
    const usize header_size = is_64 ? 32 : 28;
    usize offset = header_size;
    for (u32 index = 0; index < ncmds; ++index) {
        if (offset + 8 > bytes.size()) {
            break;
        }
        const u32 command = read_u32(bytes, offset, swapped);
        const u32 command_size = read_u32(bytes, offset + 4, swapped);
        if (command_size < 8 || offset + command_size > bytes.size()) {
            break;
        }
        if (command == 0x1B && command_size >= 24) { // LC_UUID
            id = hex_encode(std::span<const u8>(bytes.data() + offset + 8, 16));
            return true;
        }
        offset += command_size;
    }
    return false;
}

} // namespace

std::string content_id(std::span<const u8> bytes) {
    u64 high = 0xCBF29CE484222325ull;
    u64 low = 0x9E3779B97F4A7C15ull;
    static constexpr u64 kPrimeHigh = 0x100000001B3ull;
    static constexpr u64 kPrimeLow = 0x9E3779B97F4A7C15ull;
    for (const u8 byte : bytes) {
        low ^= byte;
        low *= kPrimeLow;
        high ^= static_cast<u64>(byte) + (low >> 32);
        high *= kPrimeHigh;
    }
    return std::format("{:016X}{:016X}", high, low);
}

bool read_native_build_id(const std::string& path, NativeBuildId& id, std::string& error) {
    std::vector<u8> bytes;
    if (!read_file(path, bytes, error)) {
        return false;
    }
    if (elf_build_id(bytes, id.value)) {
        id.kind = "elf";
        return true;
    }
    if (macho_uuid(bytes, id.value)) {
        id.kind = "macho";
        return true;
    }
    id.kind = "content";
    id.value = content_id(bytes);
    return true;
}

bool parse_pdb_summary(std::string_view text, std::string& guid, u32& age) {
    const usize guid_marker = text.find("GUID: {");
    if (guid_marker == std::string_view::npos) {
        return false;
    }
    const usize guid_start = guid_marker + 7;
    const usize guid_end = text.find('}', guid_start);
    if (guid_end == std::string_view::npos || guid_end - guid_start != 36) {
        return false;
    }
    guid = std::string(text.substr(guid_start, 36));

    const usize age_marker = text.find("Age: ", guid_end);
    if (age_marker == std::string_view::npos) {
        return false;
    }
    usize position = age_marker + 5;
    u32 parsed = 0;
    bool saw_digit = false;
    while (position < text.size() && text[position] >= '0' && text[position] <= '9') {
        saw_digit = true;
        parsed = parsed * 10 + static_cast<u32>(text[position] - '0');
        ++position;
    }
    if (!saw_digit) {
        return false;
    }
    age = parsed;
    return true;
}

} // namespace whale::symbols
