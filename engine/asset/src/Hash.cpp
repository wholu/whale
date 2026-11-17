#include "whale/asset/Hash.h"

#include <cstdio>

namespace whale::asset {
namespace {

// FNV-1a 128-bit offset basis and prime. The prime is 2^88 + 0x13B, which lets
// the multiply be expressed with two 64x64->128 products instead of a
// compiler-specific 128-bit integer type.
constexpr u64 kOffsetHi = 0x6c62272e07bb0142ULL;
constexpr u64 kOffsetLo = 0x62b821756295c58dULL;
constexpr u64 kPrime = 0x13BULL;

void mul_u64(u64 a, u64 b, u64& lo, u64& hi) {
    const u64 a_lo = a & 0xFFFFFFFFULL;
    const u64 a_hi = a >> 32;
    const u64 b_lo = b & 0xFFFFFFFFULL;
    const u64 b_hi = b >> 32;

    const u64 p0 = a_lo * b_lo;
    const u64 p1 = a_lo * b_hi;
    const u64 p2 = a_hi * b_lo;
    const u64 p3 = a_hi * b_hi;

    const u64 mid = (p0 >> 32) + (p1 & 0xFFFFFFFFULL) + (p2 & 0xFFFFFFFFULL);
    lo = (p0 & 0xFFFFFFFFULL) | (mid << 32);
    hi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
}

} // namespace

std::string to_hex(u64 value) {
    char buffer[17];
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(value));
    return std::string(buffer);
}

std::string Hash128::hex() const {
    return to_hex(hi) + to_hex(lo);
}

Hasher::Hasher() : hi_(kOffsetHi), lo_(kOffsetLo) {}

void Hasher::multiply_prime() {
    u64 product_lo = 0;
    u64 product_hi = 0;
    mul_u64(lo_, kPrime, product_lo, product_hi);

    u64 high_product_lo = 0;
    u64 high_product_hi = 0;
    mul_u64(hi_, kPrime, high_product_lo, high_product_hi);

    // (hi << 64 | lo) * (2^88 + 0x13B), modulo 2^128:
    //   lo * 2^88  -> low << 24 into the high word (overflow is discarded)
    //   hi * 0x13B -> high_product_lo into the high word (overflow is discarded)
    const u64 shifted = lo_ << 24;
    hi_ = product_hi + high_product_lo + shifted;
    lo_ = product_lo;
}

void Hasher::update(std::span<const u8> bytes) {
    for (const u8 byte : bytes) {
        lo_ ^= static_cast<u64>(byte);
        multiply_prime();
    }
}

void Hasher::update(std::string_view text) {
    update(std::span<const u8>(reinterpret_cast<const u8*>(text.data()), text.size()));
}

void Hasher::update_u32(u32 value) {
    u8 bytes[4] = {};
    for (usize index = 0; index < 4; ++index) {
        bytes[index] = static_cast<u8>(value >> (index * 8));
    }
    update(std::span<const u8>(bytes, 4));
}

void Hasher::update_u64(u64 value) {
    u8 bytes[8] = {};
    for (usize index = 0; index < 8; ++index) {
        bytes[index] = static_cast<u8>(value >> (index * 8));
    }
    update(std::span<const u8>(bytes, 8));
}

void Hasher::update_hash(const Hash128& value) {
    update_u64(value.hi);
    update_u64(value.lo);
}

Hash128 Hasher::finish() const {
    return Hash128{hi_, lo_};
}

Hash128 hash128(std::span<const u8> bytes) {
    Hasher hasher;
    hasher.update(bytes);
    return hasher.finish();
}

Hash128 hash128(std::string_view text) {
    Hasher hasher;
    hasher.update(text);
    return hasher.finish();
}

Hash128 hash_combine(const Hash128& basis, const Hash128& value) {
    Hasher hasher;
    hasher.update_hash(basis);
    hasher.update_hash(value);
    return hasher.finish();
}

} // namespace whale::asset
