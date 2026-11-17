//! Minimal gzip reader/writer — item 6.
//!
//! Spec: a *valid* RFC 1952 gzip member whose DEFLATE stream (RFC 1951) uses
//! only BTYPE=00 "stored" blocks. This is deliberately a container/packaging
//! codec: byte-exact round-trip, ratio 1:1 by design, no external crate, no
//! allocator, works on wasm32. Swap in a real compressor behind the same two
//! functions if a compression ratio is ever required.
//!
//! Provenance: RFC 1952 section 2.3 (header/trailer), RFC 1951 section 3.2.1
//! (stored blocks: BFINAL bit + BTYPE bits, LEN/NLEN, raw bytes). CRC-32 comes
//! from `crate::crc`.
//!
//! Test: `roundtrip_*` below cover empty, tiny, exactly-one-block (65535),
//! two-block (65536) and multi-block payloads plus corruption detection.
//!
//! Measurement: `gzip_compress` is a single linear copy plus O(n) CRC; timing
//! is printed by the asset-pack measurement test (see README.md).

use crate::crc;

pub const GZIP_HEADER_LEN: usize = 10;
pub const GZIP_TRAILER_LEN: usize = 8;
pub const STORED_BLOCK_OVERHEAD: usize = 5; // BFINAL/BTYPE byte + LEN + NLEN
/// Maximum payload bytes in one stored DEFLATE block (RFC 1951).
pub const MAX_STORED_BLOCK: usize = 65535;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum GzipError {
    OutputTooSmall,
    BadHeader,
    UnsupportedBlock,
    CorruptBlock,
    BadChecksum,
}

/// Worst-case number of destination bytes needed for `src_len` source bytes.
pub const fn gzip_bound(src_len: usize) -> usize {
    let blocks = src_len.div_ceil(MAX_STORED_BLOCK);
    let blocks = if blocks == 0 { 1 } else { blocks };
    GZIP_HEADER_LEN + src_len + blocks * STORED_BLOCK_OVERHEAD + GZIP_TRAILER_LEN
}

fn write_stored_block(dst: &mut [u8], out: &mut usize, data: &[u8], final_block: bool) -> Result<(), GzipError> {
    let n = data.len();
    if n > MAX_STORED_BLOCK || *out + STORED_BLOCK_OVERHEAD + n > dst.len() {
        return Err(GzipError::OutputTooSmall);
    }
    // bit 0 = BFINAL; bits 1..3 = BTYPE = 00 => stored.
    dst[*out] = if final_block { 0x01 } else { 0x00 };
    *out += 1;
    let len = n as u16;
    dst[*out..*out + 2].copy_from_slice(&len.to_le_bytes());
    *out += 2;
    dst[*out..*out + 2].copy_from_slice(&(!len).to_le_bytes());
    *out += 2;
    dst[*out..*out + n].copy_from_slice(data);
    *out += n;
    Ok(())
}

/// Write `src` as one gzip member into `dst`; returns bytes written.
pub fn gzip_compress(src: &[u8], dst: &mut [u8]) -> Result<usize, GzipError> {
    if dst.len() < gzip_bound(src.len()) {
        return Err(GzipError::OutputTooSmall);
    }
    // ID1 ID2 CM FLG MTIME(4) XFL OS(255 = unknown)
    let header = [0x1F, 0x8B, 0x08, 0x00, 0, 0, 0, 0, 0x00, 0xFF];
    dst[..GZIP_HEADER_LEN].copy_from_slice(&header);
    let mut out = GZIP_HEADER_LEN;

    if src.is_empty() {
        write_stored_block(dst, &mut out, &[], true)?;
    } else {
        let mut off = 0;
        while off < src.len() {
            let end = (off + MAX_STORED_BLOCK).min(src.len());
            write_stored_block(dst, &mut out, &src[off..end], end == src.len())?;
            off = end;
        }
    }

    dst[out..out + 4].copy_from_slice(&crc::crc32(src).to_le_bytes());
    out += 4;
    dst[out..out + 4].copy_from_slice(&(src.len() as u32).to_le_bytes());
    out += 4;
    Ok(out)
}

/// Decode a stored-block gzip member from `src` into `dst`; returns bytes written.
pub fn gzip_decompress(src: &[u8], dst: &mut [u8]) -> Result<usize, GzipError> {
    if src.len() < GZIP_HEADER_LEN + GZIP_TRAILER_LEN {
        return Err(GzipError::BadHeader);
    }
    if src[0] != 0x1F || src[1] != 0x8B || src[2] != 0x08 || src[3] & 0xE0 != 0 {
        return Err(GzipError::BadHeader);
    }
    let mut inp = GZIP_HEADER_LEN;
    let mut written = 0usize;
    loop {
        if inp + STORED_BLOCK_OVERHEAD > src.len() {
            return Err(GzipError::CorruptBlock);
        }
        let final_block = src[inp] & 0x01 != 0;
        if (src[inp] >> 1) & 0x07 != 0 {
            return Err(GzipError::UnsupportedBlock);
        }
        let len = u16::from_le_bytes([src[inp + 1], src[inp + 2]]) as usize;
        let nlen = u16::from_le_bytes([src[inp + 3], src[inp + 4]]);
        if nlen != !(len as u16) {
            return Err(GzipError::CorruptBlock);
        }
        inp += STORED_BLOCK_OVERHEAD;
        if inp + len + GZIP_TRAILER_LEN > src.len() || written + len > dst.len() {
            return Err(GzipError::OutputTooSmall);
        }
        dst[written..written + len].copy_from_slice(&src[inp..inp + len]);
        written += len;
        inp += len;
        if final_block {
            break;
        }
    }
    let expected_crc = u32::from_le_bytes([src[inp], src[inp + 1], src[inp + 2], src[inp + 3]]);
    let expected_len = u32::from_le_bytes([src[inp + 4], src[inp + 5], src[inp + 6], src[inp + 7]]);
    if expected_crc != crc::crc32(&dst[..written]) || expected_len != written as u32 {
        return Err(GzipError::BadChecksum);
    }
    Ok(written)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{vec, vec::Vec};

    fn roundtrip(payload: &[u8]) {
        let mut encoded = vec![0u8; gzip_bound(payload.len())];
        let n = gzip_compress(payload, &mut encoded).expect("compress");
        let mut decoded = vec![0u8; payload.len().max(1)];
        let m = gzip_decompress(&encoded[..n], &mut decoded).expect("decompress");
        assert_eq!(&decoded[..m], payload);
    }

    #[test]
    fn roundtrip_empty() {
        roundtrip(b"");
    }

    #[test]
    fn roundtrip_small() {
        roundtrip(b"hello whale audio");
    }

    #[test]
    fn roundtrip_exact_block_and_boundary() {
        roundtrip(&[0xA5u8; MAX_STORED_BLOCK]);
        roundtrip(&[0x5Au8; MAX_STORED_BLOCK + 1]);
    }

    #[test]
    fn roundtrip_multi_block() {
        let payload: Vec<u8> = (0..200_000u32).map(|i| (i % 251) as u8).collect();
        roundtrip(&payload);
    }

    #[test]
    fn rejects_bad_header_and_checksum() {
        let mut encoded = vec![0u8; gzip_bound(4)];
        let n = gzip_compress(b"data", &mut encoded).unwrap();
        let mut bad = vec![0u8; n];
        bad[..n].copy_from_slice(&encoded[..n]);
        bad[0] = 0;
        assert_eq!(gzip_decompress(&bad, &mut [0u8; 16]), Err(GzipError::BadHeader));

        let mut bad = vec![0u8; n];
        bad[..n].copy_from_slice(&encoded[..n]);
        bad[n - 8] ^= 0xFF;
        assert_eq!(gzip_decompress(&bad, &mut [0u8; 16]), Err(GzipError::BadChecksum));
    }

    #[test]
    fn rejects_small_output_buffer() {
        let mut encoded = vec![0u8; gzip_bound(64)];
        assert_eq!(gzip_compress(&[7u8; 64], &mut [0u8; 4]), Err(GzipError::OutputTooSmall));
        let n = gzip_compress(&[7u8; 64], &mut encoded).unwrap();
        assert_eq!(gzip_decompress(&encoded[..n], &mut [0u8; 8]), Err(GzipError::OutputTooSmall));
    }
}
