#pragma once

#include "whale/asset/Hash.h"
#include "whale/core/FormatMagic.h"

#include <array>

#include <span>
#include <string>
#include <vector>

namespace whale::asset {

// WHALED delta product.
//
// A delta product stores the bytes of a new product as a single zstd frame whose
// prefix dictionary is the complete previous product. That is the same
// "compression with prefix" construction Godot uses for PCK delta patches: the
// old blob is not embedded, so the decoder must already have the exact base
// bytes. The header records the base hash so a mismatched base is rejected
// before the frame is decoded.
//
// Layout (little-endian, 64-byte header):
//   0  magic[4]        "WHALED"
//   4  version         u8, 1
//   5  method          u8, 1 = zstd with base prefix
//   6  flags           u16, zero
//   8  base_size       u64
//  16  raw_size        u64 (size after applying the delta)
//  24  base_hash       Hash128 (hi then lo)
//  40  payload_size    u64
//  48  reserved0       u64, zero
//  56  reserved1       u64, zero
//
// The payload is a zstd frame with the content-size and checksum flags set.
// Padding and reserved bytes are zero, so encoding is deterministic.

inline constexpr std::array<u8, 4> kDeltaMagic = format::magic_bytes<4>(format::kDelta);
inline constexpr u8 kDeltaVersion = 1;
inline constexpr u8 kDeltaMethodZstdPrefix = 1;
inline constexpr u32 kDeltaHeaderSize = 64;
inline constexpr u64 kDeltaMaxSize = 1ULL << 31;

struct DeltaInfo {
    u8 method = kDeltaMethodZstdPrefix;
    u64 base_size = 0;
    u64 raw_size = 0;
    Hash128 base_hash;
    u64 payload_size = 0;
};

// Parses and validates the fixed header. payload_size must match the remaining
// byte count exactly.
[[nodiscard]] bool parse_delta_header(std::span<const u8> delta, DeltaInfo& info,
                                      std::string* error = nullptr);

// Builds a delta from old bytes to new bytes. `level` is a zstd level in
// [1, 19]. Deterministic for a pinned zstd build.
[[nodiscard]] bool make_delta(std::span<const u8> old_bytes, std::span<const u8> new_bytes, i32 level,
                              std::vector<u8>& delta, std::string* error = nullptr);

// Applies a delta to the exact base bytes it was built from. The base hash and
// the decoded size are verified, but the caller remains responsible for
// checking the product hash recorded by the container.
[[nodiscard]] bool apply_delta(std::span<const u8> old_bytes, std::span<const u8> delta,
                               std::vector<u8>& new_bytes, std::string* error = nullptr);

} // namespace whale::asset
