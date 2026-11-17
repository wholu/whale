//! Asset packaging library — item 6.
//!
//! Spec: pack N named byte blobs into one `WPAK` container with a per-file
//! CRC-32, a whole-package CRC-32 checksum, stored-block gzip payloads and a
//! `--dry-run` mode that computes everything but writes no file.
//!
//! Provenance: container layout is a purpose-built little-endian header +
//! payload region (no existing whale format touched). Payload codec and CRC
//! come from `whale-dsp-core` (RFC 1952/1951 + IEEE 802.3). The
//! measure-then-report pattern mirrors the diagnostic style of
//! `tools/rs/asset-audit`.
//!
//! Test: `crates/asset-pack/tests/roundtrip.rs` — library round-trip, CLI
//! round-trip, dry-run no-write, corruption rejection and a timed measurement.
//!
//! Measurement: `Report { crc_ns, gzip_ns }` is accumulated with
//! `std::time::Instant` around each per-file operation; the test prints the
//! numbers (see README.md).

use std::time::Instant;

use whale_dsp_core::{crc, gzip};

pub const PAK_MAGIC: [u8; 4] = *b"WPAK";
pub const PAK_VERSION: u32 = 1;
pub const MAX_FILES: usize = 256;
pub const MAX_NAME_LEN: usize = 128;
const TRAILER_LEN: usize = 4;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PackError {
    TooManyFiles,
    TooManyBytes,
    NameTooLong,
    InvalidName,
    DuplicateName,
    BadMagic,
    BadVersion,
    Truncated,
    BadPayload,
    ChecksumMismatch,
}

/// One input to [`pack`]. `name` becomes the stored entry name.
pub struct AssetFile<'a> {
    pub name: &'a str,
    pub data: &'a [u8],
}

/// Per-operation timings and byte counts produced by `pack` / `verify`.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Report {
    pub files: usize,
    pub raw_bytes: usize,
    pub gzip_bytes: usize,
    pub crc_ns: u128,
    pub gzip_ns: u128,
}

impl Report {
    pub fn total_ns(&self) -> u128 {
        self.crc_ns + self.gzip_ns
    }
}

/// A file recovered by [`unpack`].
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct UnpackedFile {
    pub name: String,
    pub data: Vec<u8>,
}

#[derive(Clone)]
struct Entry {
    name: String,
    raw_len: usize,
    raw_crc: u32,
    gzip_len: usize,
    /// Offset from the start of the payload region (after the whole header).
    payload_offset: usize,
}

fn push_u16(buf: &mut Vec<u8>, v: u16) {
    buf.extend_from_slice(&v.to_le_bytes());
}

fn push_u32(buf: &mut Vec<u8>, v: u32) {
    buf.extend_from_slice(&v.to_le_bytes());
}

fn take_u16(buf: &[u8], at: &mut usize) -> Option<u16> {
    let s = buf.get(*at..*at + 2)?;
    *at += 2;
    Some(u16::from_le_bytes([s[0], s[1]]))
}

fn take_u32(buf: &[u8], at: &mut usize) -> Option<u32> {
    let s = buf.get(*at..*at + 4)?;
    *at += 4;
    Some(u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
}

/// Build a `WPAK` package and its timing report.
pub fn pack(files: &[AssetFile<'_>]) -> Result<(Vec<u8>, Report), PackError> {
    if files.len() > MAX_FILES {
        return Err(PackError::TooManyFiles);
    }
    let mut header: Vec<u8> = Vec::new();
    let mut payloads: Vec<u8> = Vec::new();
    header.extend_from_slice(&PAK_MAGIC);
    push_u32(&mut header, PAK_VERSION);
    push_u32(&mut header, files.len() as u32);

    let mut report = Report::default();
    let mut seen: Vec<&str> = Vec::new();

    for file in files {
        let name = file.name.as_bytes();
        if name.is_empty() || name.len() > MAX_NAME_LEN {
            return Err(PackError::NameTooLong);
        }
        if seen.contains(&file.name) {
            return Err(PackError::DuplicateName);
        }
        seen.push(file.name);

        let t0 = Instant::now();
        let raw_crc = crc::crc32(file.data);
        report.crc_ns += t0.elapsed().as_nanos();

        let t1 = Instant::now();
        let mut encoded = vec![0u8; gzip::gzip_bound(file.data.len())];
        let gzip_len = gzip::gzip_compress(file.data, &mut encoded).map_err(|_| PackError::TooManyBytes)?;
        report.gzip_ns += t1.elapsed().as_nanos();

        push_u16(&mut header, name.len() as u16);
        header.extend_from_slice(name);
        push_u32(&mut header, file.data.len() as u32);
        push_u32(&mut header, raw_crc);
        push_u32(&mut header, gzip_len as u32);
        push_u32(&mut header, payloads.len() as u32);

        payloads.extend_from_slice(&encoded[..gzip_len]);
        report.files += 1;
        report.raw_bytes += file.data.len();
        report.gzip_bytes += gzip_len;
    }

    let mut out = Vec::with_capacity(header.len() + payloads.len() + TRAILER_LEN);
    out.extend_from_slice(&header);
    out.extend_from_slice(&payloads);
    let package_crc = crc::crc32(&out);
    push_u32(&mut out, package_crc);
    Ok((out, report))
}

/// Parse the header, validate magic/version/package checksum and return the
/// entries plus the byte offset where the payload region starts.
fn parse_entries(pak: &[u8]) -> Result<(Vec<Entry>, usize), PackError> {
    if pak.len() < 12 + TRAILER_LEN {
        return Err(PackError::Truncated);
    }
    if pak[..4] != PAK_MAGIC {
        return Err(PackError::BadMagic);
    }
    let mut at = 4;
    if take_u32(pak, &mut at).ok_or(PackError::Truncated)? != PAK_VERSION {
        return Err(PackError::BadVersion);
    }
    let count = take_u32(pak, &mut at).ok_or(PackError::Truncated)? as usize;
    if count > MAX_FILES {
        return Err(PackError::TooManyFiles);
    }
    let stored_crc = {
        let s = pak.get(pak.len() - TRAILER_LEN..).ok_or(PackError::Truncated)?;
        u32::from_le_bytes([s[0], s[1], s[2], s[3]])
    };
    if stored_crc != crc::crc32(&pak[..pak.len() - TRAILER_LEN]) {
        return Err(PackError::ChecksumMismatch);
    }

    let mut entries = Vec::with_capacity(count);
    for _ in 0..count {
        let name_len = take_u16(pak, &mut at).ok_or(PackError::Truncated)? as usize;
        let name_bytes = pak.get(at..at + name_len).ok_or(PackError::Truncated)?;
        at += name_len;
        let name = String::from_utf8(name_bytes.to_vec()).map_err(|_| PackError::InvalidName)?;
        let raw_len = take_u32(pak, &mut at).ok_or(PackError::Truncated)? as usize;
        let raw_crc = take_u32(pak, &mut at).ok_or(PackError::Truncated)?;
        let gzip_len = take_u32(pak, &mut at).ok_or(PackError::Truncated)? as usize;
        let payload_offset = take_u32(pak, &mut at).ok_or(PackError::Truncated)? as usize;
        entries.push(Entry { name, raw_len, raw_crc, gzip_len, payload_offset });
    }
    Ok((entries, at))
}

/// Verify package checksum and every entry's gzip payload + CRC-32.
pub fn verify(pak: &[u8]) -> Result<Report, PackError> {
    let (entries, payload_start) = parse_entries(pak)?;
    let mut report = Report {
        files: entries.len(),
        ..Report::default()
    };
    for e in &entries {
        let start = payload_start
            .checked_add(e.payload_offset)
            .ok_or(PackError::Truncated)?;
        let gz = pak
            .get(start..start.checked_add(e.gzip_len).ok_or(PackError::Truncated)?)
            .ok_or(PackError::Truncated)?;
        let mut decoded = vec![0u8; e.raw_len];
        let n = gzip::gzip_decompress(gz, &mut decoded).map_err(|_| PackError::BadPayload)?;
        if n != e.raw_len || crc::crc32(&decoded[..n]) != e.raw_crc {
            return Err(PackError::ChecksumMismatch);
        }
        report.raw_bytes += n;
        report.gzip_bytes += e.gzip_len;
    }
    Ok(report)
}

/// Decode every entry into owned buffers.
pub fn unpack(pak: &[u8]) -> Result<Vec<UnpackedFile>, PackError> {
    let (entries, payload_start) = parse_entries(pak)?;
    let mut out = Vec::with_capacity(entries.len());
    for e in entries {
        let start = payload_start.checked_add(e.payload_offset).ok_or(PackError::Truncated)?;
        let gz = pak
            .get(start..start.checked_add(e.gzip_len).ok_or(PackError::Truncated)?)
            .ok_or(PackError::Truncated)?;
        let mut data = vec![0u8; e.raw_len];
        let n = gzip::gzip_decompress(gz, &mut data).map_err(|_| PackError::BadPayload)?;
        if n != e.raw_len || crc::crc32(&data[..n]) != e.raw_crc {
            return Err(PackError::ChecksumMismatch);
        }
        data.truncate(n);
        out.push(UnpackedFile { name: e.name, data });
    }
    Ok(out)
}
