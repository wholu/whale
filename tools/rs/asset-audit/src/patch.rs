//! `WHLPATCH` patch manifest reader.
//!
//! This is an extension beyond the four v1 cooked containers: patch manifests
//! are the companion metadata for layered/delta `.whalepak` files, so auditing a
//! patch pak without them leaves an integrity gap. Only the self-contained
//! payload is validated; chain links need the surrounding layer set.

use std::collections::HashSet;

use crate::common::{
    MAX_PAK_RAW_BYTES, MAX_TOOL_STRING_BYTES, PATCH_HEADER_SIZE, PRODUCT_KIND_MAX,
    normalize_pak_path, valid_text,
};
use crate::diag::{Ctx, ParseResult, Parsed, error};
use crate::hash::{Hash128, hash128};
use crate::reader::{Reader, hash128_at, u16_at, u32_at, u64_at};

pub const PATCH_MAGIC: &[u8; 8] = b"WHLPATCH";
pub const PATCH_MAJOR: u16 = 1;
pub const PATCH_MINOR: u16 = 0;

mod field {
    pub const MAGIC: usize = 0;
    pub const MAJOR: usize = 8;
    pub const MINOR: usize = 10;
    pub const FLAGS: usize = 12;
    pub const PAYLOAD_SIZE: usize = 16;
    pub const CHAIN_HASH: usize = 24;
    pub const FILE_SIZE: usize = 40;
    pub const RESERVED: usize = 48;
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PatchSummary {
    pub sequence: u64,
    pub base_build_id: u64,
    pub pak_build_id: u64,
    pub pak_digest: Hash128,
    pub parent_chain_hash: Hash128,
    pub package: String,
    pub platform: String,
    pub change_count: u32,
    pub removal_count: u32,
    pub delta_count: u32,
    pub declared_file_size: u64,
}

pub fn parse(bytes: &[u8]) -> Parsed<PatchSummary> {
    let mut ctx = Ctx::new();
    let result = parse_inner(bytes, &mut ctx);
    ctx.finish(result)
}

fn parse_inner(bytes: &[u8], ctx: &mut Ctx) -> ParseResult<PatchSummary> {
    if bytes.len() < PATCH_HEADER_SIZE as usize {
        return error(
            "patch.header-size",
            "patch manifest is smaller than its 64-byte header",
        );
    }
    if &bytes[field::MAGIC..field::MAGIC + 8] != PATCH_MAGIC {
        return error("patch.magic", "patch manifest magic mismatch");
    }
    let major = u16_at(bytes, field::MAJOR)?;
    let minor = u16_at(bytes, field::MINOR)?;
    if major != PATCH_MAJOR {
        return error(
            "patch.version-major",
            format!("unsupported patch major version {major}"),
        );
    }
    if minor > PATCH_MINOR {
        return error(
            "patch.version-minor",
            format!("unsupported patch minor version {minor}"),
        );
    }
    let flags = u32_at(bytes, field::FLAGS)?;
    if flags != 0 {
        return error(
            "patch.flags",
            format!("patch flags are 0x{flags:08x}, expected zero"),
        );
    }
    if bytes[field::RESERVED..PATCH_HEADER_SIZE as usize]
        .iter()
        .any(|&byte| byte != 0)
    {
        return error(
            "patch.reserved",
            "patch manifest reserved bytes are not zero",
        );
    }
    let payload_size = u64_at(bytes, field::PAYLOAD_SIZE)?;
    let stored_file_size = u64_at(bytes, field::FILE_SIZE)?;
    if stored_file_size != bytes.len() as u64 {
        return error(
            "patch.file-size",
            format!(
                "patch manifest declares {stored_file_size} bytes but the file is {}",
                bytes.len()
            ),
        );
    }
    if payload_size != bytes.len() as u64 - PATCH_HEADER_SIZE {
        return error(
            "patch.payload-size",
            "patch payload size does not match the bytes after the header",
        );
    }
    let payload = &bytes[PATCH_HEADER_SIZE as usize..];
    let stored_chain_hash = hash128_at(bytes, field::CHAIN_HASH)?;
    let computed_chain_hash = hash128(payload);
    if stored_chain_hash != computed_chain_hash {
        return error(
            "patch.payload-hash",
            format!(
                "patch payload hash mismatch: stored {stored_chain_hash}, computed {computed_chain_hash}"
            ),
        );
    }

    let mut reader = Reader::new(payload);
    let sequence = reader.u64()?;
    let base_build_id = reader.u64()?;
    let pak_build_id = reader.u64()?;
    let pak_digest = reader.hash128()?;
    let parent_chain_hash = reader.hash128()?;
    let package = reader.string(64 * 1024)?.to_owned();
    let platform = reader.string(64 * 1024)?.to_owned();
    if sequence == 0 {
        return error("patch.sequence", "patch sequence must be at least 1");
    }
    if !valid_text(&package, MAX_TOOL_STRING_BYTES) || !valid_text(&platform, MAX_TOOL_STRING_BYTES)
    {
        ctx.warn(
            "patch.toolchain-string",
            "patch package/platform string is not plain toolchain text",
        );
    }
    let change_count = reader.u32()?;
    let removal_count = reader.u32()?;
    if u64::from(change_count) > reader.remaining() as u64 / 60 + 1
        || u64::from(removal_count) > reader.remaining() as u64 / 36 + 1
    {
        return error("patch.record-count", "patch record counts are implausible");
    }

    let mut paths: HashSet<String> = HashSet::new();
    let mut delta_count = 0u32;
    for change_index in 0..change_count {
        let path = reader.string(4096)?.to_owned();
        let id_hi = reader.u64()?;
        let id_lo = reader.u64()?;
        let kind = reader.u32()?;
        let _sub = reader.u32()?;
        let delta = reader.u32()?;
        let reserved = reader.u32()?;
        let raw_size = reader.u64()?;
        let _product_hash = reader.hash128()?;
        if normalize_pak_path(&path).as_deref() != Some(path.as_str()) {
            return error(
                "patch.change-path",
                format!("patch change {change_index} path is not normalized"),
            );
        }
        if id_hi == 0 && id_lo == 0 {
            return error(
                "patch.change-id",
                format!("patch change {change_index} has a zero id"),
            );
        }
        if kind > PRODUCT_KIND_MAX || delta > 1 || reserved != 0 {
            return error(
                "patch.change-fields",
                format!("patch change {change_index} has invalid kind/flags"),
            );
        }
        if raw_size > MAX_PAK_RAW_BYTES {
            return error(
                "patch.change-size",
                format!("patch change {change_index} raw size {raw_size} exceeds the cap"),
            );
        }
        if delta != 0 {
            delta_count += 1;
        }
        if !paths.insert(path.clone()) {
            return error(
                "patch.duplicate-path",
                format!("duplicate patch path \"{path}\""),
            );
        }
    }
    for removal_index in 0..removal_count {
        let path = reader.string(4096)?.to_owned();
        let id_hi = reader.u64()?;
        let id_lo = reader.u64()?;
        let kind = reader.u32()?;
        let _sub = reader.u32()?;
        if normalize_pak_path(&path).as_deref() != Some(path.as_str()) {
            return error(
                "patch.removal-path",
                format!("patch removal {removal_index} path is not normalized"),
            );
        }
        if id_hi == 0 && id_lo == 0 || kind > PRODUCT_KIND_MAX {
            return error(
                "patch.removal-fields",
                format!("patch removal {removal_index} has invalid identity"),
            );
        }
        if !paths.insert(path.clone()) {
            return error(
                "patch.duplicate-path",
                format!("duplicate patch path \"{path}\""),
            );
        }
    }
    if !reader.at_end() {
        return error(
            "patch.trailing-payload",
            "patch manifest has trailing payload data",
        );
    }
    if change_count == 0 && removal_count == 0 {
        ctx.warn(
            "patch.empty-layer",
            "patch layer has no changes or removals",
        );
    }
    ctx.info(
        "patch.chain-isolated",
        format!(
            "sequence {sequence} applies to base build {base_build_id:016x}; parent chain {} cannot be checked without the layer set",
            if parent_chain_hash == Hash128::default() {
                "is the first link".to_owned()
            } else {
                format!("hash {parent_chain_hash}")
            }
        ),
    );

    Ok(PatchSummary {
        sequence,
        base_build_id,
        pak_build_id,
        pak_digest,
        parent_chain_hash,
        package,
        platform,
        change_count,
        removal_count,
        delta_count,
        declared_file_size: stored_file_size,
    })
}
