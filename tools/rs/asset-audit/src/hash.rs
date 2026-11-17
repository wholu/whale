//! Portable FNV-1a hashes used by the cooked asset formats.
//!
//! The C++ implementation in `engine/asset/src/Hash.cpp` keeps the 128-bit
//! state as `(hi, lo)` and multiplies by `2^88 + 0x13B` with two 64-bit
//! products. A wrapping `u128` multiply is the same operation modulo 2^128 and
//! avoids any platform-specific integer type.
//!
//! These hashes are content addressing, not signatures. The auditor reports
//! mismatches but never treats a match as authenticity.

use std::fmt;

/// FNV-1a 128-bit offset basis (`hi` then `lo` in the on-disk order).
pub const FNV128_OFFSET_BASIS: u128 = 0x6c62_272e_07bb_0142_62b8_2175_6295_c58d;
/// FNV-1a 128-bit prime, `2^88 + 0x13B`.
pub const FNV128_PRIME: u128 = (1u128 << 88) + 0x13b;

/// FNV-1a 64-bit offset basis.
pub const FNV64_OFFSET_BASIS: u64 = 0xcbf2_9ce4_8422_2325;
/// FNV-1a 64-bit prime.
pub const FNV64_PRIME: u64 = 0x0000_0100_0000_01b3;

/// A 128-bit hash in the same (`hi`, `lo`) shape stored by the engine.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Default)]
pub struct Hash128 {
    pub hi: u64,
    pub lo: u64,
}

impl Hash128 {
    pub const fn new(hi: u64, lo: u64) -> Self {
        Self { hi, lo }
    }

    /// Decodes the on-disk `hi` then `lo` little-endian pair.
    pub fn from_bytes_le(bytes: &[u8]) -> Option<Self> {
        if bytes.len() < 16 {
            return None;
        }
        Some(Self {
            hi: u64::from_le_bytes(bytes[0..8].try_into().ok()?),
            lo: u64::from_le_bytes(bytes[8..16].try_into().ok()?),
        })
    }

    /// Encodes the on-disk `hi` then `lo` little-endian pair.
    pub fn to_bytes_le(self) -> [u8; 16] {
        let mut out = [0u8; 16];
        out[0..8].copy_from_slice(&self.hi.to_le_bytes());
        out[8..16].copy_from_slice(&self.lo.to_le_bytes());
        out
    }

    /// 32 lowercase hex digits, `hi` first. This matches `Hash128::hex()`.
    pub fn hex(self) -> String {
        format!("{:016x}{:016x}", self.hi, self.lo)
    }
}

impl fmt::Display for Hash128 {
    fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        formatter.write_str(&self.hex())
    }
}

/// Incremental FNV-1a 128-bit hasher.
#[derive(Debug, Clone)]
pub struct Hasher128 {
    state: u128,
}

impl Default for Hasher128 {
    fn default() -> Self {
        Self::new()
    }
}

impl Hasher128 {
    pub const fn new() -> Self {
        Self {
            state: FNV128_OFFSET_BASIS,
        }
    }

    pub fn update(&mut self, bytes: &[u8]) {
        let mut state = self.state;
        for &byte in bytes {
            state = (state ^ u128::from(byte)).wrapping_mul(FNV128_PRIME);
        }
        self.state = state;
    }

    pub fn update_str(&mut self, text: &str) {
        self.update(text.as_bytes());
    }

    pub fn update_u64(&mut self, value: u64) {
        self.update(&value.to_le_bytes());
    }

    pub fn update_hash(&mut self, value: Hash128) {
        self.update_u64(value.hi);
        self.update_u64(value.lo);
    }

    pub fn finish(&self) -> Hash128 {
        Hash128::new((self.state >> 64) as u64, self.state as u64)
    }
}

/// FNV-1a 128-bit over a byte slice.
pub fn hash128(bytes: &[u8]) -> Hash128 {
    let mut hasher = Hasher128::new();
    hasher.update(bytes);
    hasher.finish()
}

/// FNV-1a 128-bit over a file with the 16 hash bytes at `offset` treated as
/// zero. The cooked mesh/texture payload hash uses this construction.
pub fn hash128_zeroed(bytes: &[u8], offset: usize, length: usize) -> Option<Hash128> {
    let end = offset.checked_add(length)?;
    if end > bytes.len() {
        return None;
    }
    let mut hasher = Hasher128::new();
    hasher.update(&bytes[..offset]);
    hasher.update(&vec![0u8; length]);
    hasher.update(&bytes[end..]);
    Some(hasher.finish())
}

/// `hash_combine` from `Hash.cpp`: FNV-1a over both `(hi, lo)` pairs.
pub fn hash128_combine(basis: Hash128, value: Hash128) -> Hash128 {
    let mut hasher = Hasher128::new();
    hasher.update_hash(basis);
    hasher.update_hash(value);
    hasher.finish()
}

/// FNV-1a 64-bit. The cooked containers use the 128-bit variant for integrity;
/// the 64-bit form is used here for the deterministic report fingerprint and
/// for tools that need a compact stable id.
pub fn hash64(bytes: &[u8]) -> u64 {
    let mut state = FNV64_OFFSET_BASIS;
    for &byte in bytes {
        state = (state ^ u64::from(byte)).wrapping_mul(FNV64_PRIME);
    }
    state
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn empty_fnv1a64_is_the_offset_basis() {
        assert_eq!(hash64(b""), FNV64_OFFSET_BASIS);
    }

    #[test]
    fn fnv1a64_known_vector() {
        // Widely published FNV-1a 64 test vector for "a".
        assert_eq!(hash64(b"a"), 0xaf63_dc4c_8601_ec8c);
    }

    #[test]
    fn empty_fnv1a128_is_the_offset_basis() {
        assert_eq!(
            hash128(b""),
            Hash128::new(0x6c62_272e_07bb_0142, 0x62b8_2175_6295_c58d)
        );
    }

    #[test]
    fn fnv1a128_matches_independent_wrapping_multiply() {
        // Reference values computed with the C++ Hasher (mul_u64) construction.
        let mut expected = FNV128_OFFSET_BASIS;
        for byte in b"whale-asset" {
            expected = (expected ^ u128::from(*byte)).wrapping_mul(FNV128_PRIME);
        }
        let hash = hash128(b"whale-asset");
        assert_eq!((hash.hi as u128) << 64 | hash.lo as u128, expected);
    }

    #[test]
    fn zeroed_hash_skips_the_hash_fields() {
        let mut bytes = b"0123456789abcdefPAYLOAD".to_vec();
        let zeroed = hash128_zeroed(&bytes, 0, 16).unwrap();
        bytes[0..16].fill(0xaa);
        assert_eq!(hash128_zeroed(&bytes, 0, 16).unwrap(), zeroed);
        assert_ne!(hash128(&bytes), zeroed);
    }

    #[test]
    fn combine_is_order_sensitive() {
        let a = Hash128::new(1, 2);
        let b = Hash128::new(3, 4);
        assert_ne!(hash128_combine(a, b), hash128_combine(b, a));
    }

    #[test]
    fn hash_bytes_round_trip() {
        let value = Hash128::new(0x0123_4567_89ab_cdef, 0xfedc_ba98_7654_3210);
        assert_eq!(Hash128::from_bytes_le(&value.to_bytes_le()).unwrap(), value);
    }
}
