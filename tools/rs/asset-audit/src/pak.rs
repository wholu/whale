//! `.whalepak` archive reader and validator.
//!
//! The index is the last section. Validation order matches the C++ reader:
//! header and section arithmetic, table hashes, entry identity/order, entry
//! path policy and path hash, data ranges, codec metadata, and finally the
//! per-entry content hash. Codec-1 entries are decompressed with a streaming
//! decoder and hashed without allocating `raw_size` bytes.

use std::collections::HashSet;
use std::io::Read;

use crate::common::{
    DELTA_HEADER_SIZE, DELTA_MAX_BYTES, MAX_PAK_BYTES, MAX_PAK_ENTRIES, MAX_PAK_RAW_BYTES,
    MAX_TOTAL_DECOMPRESSED_BYTES, PAK_ALIGNMENT, PAK_ENTRY_SIZE, PAK_HEADER_SIZE, PAK_MINOR_DELTA,
    PRODUCT_KIND_MAX, first_nonzero_gap, is_valid_alignment, normalize_pak_path,
};
use crate::diag::Severity;
use crate::diag::{Ctx, ParseError, ParseResult, Parsed, error};
use crate::hash::{Hash128, Hasher128, hash128, hash128_combine};
use crate::reader::{hash128_at, u8_at, u16_at, u32_at, u64_at};
use zstd::stream::raw::{Decoder as RawDecoder, Operation};

pub const PAK_MAGIC: &[u8; 8] = b"WHLPAK\0\0";
pub const PAK_MAJOR: u16 = 1;
pub const PAK_MINOR: u16 = 1;
pub const DELTA_MAGIC: &[u8; 4] = b"WHLD";
pub const DELTA_VERSION: u8 = 1;
pub const DELTA_METHOD_ZSTD_PREFIX: u8 = 1;

mod field {
    pub const MAGIC: usize = 0;
    pub const MAJOR: usize = 8;
    pub const MINOR: usize = 10;
    pub const FLAGS: usize = 12;
    pub const ENTRY_COUNT: usize = 16;
    pub const RESERVED0: usize = 20;
    pub const INDEX_OFFSET: usize = 24;
    pub const INDEX_SIZE: usize = 32;
    pub const STRINGS_OFFSET: usize = 40;
    pub const STRINGS_SIZE: usize = 48;
    pub const DATA_OFFSET: usize = 56;
    pub const BUILD_ID: usize = 64;
    pub const INDEX_HASH: usize = 72;
    pub const STRINGS_HASH: usize = 88;
    pub const RESERVED1: usize = 104;
}

mod entry_field {
    pub const ID_HI: usize = 0;
    pub const ID_LO: usize = 8;
    pub const KIND: usize = 16;
    pub const SUB: usize = 20;
    pub const OFFSET: usize = 24;
    pub const STORED_SIZE: usize = 32;
    pub const RAW_SIZE: usize = 40;
    pub const HASH: usize = 48;
    pub const PATH_HASH: usize = 64;
    pub const NAME_OFFSET: usize = 80;
    pub const NAME_SIZE: usize = 84;
    pub const ALIGN: usize = 88;
    pub const CODEC: usize = 92;
    pub const FLAGS: usize = 93;
    pub const RESERVED: usize = 94;
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PakCodec {
    None,
    Zstd,
    ZstdDelta,
}

impl PakCodec {
    pub const fn name(self) -> &'static str {
        match self {
            Self::None => "none",
            Self::Zstd => "zstd",
            Self::ZstdDelta => "zstd-delta",
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PakSummary {
    pub major: u16,
    pub minor: u16,
    pub entry_count: u32,
    pub build_id: u64,
    pub index_hash: Hash128,
    pub strings_hash: Hash128,
    pub codec_none: u64,
    pub codec_zstd: u64,
    pub codec_delta: u64,
    pub total_stored_bytes: u64,
    pub total_raw_bytes: u64,
    pub verified_entries: u64,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct DeltaInfo {
    pub base_size: u64,
    pub raw_size: u64,
    pub base_hash: Hash128,
    pub payload_size: u64,
}

/// A mounted lower pak used by v2 to reconstruct WHALED delta entries.
/// Built from a fully validated pak; only entries whose content hash is known
/// can serve as a base.
pub struct PakLayer {
    bytes: Vec<u8>,
    entries: Vec<LayerEntry>,
}

struct LayerEntry {
    hash: Hash128,
    offset: u64,
    stored_size: u64,
    raw_size: u64,
    codec: u8,
}

impl PakLayer {
    pub fn new(bytes: Vec<u8>) -> ParseResult<Self> {
        let report = parse(&bytes);
        if report
            .diagnostics
            .iter()
            .any(|diagnostic| diagnostic.severity == Severity::Error)
        {
            return error("pak.layer-invalid", "layer is not a valid pak");
        }
        let count = u32_at(&bytes, field::ENTRY_COUNT)? as usize;
        let index_offset = u64_at(&bytes, field::INDEX_OFFSET)? as usize;
        let mut entries = Vec::with_capacity(count.min(MAX_PAK_ENTRIES as usize));
        for index in 0..count {
            let delta = index
                .checked_mul(PAK_ENTRY_SIZE as usize)
                .and_then(|value| index_offset.checked_add(value))
                .ok_or_else(|| {
                    ParseError::new("pak.layer-overflow", "layer index offset overflow")
                })?;
            entries.push(LayerEntry {
                hash: hash128_at(&bytes, delta + entry_field::HASH)?,
                offset: u64_at(&bytes, delta + entry_field::OFFSET)?,
                stored_size: u64_at(&bytes, delta + entry_field::STORED_SIZE)?,
                raw_size: u64_at(&bytes, delta + entry_field::RAW_SIZE)?,
                codec: u8_at(&bytes, delta + entry_field::CODEC)?,
            });
        }
        Ok(Self { bytes, entries })
    }

    /// Uncompressed product bytes for `hash`, or `None` when no mounted layer
    /// can supply them. A codec-2 entry in a layer is resolved against the
    /// other layers first, so a multi-layer delta chain works. `depth` bounds
    /// recursion so a cyclic chain cannot loop forever.
    pub fn base_bytes(
        &self,
        hash: Hash128,
        budget: &mut u64,
        layers: &[PakLayer],
        depth: u32,
    ) -> ParseResult<Option<Vec<u8>>> {
        for entry in &self.entries {
            if entry.hash != hash {
                continue;
            }
            let start = usize::try_from(entry.offset)
                .ok()
                .and_then(|value| value.checked_add(usize::try_from(entry.stored_size).ok()?))
                .ok_or_else(|| {
                    ParseError::new("pak.layer-overflow", "layer entry range overflow")
                })?;
            if start > self.bytes.len() {
                return error("pak.layer-range", "layer entry is outside the file");
            }
            let payload = &self.bytes[entry.offset as usize..start];
            let bytes = match entry.codec {
                0 => payload.to_vec(),
                1 => {
                    *budget = budget.checked_sub(entry.raw_size).ok_or_else(|| {
                        ParseError::new("pak.layer-budget", "layer decompression budget exhausted")
                    })?;
                    let decoder = zstd::stream::read::Decoder::new(payload)
                        .map_err(|cause| ParseError::new("pak.layer-zstd", cause.to_string()))?;
                    let mut out = Vec::new();
                    decoder
                        .take(entry.raw_size)
                        .read_to_end(&mut out)
                        .map_err(|cause| ParseError::new("pak.layer-zstd", cause.to_string()))?;
                    out
                }
                2 => {
                    // This layer stores the product as a delta. Resolve its own
                    // base from the other mounted layers, then reconstruct.
                    if depth >= 8 {
                        return error("pak.delta-chain-depth", "delta layer chain is too deep");
                    }
                    let info = parse_delta_header(payload)?;
                    let mut base_bytes = None;
                    for other in layers {
                        let found = other.base_bytes(info.base_hash, budget, layers, depth + 1)?;
                        if found.is_some() {
                            base_bytes = found;
                            break;
                        }
                    }
                    let Some(base_bytes) = base_bytes else {
                        return Ok(None);
                    };
                    *budget = budget.checked_sub(info.raw_size).ok_or_else(|| {
                        ParseError::new("pak.layer-budget", "layer decompression budget exhausted")
                    })?;
                    reconstruct_delta_bytes(payload, info, &base_bytes, entry.hash)?
                }
                _ => return Ok(None),
            };
            if bytes.len() as u64 != entry.raw_size {
                return error(
                    "pak.layer-size",
                    "layer entry decompressed to an unexpected size",
                );
            }
            if hash128(&bytes) != hash {
                return error("pak.layer-hash", "layer entry content hash mismatch");
            }
            return Ok(Some(bytes));
        }
        Ok(None)
    }
}

/// Shared reconstruction core. `out` is set only when the caller needs the
/// bytes (an intermediate layer); auditing the final pak still streams into the
/// hash and never materialises `raw_size`.
fn reconstruct_delta_core(
    payload: &[u8],
    info: DeltaInfo,
    base: &[u8],
    entry_index: u64,
    mut out: Option<&mut Vec<u8>>,
) -> ParseResult<Hash128> {
    // The WHALED frame was compressed with the base bytes as a raw zstd prefix.
    // `with_dictionary` installs the same bytes in the decode context; the frame
    // carries no dictionary id, so zstd accepts it (see the C++ `refPrefix` path).
    let mut decoder = RawDecoder::with_dictionary(base)
        .map_err(|cause| ParseError::new("pak.delta-prefix", cause.to_string()))?;
    let mut input = &payload[DELTA_HEADER_SIZE as usize..];
    let mut hasher = Hasher128::new();
    let mut buffer = [0u8; 64 * 1024];
    let mut total = 0u64;
    loop {
        let status = decoder
            .run_on_buffers(input, &mut buffer)
            .map_err(|cause| ParseError::new("pak.delta-decode", cause.to_string()))?;
        if status.bytes_written != 0 {
            total = total
                .checked_add(status.bytes_written as u64)
                .ok_or_else(|| {
                    ParseError::new("pak.delta-overflow", "reconstructed size overflow")
                })?;
            if total > info.raw_size {
                return error(
                    "pak.delta-oversize",
                    "delta expanded past its declared raw size",
                );
            }
            hasher.update(&buffer[..status.bytes_written]);
            if let Some(bytes) = out.as_mut() {
                bytes.extend_from_slice(&buffer[..status.bytes_written]);
            }
        }
        if status.remaining == 0 {
            break;
        }
        if status.bytes_read == 0 && status.bytes_written == 0 {
            return error("pak.delta-stall", "zstd decoder made no progress");
        }
        input = &input[status.bytes_read..];
    }
    if total != info.raw_size {
        return error(
            "pak.delta-size",
            "delta reconstructed to an unexpected size",
        );
    }
    let actual = hasher.finish();
    let _ = entry_index;
    Ok(actual)
}

/// Verifies a final-pak delta without keeping the reconstructed bytes.
fn verify_delta_entry_with_base(
    payload: &[u8],
    info: DeltaInfo,
    base: &[u8],
    expected_hash: Hash128,
    entry_index: u64,
) -> ParseResult<()> {
    let actual = reconstruct_delta_core(payload, info, base, entry_index, None)?;
    if actual != expected_hash {
        return error(
            "pak.delta-hash",
            format!(
                "delta entry {entry_index} hash {actual} disagrees with the declared hash {expected_hash}"
            ),
        );
    }
    Ok(())
}

/// Reconstructs an intermediate layer's delta so it can be used as a base for
/// the next layer. Only layers materialise bytes; the audited pak does not.
fn reconstruct_delta_bytes(
    payload: &[u8],
    info: DeltaInfo,
    base: &[u8],
    expected_hash: Hash128,
) -> ParseResult<Vec<u8>> {
    let mut bytes = Vec::new();
    let actual = reconstruct_delta_core(payload, info, base, 0, Some(&mut bytes))?;
    if actual != expected_hash {
        return error("pak.delta-hash", "intermediate delta hash mismatch");
    }
    Ok(bytes)
}

pub fn parse(bytes: &[u8]) -> Parsed<PakSummary> {
    parse_with_layers(bytes, &[])
}

/// v2: audit a pak with mounted lower layers, so WHALED delta entries can be
/// reconstructed and their content hash verified instead of only warned about.
pub fn parse_with_layers(bytes: &[u8], layers: &[PakLayer]) -> Parsed<PakSummary> {
    let mut ctx = Ctx::new();
    let result = parse_inner(bytes, &mut ctx, layers);
    ctx.finish(result)
}

fn parse_inner(bytes: &[u8], ctx: &mut Ctx, layers: &[PakLayer]) -> ParseResult<PakSummary> {
    if bytes.len() < PAK_HEADER_SIZE as usize {
        return error("pak.header-size", "pak is smaller than its 112-byte header");
    }
    if bytes.len() as u64 > MAX_PAK_BYTES {
        return error(
            "pak.size-budget",
            format!(
                "pak is {} bytes, over the {MAX_PAK_BYTES}-byte cap",
                bytes.len()
            ),
        );
    }
    if &bytes[field::MAGIC..field::MAGIC + 8] != PAK_MAGIC {
        return error("pak.magic", "pak magic mismatch");
    }
    let major = u16_at(bytes, field::MAJOR)?;
    let minor = u16_at(bytes, field::MINOR)?;
    if major != PAK_MAJOR {
        return error(
            "pak.version-major",
            format!("unsupported pak major version {major}"),
        );
    }
    if minor > PAK_MINOR {
        return error(
            "pak.version-minor",
            format!("unsupported pak minor version {minor}"),
        );
    }
    let flags = u32_at(bytes, field::FLAGS)?;
    let reserved0 = u32_at(bytes, field::RESERVED0)?;
    let reserved1 = u64_at(bytes, field::RESERVED1)?;
    if flags != 0 || reserved0 != 0 || reserved1 != 0 {
        return error(
            "pak.reserved",
            "pak header flags/reserved fields are not zero",
        );
    }
    let data_offset = u64_at(bytes, field::DATA_OFFSET)?;
    if data_offset != PAK_HEADER_SIZE {
        return error(
            "pak.data-offset",
            format!("pak data offset is {data_offset}, expected {PAK_HEADER_SIZE}"),
        );
    }
    let index_offset = u64_at(bytes, field::INDEX_OFFSET)?;
    let index_size = u64_at(bytes, field::INDEX_SIZE)?;
    let strings_offset = u64_at(bytes, field::STRINGS_OFFSET)?;
    let strings_size = u64_at(bytes, field::STRINGS_SIZE)?;
    if index_offset % PAK_ALIGNMENT != 0 || strings_offset % PAK_ALIGNMENT != 0 {
        return error(
            "pak.alignment",
            "pak index or string table is not 16-byte aligned",
        );
    }
    if strings_offset < data_offset || index_offset < strings_offset {
        return error(
            "pak.section-order",
            "pak sections are not in data/strings/index order",
        );
    }
    if strings_size > index_offset - strings_offset {
        return error("pak.strings-overlap", "pak string table overlaps the index");
    }
    let file_size = bytes.len() as u64;
    if index_offset > file_size || index_size > file_size - index_offset {
        return error("pak.index-truncated", "pak index is truncated");
    }
    if index_offset + index_size != file_size {
        return error(
            "pak.trailing-bytes",
            "pak has trailing bytes after the index",
        );
    }
    let entry_count = u32_at(bytes, field::ENTRY_COUNT)?;
    if entry_count > MAX_PAK_ENTRIES {
        return error(
            "pak.entry-count-budget",
            format!("pak declares {entry_count} entries, over the {MAX_PAK_ENTRIES} audit cap"),
        );
    }
    let expected_index_size = u64::from(entry_count)
        .checked_mul(PAK_ENTRY_SIZE)
        .ok_or_else(|| ParseError::new("pak.index-overflow", "index size overflow"))?;
    if index_size != expected_index_size {
        return error(
            "pak.index-size",
            format!("index size {index_size} does not match {entry_count} x {PAK_ENTRY_SIZE}"),
        );
    }

    let strings = &bytes[strings_offset as usize..(strings_offset + strings_size) as usize];
    let index = &bytes[index_offset as usize..(index_offset + index_size) as usize];

    let stored_index_hash = hash128_at(bytes, field::INDEX_HASH)?;
    let stored_strings_hash = hash128_at(bytes, field::STRINGS_HASH)?;
    let index_hash = hash128(index);
    let strings_hash = hash128(strings);
    if index_hash != stored_index_hash {
        return error(
            "pak.index-hash",
            format!("index hash mismatch: stored {stored_index_hash}, computed {index_hash}"),
        );
    }
    if strings_hash != stored_strings_hash {
        return error(
            "pak.strings-hash",
            format!(
                "string table hash mismatch: stored {stored_strings_hash}, computed {strings_hash}"
            ),
        );
    }
    let stored_build_id = u64_at(bytes, field::BUILD_ID)?;
    let computed_build_id = hash128_combine(index_hash, strings_hash).hi;
    if stored_build_id != computed_build_id {
        return error(
            "pak.build-id",
            format!("build id {stored_build_id:016x} is not {computed_build_id:016x}"),
        );
    }

    let mut paths: HashSet<String> = HashSet::new();
    let mut previous_end = data_offset;
    let mut previous_name_end = 0u64;
    let mut previous_key: Option<(u64, u64, u32, u32)> = None;
    let mut data_ranges: Vec<(u64, u64)> = Vec::with_capacity(entry_count as usize);
    let mut codec_none = 0u64;
    let mut codec_zstd = 0u64;
    let mut codec_delta = 0u64;
    let mut total_stored_bytes = 0u64;
    let mut total_raw_bytes = 0u64;
    let mut decompressed_so_far = 0u64;
    let mut layer_decompressed = MAX_TOTAL_DECOMPRESSED_BYTES;
    let mut verified_entries = 0u64;

    for entry_index in 0..u64::from(entry_count) {
        let record_offset = (entry_index * PAK_ENTRY_SIZE) as usize;
        let record = &index[record_offset..record_offset + PAK_ENTRY_SIZE as usize];
        let id_hi = u64_at(record, entry_field::ID_HI)?;
        let id_lo = u64_at(record, entry_field::ID_LO)?;
        let kind = u32_at(record, entry_field::KIND)?;
        let sub = u32_at(record, entry_field::SUB)?;
        let offset = u64_at(record, entry_field::OFFSET)?;
        let stored_size = u64_at(record, entry_field::STORED_SIZE)?;
        let raw_size = u64_at(record, entry_field::RAW_SIZE)?;
        let content_hash = hash128_at(record, entry_field::HASH)?;
        let path_hash = hash128_at(record, entry_field::PATH_HASH)?;
        let name_offset = u32_at(record, entry_field::NAME_OFFSET)?;
        let name_size = u32_at(record, entry_field::NAME_SIZE)?;
        let align = u32_at(record, entry_field::ALIGN)?;
        let codec_value = record[entry_field::CODEC];
        let entry_flags = record[entry_field::FLAGS];
        let entry_reserved = &record[entry_field::RESERVED..entry_field::RESERVED + 2];

        if id_hi == 0 && id_lo == 0 {
            return error(
                "pak.entry-id",
                format!("entry {entry_index} has a zero asset id"),
            );
        }
        if kind > PRODUCT_KIND_MAX {
            return error(
                "pak.entry-kind",
                format!("entry {entry_index} has product kind {kind}"),
            );
        }
        if entry_flags != 0 || entry_reserved.iter().any(|&byte| byte != 0) {
            return error(
                "pak.entry-reserved",
                format!("entry {entry_index} has nonzero flags/reserved bytes"),
            );
        }
        if !is_valid_alignment(align) || offset % u64::from(align) != 0 {
            return error(
                "pak.entry-alignment",
                format!("entry {entry_index} offset {offset} is not aligned to {align}"),
            );
        }
        if offset < data_offset || offset > strings_offset {
            return error(
                "pak.entry-offset",
                format!("entry {entry_index} offset {offset} is outside the data region"),
            );
        }
        if stored_size > strings_offset - offset {
            return error(
                "pak.entry-truncated",
                format!("entry {entry_index} data is truncated"),
            );
        }
        if offset < previous_end {
            return error(
                "pak.entry-overlap",
                format!(
                    "entry {entry_index} starts at {offset}, overlapping the previous end {previous_end}"
                ),
            );
        }
        previous_end = offset + stored_size;
        if raw_size > MAX_PAK_RAW_BYTES {
            return error(
                "pak.entry-raw-size",
                format!("entry {entry_index} raw size {raw_size} exceeds {MAX_PAK_RAW_BYTES}"),
            );
        }
        let key = (id_hi, id_lo, kind, sub);
        if let Some(previous) = previous_key {
            if key <= previous {
                return error(
                    "pak.entry-order",
                    format!("entry {entry_index} is not strictly sorted by (id, kind, sub)"),
                );
            }
        }
        previous_key = Some(key);

        let codec = match codec_value {
            0 => PakCodec::None,
            1 => PakCodec::Zstd,
            2 => PakCodec::ZstdDelta,
            other => {
                return error(
                    "pak.entry-codec",
                    format!("entry {entry_index} uses unknown codec {other}"),
                );
            }
        };
        let payload = &bytes[offset as usize..(offset + stored_size) as usize];
        match codec {
            PakCodec::None => {
                codec_none += 1;
                if stored_size != raw_size {
                    return error(
                        "pak.entry-sizes",
                        format!(
                            "uncompressed entry {entry_index} stores {stored_size} bytes but declares {raw_size}"
                        ),
                    );
                }
                if hash128(payload) != content_hash {
                    return error(
                        "pak.entry-hash",
                        format!("entry {entry_index} content hash mismatch"),
                    );
                }
                verified_entries += 1;
            }
            PakCodec::Zstd => {
                codec_zstd += 1;
                if raw_size == 0 || stored_size == 0 {
                    return error(
                        "pak.entry-empty",
                        format!("compressed entry {entry_index} is empty"),
                    );
                }
                if stored_size >= raw_size {
                    ctx.warn(
                        "pak.entry-compression-ratio",
                        format!(
                            "zstd entry {entry_index} stores {stored_size} bytes for {raw_size} raw bytes; the cooker keeps the smaller form"
                        ),
                    );
                }
                validate_zstd_frame(payload, raw_size, entry_index)?;
                decompressed_so_far =
                    decompressed_so_far.checked_add(raw_size).ok_or_else(|| {
                        ParseError::new("pak.decompression-budget", "decompression total overflow")
                    })?;
                if decompressed_so_far > MAX_TOTAL_DECOMPRESSED_BYTES {
                    return error(
                        "pak.decompression-budget",
                        format!(
                            "entry {entry_index} exceeds the {MAX_TOTAL_DECOMPRESSED_BYTES}-byte decompression budget"
                        ),
                    );
                }
                verify_zstd_entry(payload, raw_size, content_hash, entry_index)?;
                verified_entries += 1;
            }
            PakCodec::ZstdDelta => {
                codec_delta += 1;
                if minor < PAK_MINOR_DELTA {
                    return error(
                        "pak.delta-minor",
                        format!("entry {entry_index} uses a delta codec with pak minor {minor}"),
                    );
                }
                if stored_size < DELTA_HEADER_SIZE {
                    return error(
                        "pak.delta-size",
                        format!("delta entry {entry_index} is smaller than its 64-byte header"),
                    );
                }
                let info = parse_delta_header(payload)?;
                if info.raw_size != raw_size {
                    return error(
                        "pak.delta-size-mismatch",
                        format!(
                            "delta entry {entry_index} header raw size {} disagrees with entry raw size {raw_size}",
                            info.raw_size
                        ),
                    );
                }
                if info.base_size == 0 {
                    return error(
                        "pak.delta-base-empty",
                        format!("delta entry {entry_index} has an empty base"),
                    );
                }
                validate_zstd_frame(
                    &payload[DELTA_HEADER_SIZE as usize..],
                    raw_size,
                    entry_index,
                )?;
                let mut verified_with_layer = false;
                for layer in layers {
                    let base =
                        layer.base_bytes(info.base_hash, &mut layer_decompressed, layers, 0)?;
                    let Some(base) = base else {
                        continue;
                    };
                    if base.len() as u64 != info.base_size {
                        return error(
                            "pak.delta-base-size",
                            format!(
                                "delta entry {entry_index} base is {} bytes, header declares {}",
                                base.len(),
                                info.base_size
                            ),
                        );
                    }
                    verify_delta_entry_with_base(payload, info, &base, content_hash, entry_index)?;
                    verified_with_layer = true;
                    break;
                }
                if verified_with_layer {
                    verified_entries += 1;
                } else {
                    ctx.warn(
                        "pak.delta-unverified",
                        format!(
                            "delta entry {entry_index} needs its base layer; its reconstructed hash was not verified"
                        ),
                    );
                }
            }
        }
        total_stored_bytes = total_stored_bytes
            .checked_add(stored_size)
            .ok_or_else(|| ParseError::new("pak.size-overflow", "stored byte total overflow"))?;
        total_raw_bytes = total_raw_bytes
            .checked_add(raw_size)
            .ok_or_else(|| ParseError::new("pak.size-overflow", "raw byte total overflow"))?;
        data_ranges.push((offset, offset + stored_size));

        if u64::from(name_offset) > strings_size
            || u64::from(name_size) > strings_size - u64::from(name_offset)
        {
            return error(
                "pak.entry-path-range",
                format!("entry {entry_index} path is outside the string table"),
            );
        }
        if name_size == 0 {
            return error(
                "pak.entry-path-empty",
                format!("entry {entry_index} has an empty path"),
            );
        }
        if u64::from(name_offset) != previous_name_end {
            ctx.warn(
                "pak.string-order",
                format!(
                    "entry {entry_index} path starts at {}, expected {} (contiguous table order)",
                    name_offset, previous_name_end
                ),
            );
        }
        previous_name_end = u64::from(name_offset) + u64::from(name_size);
        let path_bytes = &strings[name_offset as usize..(name_offset + name_size) as usize];
        let path = std::str::from_utf8(path_bytes).map_err(|_| {
            ParseError::new(
                "pak.entry-path-utf8",
                format!("entry {entry_index} path is not UTF-8"),
            )
        })?;
        if normalize_pak_path(path).as_deref() != Some(path) {
            return error(
                "pak.entry-path-policy",
                format!("entry {entry_index} path is not normalized: \"{path}\""),
            );
        }
        if hash128(path_bytes) != path_hash {
            return error(
                "pak.entry-path-hash",
                format!("entry {entry_index} path hash mismatch"),
            );
        }
        if !paths.insert(path.to_owned()) {
            return error(
                "pak.duplicate-path",
                format!("entry {entry_index} duplicates path \"{path}\""),
            );
        }
    }

    if previous_name_end != strings_size {
        ctx.warn(
            "pak.strings-unreferenced",
            format!(
                "{} string-table bytes are not referenced by an entry",
                strings_size - previous_name_end
            ),
        );
    }
    if let Some((offset, byte)) =
        first_nonzero_gap(bytes, data_offset, strings_offset, &data_ranges)
    {
        ctx.warn(
            "pak.padding-nonzero",
            format!("nonzero byte 0x{byte:02x} in data padding at offset {offset}"),
        );
    }
    if let Some((offset, byte)) =
        first_nonzero_gap(bytes, strings_offset + strings_size, index_offset, &[])
    {
        ctx.warn(
            "pak.padding-nonzero",
            format!("nonzero byte 0x{byte:02x} in section padding at offset {offset}"),
        );
    }

    Ok(PakSummary {
        major,
        minor,
        entry_count,
        build_id: stored_build_id,
        index_hash,
        strings_hash,
        codec_none,
        codec_zstd,
        codec_delta,
        total_stored_bytes,
        total_raw_bytes,
        verified_entries,
    })
}

/// Checks that `payload` is exactly one zstd frame and, when the frame carries
/// a content size, that it agrees with the container's raw size. This rejects
/// trailing bytes after a valid frame before the streaming decoder runs.
fn validate_zstd_frame(
    payload: &[u8],
    expected_raw_size: u64,
    entry_index: u64,
) -> ParseResult<()> {
    let frame_size = zstd::zstd_safe::find_frame_compressed_size(payload).map_err(|error| {
        ParseError::new(
            "pak.zstd",
            format!("entry {entry_index} zstd frame header: {error}"),
        )
    })?;
    if frame_size != payload.len() {
        return error(
            "pak.zstd-trailing",
            format!(
                "entry {entry_index} has {} bytes of trailing data after its {frame_size}-byte zstd frame",
                payload.len() - frame_size
            ),
        );
    }
    match zstd::zstd_safe::get_frame_content_size(payload) {
        Ok(Some(size)) if size != expected_raw_size => error(
            "pak.zstd-size",
            format!(
                "entry {entry_index} zstd frame declares {size} bytes, but the container declares {expected_raw_size}"
            ),
        ),
        Ok(_) => Ok(()),
        Err(cause) => error(
            "pak.zstd",
            format!("entry {entry_index} zstd content size: {cause}"),
        ),
    }
}

fn verify_zstd_entry(
    payload: &[u8],
    expected_raw_size: u64,
    expected_hash: Hash128,
    entry_index: u64,
) -> ParseResult<()> {
    let mut decoder = zstd::stream::read::Decoder::new(payload).map_err(|error| {
        ParseError::new(
            "pak.zstd",
            format!("entry {entry_index} zstd header: {error}"),
        )
    })?;
    let mut hasher = Hasher128::new();
    let mut buffer = [0u8; 64 * 1024];
    let mut total = 0u64;
    loop {
        let count = decoder.read(&mut buffer).map_err(|error| {
            ParseError::new(
                "pak.zstd",
                format!("entry {entry_index} zstd decompression failed: {error}"),
            )
        })?;
        if count == 0 {
            break;
        }
        total = total.checked_add(count as u64).ok_or_else(|| {
            ParseError::new("pak.zstd", format!("entry {entry_index} output overflow"))
        })?;
        if total > expected_raw_size {
            return error(
                "pak.zstd-oversize",
                format!(
                    "entry {entry_index} decompressed past its declared {expected_raw_size} bytes"
                ),
            );
        }
        hasher.update(&buffer[..count]);
    }
    if total != expected_raw_size {
        return error(
            "pak.zstd-size",
            format!(
                "entry {entry_index} decompressed to {total} bytes, expected {expected_raw_size}"
            ),
        );
    }
    if hasher.finish() != expected_hash {
        return error(
            "pak.entry-hash",
            format!("entry {entry_index} decompressed content hash mismatch"),
        );
    }
    Ok(())
}

pub fn parse_delta_header(payload: &[u8]) -> ParseResult<DeltaInfo> {
    if payload.len() < DELTA_HEADER_SIZE as usize {
        return error(
            "delta.header-size",
            "delta is smaller than its 64-byte header",
        );
    }
    if &payload[0..4] != DELTA_MAGIC {
        return error("delta.magic", "delta magic mismatch");
    }
    if payload[4] != DELTA_VERSION {
        return error(
            "delta.version",
            format!("unsupported delta version {}", payload[4]),
        );
    }
    if payload[5] != DELTA_METHOD_ZSTD_PREFIX {
        return error(
            "delta.method",
            format!("unsupported delta method {}", payload[5]),
        );
    }
    let delta_flags = u16::from_le_bytes([payload[6], payload[7]]);
    if delta_flags != 0 {
        return error(
            "delta.flags",
            format!("delta flags are 0x{delta_flags:04x}, expected zero"),
        );
    }
    let base_size = u64_at(payload, 8)?;
    let raw_size = u64_at(payload, 16)?;
    let base_hash = hash128_at(payload, 24)?;
    let payload_size = u64_at(payload, 40)?;
    if u64_at(payload, 48)? != 0 || u64_at(payload, 56)? != 0 {
        return error("delta.reserved", "delta reserved fields are not zero");
    }
    if base_size > DELTA_MAX_BYTES || raw_size > DELTA_MAX_BYTES {
        return error(
            "delta.size-budget",
            "delta base or raw size exceeds the 2 GiB cap",
        );
    }
    if payload_size != payload.len() as u64 - DELTA_HEADER_SIZE {
        return error(
            "delta.payload-size",
            format!(
                "delta payload size {payload_size} does not match {} frame bytes",
                payload.len() as u64 - DELTA_HEADER_SIZE
            ),
        );
    }
    Ok(DeltaInfo {
        base_size,
        raw_size,
        base_hash,
        payload_size,
    })
}
