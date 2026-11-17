#pragma once

#include "whale/core/Config.h"

#include <bit>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace whale {

// Explicit little-endian binary writer. No padding, pointers, or size_t is
// ever written; f32 goes through its bit pattern.
class BinaryWriter {
public:
    [[nodiscard]] usize size() const noexcept { return data_.size(); }
    [[nodiscard]] const std::vector<u8>& data() const noexcept { return data_; }

    void write_u8(u8 value) { data_.push_back(value); }

    void write_u16(u16 value) {
        data_.push_back(static_cast<u8>(value));
        data_.push_back(static_cast<u8>(value >> 8));
    }

    void write_u32(u32 value) {
        data_.push_back(static_cast<u8>(value));
        data_.push_back(static_cast<u8>(value >> 8));
        data_.push_back(static_cast<u8>(value >> 16));
        data_.push_back(static_cast<u8>(value >> 24));
    }

    void write_u64(u64 value) {
        write_u32(static_cast<u32>(value));
        write_u32(static_cast<u32>(value >> 32));
    }

    void write_f32(f32 value) { write_u32(std::bit_cast<u32>(value)); }

    void write_bytes(const void* bytes, usize count) {
        if (count == 0) {
            return;
        }
        const auto* source = static_cast<const u8*>(bytes);
        data_.insert(data_.end(), source, source + count);
    }

    void write_string(const std::string& value) {
        write_u32(static_cast<u32>(value.size()));
        write_bytes(value.data(), value.size());
    }

    void patch_u32(usize offset, u32 value) {
        WHALE_ASSERT(offset + 4 <= data_.size(), "patch offset out of range");
        data_[offset + 0] = static_cast<u8>(value);
        data_[offset + 1] = static_cast<u8>(value >> 8);
        data_[offset + 2] = static_cast<u8>(value >> 16);
        data_[offset + 3] = static_cast<u8>(value >> 24);
    }

private:
    std::vector<u8> data_;
};

class BinaryReader {
public:
    explicit BinaryReader(std::span<const u8> data) : data_(data) {}

    [[nodiscard]] usize offset() const noexcept { return offset_; }
    [[nodiscard]] usize remaining() const noexcept { return data_.size() - offset_; }
    [[nodiscard]] bool at_end() const noexcept { return offset_ >= data_.size(); }

    bool read_u8(u8& value) {
        if (remaining() < 1) {
            return false;
        }
        value = data_[offset_++];
        return true;
    }

    bool read_u16(u16& value) {
        if (remaining() < 2) {
            return false;
        }
        value = static_cast<u16>(data_[offset_]) | static_cast<u16>(data_[offset_ + 1] << 8);
        offset_ += 2;
        return true;
    }

    bool read_u32(u32& value) {
        if (remaining() < 4) {
            return false;
        }
        value = static_cast<u32>(data_[offset_]) | (static_cast<u32>(data_[offset_ + 1]) << 8) |
                (static_cast<u32>(data_[offset_ + 2]) << 16) | (static_cast<u32>(data_[offset_ + 3]) << 24);
        offset_ += 4;
        return true;
    }

    bool read_u64(u64& value) {
        u32 low = 0;
        u32 high = 0;
        if (!read_u32(low) || !read_u32(high)) {
            return false;
        }
        value = static_cast<u64>(low) | (static_cast<u64>(high) << 32);
        return true;
    }

    bool read_f32(f32& value) {
        u32 bits = 0;
        if (!read_u32(bits)) {
            return false;
        }
        value = std::bit_cast<f32>(bits);
        return true;
    }

    bool read_bytes(void* destination, usize count) {
        if (remaining() < count) {
            return false;
        }
        if (count != 0) {
            std::memcpy(destination, data_.data() + offset_, count);
        }
        offset_ += count;
        return true;
    }

    [[nodiscard]] std::span<const u8> take(usize count) {
        if (remaining() < count) {
            offset_ = data_.size();
            return {};
        }
        const std::span<const u8> result = data_.subspan(offset_, count);
        offset_ += count;
        return result;
    }

private:
    std::span<const u8> data_;
    usize offset_ = 0;
};

// Bulk tagged numeric arrays.


// either way": the bulk branch and the per-element branch emit/read the exact
// same little-endian u32 sequence, so this is an opt-in implementation detail
// only -- no new format and no version bump.
//
// This switch is off by default so every existing call site keeps the original
// per-element loop. It is a process-wide opt-in knob (toggle between calls,
// not during a call); the two coupled helpers below both consult it.
inline bool g_bulk_numeric_arrays_enabled = false;

inline constexpr usize kNumericArrayElementSize = sizeof(u32);

// Writes `count` little-endian u32 elements in wire order. The count field is
// owned by the caller (the scene format keeps it in the header/record layout),
// so a zero count emits no payload at all -- only the caller's count field.
// `element_at(index)` is evaluated in ascending index order on both branches.
template <typename ElementAt>
void write_numeric_array(BinaryWriter& writer, usize count, ElementAt&& element_at) {
    if (count == 0) {
        return;
    }

    // CanBulkSerialize gate: compute in 64 bits, guard the multiply and the
    // narrowing, then issue one write_bytes. The on-disk layout is unchanged.
    const u64 wide_count = static_cast<u64>(count);
    const u64 max_bytes = static_cast<u64>(std::numeric_limits<usize>::max());
    const u64 element_size = static_cast<u64>(kNumericArrayElementSize);
    if (wide_count > max_bytes / element_size) {
        WHALE_ASSERT(false, "numeric array byte size overflow");
        return;
    }
    const usize bytes = static_cast<usize>(wide_count * element_size);
    if (!g_bulk_numeric_arrays_enabled) {
        for (usize index = 0; index < count; ++index) {
            writer.write_u32(element_at(index));
        }
        return;
    }

    // Config.h static_asserts a little-endian target, so a staged u32 array
    // has the same byte order as write_u32's explicit shifts.
    std::vector<u32> staging;
    staging.reserve(count);
    for (usize index = 0; index < count; ++index) {
        staging.push_back(element_at(index));
    }
    writer.write_bytes(staging.data(), bytes);
}

// Reads `count` little-endian u32 elements in wire order and forwards each one
// to `on_element(value)`, which may reject the array. The count field is owned
// by the caller, so a zero count reads nothing more. Guards mirror the writer:
// zero-count early-out, 64-bit size with narrowing guard, strict remaining()
// check before the single read_bytes, and the untouched per-element fallback.
template <typename OnElement>
bool read_numeric_array(BinaryReader& reader, usize count, OnElement&& on_element) {
    if (count == 0) {
        return true;
    }

    const u64 wide_count = static_cast<u64>(count);
    const u64 max_bytes = static_cast<u64>(std::numeric_limits<usize>::max());
    const u64 element_size = static_cast<u64>(kNumericArrayElementSize);
    if (wide_count > max_bytes / element_size) {
        return false;
    }
    const usize bytes = static_cast<usize>(wide_count * element_size);
    if (reader.remaining() < bytes) {
        return false;
    }

    if (!g_bulk_numeric_arrays_enabled) {
        for (usize index = 0; index < count; ++index) {
            u32 value = 0;
            if (!reader.read_u32(value) || !on_element(value)) {
                return false;
            }
        }
        return true;
    }

    std::vector<u32> staging(count);
    if (!reader.read_bytes(staging.data(), bytes)) {
        return false;
    }
    for (usize index = 0; index < count; ++index) {
        if (!on_element(staging[index])) {
            return false;
        }
    }
    return true;
}

} // namespace whale
