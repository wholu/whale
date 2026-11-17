//! Bounds-checked little-endian cursor and fixed-offset readers.
//!
//! Every read is checked against the slice length before indexing. There is no
//! `unsafe` in this crate; a malformed length becomes a `ParseError`, never an
//! out-of-bounds access.

use crate::diag::{ParseError, ParseResult, error};
use crate::hash::Hash128;

pub fn u8_at(bytes: &[u8], offset: usize) -> ParseResult<u8> {
    bytes
        .get(offset)
        .copied()
        .ok_or_else(|| ParseError::new("read.u8", format!("byte at {offset} is out of range")))
}

pub fn u16_at(bytes: &[u8], offset: usize) -> ParseResult<u16> {
    let end = offset
        .checked_add(2)
        .ok_or_else(|| ParseError::new("read.overflow", "u16 offset overflow"))?;
    let slice = bytes
        .get(offset..end)
        .ok_or_else(|| ParseError::new("read.u16", format!("u16 at {offset} is out of range")))?;
    Ok(u16::from_le_bytes([slice[0], slice[1]]))
}

pub fn u32_at(bytes: &[u8], offset: usize) -> ParseResult<u32> {
    let end = offset
        .checked_add(4)
        .ok_or_else(|| ParseError::new("read.overflow", "u32 offset overflow"))?;
    let slice = bytes
        .get(offset..end)
        .ok_or_else(|| ParseError::new("read.u32", format!("u32 at {offset} is out of range")))?;
    Ok(u32::from_le_bytes([slice[0], slice[1], slice[2], slice[3]]))
}

pub fn u64_at(bytes: &[u8], offset: usize) -> ParseResult<u64> {
    let end = offset
        .checked_add(8)
        .ok_or_else(|| ParseError::new("read.overflow", "u64 offset overflow"))?;
    let slice = bytes
        .get(offset..end)
        .ok_or_else(|| ParseError::new("read.u64", format!("u64 at {offset} is out of range")))?;
    Ok(u64::from_le_bytes(slice.try_into().expect("8-byte slice")))
}

pub fn f32_at(bytes: &[u8], offset: usize) -> ParseResult<f32> {
    Ok(f32::from_bits(u32_at(bytes, offset)?))
}

pub fn hash128_at(bytes: &[u8], offset: usize) -> ParseResult<Hash128> {
    let end = offset
        .checked_add(16)
        .ok_or_else(|| ParseError::new("read.overflow", "hash offset overflow"))?;
    let slice = bytes
        .get(offset..end)
        .ok_or_else(|| ParseError::new("read.hash", format!("hash at {offset} is out of range")))?;
    Hash128::from_bytes_le(slice)
        .ok_or_else(|| ParseError::new("read.hash", "hash slice is too short"))
}

/// Sequential cursor over a payload.
pub struct Reader<'a> {
    bytes: &'a [u8],
    position: usize,
}

impl<'a> Reader<'a> {
    pub fn new(bytes: &'a [u8]) -> Self {
        Self { bytes, position: 0 }
    }

    pub fn position(&self) -> usize {
        self.position
    }

    pub fn remaining(&self) -> usize {
        self.bytes.len().saturating_sub(self.position)
    }

    pub fn at_end(&self) -> bool {
        self.position == self.bytes.len()
    }

    pub fn skip(&mut self, count: usize) -> ParseResult<()> {
        let end = self
            .position
            .checked_add(count)
            .ok_or_else(|| ParseError::new("read.overflow", "cursor overflow"))?;
        if end > self.bytes.len() {
            return error("read.truncated", "payload is truncated");
        }
        self.position = end;
        Ok(())
    }

    pub fn u8(&mut self) -> ParseResult<u8> {
        let value = u8_at(self.bytes, self.position)?;
        self.position += 1;
        Ok(value)
    }

    pub fn u16(&mut self) -> ParseResult<u16> {
        let value = u16_at(self.bytes, self.position)?;
        self.position += 2;
        Ok(value)
    }

    pub fn u32(&mut self) -> ParseResult<u32> {
        let value = u32_at(self.bytes, self.position)?;
        self.position += 4;
        Ok(value)
    }

    pub fn u64(&mut self) -> ParseResult<u64> {
        let value = u64_at(self.bytes, self.position)?;
        self.position += 8;
        Ok(value)
    }

    pub fn f32(&mut self) -> ParseResult<f32> {
        let value = f32_at(self.bytes, self.position)?;
        self.position += 4;
        Ok(value)
    }

    pub fn hash128(&mut self) -> ParseResult<Hash128> {
        let value = hash128_at(self.bytes, self.position)?;
        self.position += 16;
        Ok(value)
    }

    /// Reads a `u32` byte length followed by UTF-8 bytes.
    pub fn string(&mut self, max_length: usize) -> ParseResult<&'a str> {
        let length = self.u32()? as usize;
        if length > max_length {
            return error(
                "read.string-too-long",
                format!("string length {length} exceeds the {max_length}-byte cap"),
            );
        }
        let end = self
            .position
            .checked_add(length)
            .ok_or_else(|| ParseError::new("read.overflow", "string length overflow"))?;
        let slice = self
            .bytes
            .get(self.position..end)
            .ok_or_else(|| ParseError::new("read.truncated", "string is truncated"))?;
        self.position = end;
        std::str::from_utf8(slice)
            .map_err(|_| ParseError::new("read.string-utf8", "string is not valid UTF-8"))
    }

    pub fn bytes(&mut self, length: usize) -> ParseResult<&'a [u8]> {
        let end = self
            .position
            .checked_add(length)
            .ok_or_else(|| ParseError::new("read.overflow", "byte length overflow"))?;
        let slice = self
            .bytes
            .get(self.position..end)
            .ok_or_else(|| ParseError::new("read.truncated", "payload is truncated"))?;
        self.position = end;
        Ok(slice)
    }
}

/// Checks `offset + count * element_size <= file_size` without overflowing.
pub fn range_end(offset: u64, count: u64, element_size: u64, file_size: u64) -> Option<u64> {
    if offset > file_size {
        return None;
    }
    let bytes = count.checked_mul(element_size)?;
    let end = offset.checked_add(bytes)?;
    (end <= file_size).then_some(end)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fixed_readers_are_bounds_checked() {
        assert_eq!(u16_at(&[1, 2], 0).unwrap(), 0x0201);
        assert!(u32_at(&[1, 2], 0).is_err());
        assert!(u64_at(&[], 0).is_err());
        assert!(f32_at(&[0, 0, 0], 0).is_err());
        assert!(hash128_at(&[0; 15], 0).is_err());
    }

    #[test]
    fn cursor_reads_sequential_fields() {
        let mut bytes = Vec::new();
        bytes.extend_from_slice(&7u16.to_le_bytes());
        bytes.extend_from_slice(&9u32.to_le_bytes());
        bytes.extend_from_slice(&2u32.to_le_bytes());
        bytes.extend_from_slice(b"hi");
        let mut reader = Reader::new(&bytes);
        assert_eq!(reader.u16().unwrap(), 7);
        assert_eq!(reader.u32().unwrap(), 9);
        assert_eq!(reader.string(8).unwrap(), "hi");
        assert!(reader.at_end());
    }

    #[test]
    fn oversized_and_invalid_strings_are_rejected() {
        let mut bytes = Vec::new();
        bytes.extend_from_slice(&3u32.to_le_bytes());
        bytes.extend_from_slice(&[0xff, 0xfe, 0xfd]);
        let mut reader = Reader::new(&bytes);
        assert!(reader.string(16).is_err());

        let mut bytes = Vec::new();
        bytes.extend_from_slice(&1u32.to_le_bytes());
        bytes.extend_from_slice(b"x");
        let mut reader = Reader::new(&bytes);
        assert!(reader.string(0).is_err());
    }

    #[test]
    fn range_end_rejects_overflow_and_truncation() {
        assert_eq!(range_end(10, 2, 4, 20), Some(18));
        assert_eq!(range_end(10, 2, 4, 17), None);
        assert_eq!(range_end(u64::MAX, 2, 4, u64::MAX), None);
        assert_eq!(range_end(0, u64::MAX, 4, u64::MAX), None);
    }
}
