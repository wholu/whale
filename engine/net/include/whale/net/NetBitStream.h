#pragma once

#include "whale/core/Config.h"

#include <span>
#include <utility>
#include <vector>

namespace whale::net {

// Explicit little-endian stream. Every reader validates bounds and reports a
// sticky error flag; callers inspect at_end() so trailing bytes are rejected.
class BitWriter {
public:
    [[nodiscard]] usize size() const noexcept { return data_.size(); }
    [[nodiscard]] bool empty() const noexcept { return data_.empty(); }
    [[nodiscard]] const std::vector<u8>& data() const noexcept { return data_; }
    [[nodiscard]] std::vector<u8> take() { return std::move(data_); }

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

    void write_i16(i16 value) { write_u16(static_cast<u16>(value)); }
    void write_i32(i32 value) { write_u32(static_cast<u32>(value)); }

    // Unsigned LEB128. The writer always emits the canonical shortest form.
    void write_varint(u32 value) {
        while (value >= 0x80u) {
            data_.push_back(static_cast<u8>((value & 0x7Fu) | 0x80u));
            value >>= 7u;
        }
        data_.push_back(static_cast<u8>(value));
    }

    void write_varint64(u64 value) {
        while (value >= 0x80u) {
            data_.push_back(static_cast<u8>((value & 0x7Fu) | 0x80u));
            value >>= 7u;
        }
        data_.push_back(static_cast<u8>(value));
    }

    void write_bytes(std::span<const u8> bytes) {
        data_.insert(data_.end(), bytes.begin(), bytes.end());
    }

    void write_bytes(const void* bytes, usize count) {
        const auto* source = static_cast<const u8*>(bytes);
        data_.insert(data_.end(), source, source + count);
    }

    void clear() noexcept { data_.clear(); }

private:
    std::vector<u8> data_;
};

class BitReader {
public:
    explicit BitReader(std::span<const u8> data) : data_(data) {}

    [[nodiscard]] usize offset() const noexcept { return offset_; }
    [[nodiscard]] usize remaining() const noexcept { return data_.size() - offset_; }
    [[nodiscard]] bool at_end() const noexcept { return offset_ >= data_.size(); }
    [[nodiscard]] bool ok() const noexcept { return ok_; }
    void fail() noexcept { ok_ = false; }

    bool read_u8(u8& value) {
        if (!require(1)) {
            return false;
        }
        value = data_[offset_++];
        return true;
    }

    bool read_u16(u16& value) {
        if (!require(2)) {
            return false;
        }
        value = static_cast<u16>(data_[offset_]) |
                static_cast<u16>(static_cast<u16>(data_[offset_ + 1]) << 8);
        offset_ += 2;
        return true;
    }

    bool read_u32(u32& value) {
        if (!require(4)) {
            return false;
        }
        value = static_cast<u32>(data_[offset_]) |
                (static_cast<u32>(data_[offset_ + 1]) << 8) |
                (static_cast<u32>(data_[offset_ + 2]) << 16) |
                (static_cast<u32>(data_[offset_ + 3]) << 24);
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

    bool read_i16(i16& value) {
        u16 raw = 0;
        if (!read_u16(raw)) {
            return false;
        }
        value = static_cast<i16>(raw);
        return true;
    }

    bool read_i32(i32& value) {
        u32 raw = 0;
        if (!read_u32(raw)) {
            return false;
        }
        value = static_cast<i32>(raw);
        return true;
    }

    bool read_varint(u32& value) {
        u32 result = 0;
        for (u32 shift = 0; shift < 35; shift += 7) {
            u8 byte = 0;
            if (!read_u8(byte)) {
                return false;
            }
            if (shift == 28 && (byte & 0xF0u) != 0u) {
                fail();
                return false;
            }
            result |= static_cast<u32>(byte & 0x7Fu) << shift;
            if ((byte & 0x80u) == 0u) {
                value = result;
                return true;
            }
        }
        fail();
        return false;
    }

    bool read_varint64(u64& value) {
        u64 result = 0;
        for (u32 shift = 0; shift < 70; shift += 7) {
            u8 byte = 0;
            if (!read_u8(byte)) {
                return false;
            }
            if (shift == 63 && byte > 1u) {
                fail();
                return false;
            }
            result |= static_cast<u64>(byte & 0x7Fu) << shift;
            if ((byte & 0x80u) == 0u) {
                value = result;
                return true;
            }
        }
        fail();
        return false;
    }

    bool read_bytes(std::span<u8> destination) {
        if (!require(destination.size())) {
            return false;
        }
        for (usize index = 0; index < destination.size(); ++index) {
            destination[index] = data_[offset_ + index];
        }
        offset_ += destination.size();
        return true;
    }

    [[nodiscard]] std::span<const u8> take(usize count) {
        if (!require(count)) {
            return {};
        }
        const std::span<const u8> result = data_.subspan(offset_, count);
        offset_ += count;
        return result;
    }

private:
    bool require(usize count) {
        if (!ok_ || remaining() < count) {
            ok_ = false;
            return false;
        }
        return true;
    }

    std::span<const u8> data_;
    usize offset_ = 0;
    bool ok_ = true;
};

} // namespace whale::net
