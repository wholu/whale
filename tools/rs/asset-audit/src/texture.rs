//! `.ktex` cooked texture reader and validator.
//!
//! The mip chain is checked against the format's block grid: dimensions, row
//! pitch, byte count, 64-byte alignment, ordering, and overlap. The whole-file
//! FNV-1a hash covers the header with the two hash fields zeroed.

use crate::common::{
    MAX_COOKED_BYTES, MAX_TEXTURE_DIMENSION, MAX_TEXTURE_MIPS, TEXTURE_HEADER_SIZE,
    TEXTURE_MIP_ALIGNMENT, TEXTURE_MIP_HEADER_SIZE, first_nonzero_gap,
};
use crate::diag::{Ctx, ParseError, ParseResult, Parsed, error};
use crate::hash::hash128_zeroed;
use crate::reader::{hash128_at, range_end, u16_at, u32_at, u64_at};

// The little-endian u32 of "WHLT", defined once in C++ by
// format::magic_u32(format::kCookedTexture) in engine/core/include/whale/core/FormatMagic.h.
pub const TEXTURE_MAGIC: u32 = 0x544C_4857; // "WHLT" little-endian
pub const TEXTURE_MAJOR: u16 = 1;
pub const TEXTURE_MINOR: u16 = 0;
pub const TEXTURE_FLAG_SRGB: u32 = 1 << 0;
pub const TEXTURE_FLAG_NORMAL_MAP: u32 = 1 << 1;

mod field {
    pub const MAGIC: usize = 0;
    pub const MAJOR: usize = 4;
    pub const MINOR: usize = 6;
    pub const HEADER_SIZE: usize = 8;
    pub const FLAGS: usize = 12;
    pub const FORMAT: usize = 16;
    pub const WIDTH: usize = 20;
    pub const HEIGHT: usize = 24;
    pub const MIP_COUNT: usize = 28;
    pub const LAYER_COUNT: usize = 32;
    pub const ALPHA_MODE: usize = 36;
    pub const ALPHA_CUTOFF: usize = 40;
    pub const BLOCK_WIDTH: usize = 44;
    pub const BLOCK_HEIGHT: usize = 48;
    pub const BYTES_PER_BLOCK: usize = 52;
    pub const MIP_TABLE_OFFSET: usize = 56;
    pub const DATA_OFFSET: usize = 64;
    pub const FILE_SIZE: usize = 72;
    pub const PAYLOAD_HASH: usize = 80;
    pub const RESERVED: usize = 96;
    pub const RESERVED_BYTES: usize = 32;
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TextureFormat {
    Rgba8,
    Bc7,
    Bc5,
    Astc4x4,
    Astc6x6,
}

impl TextureFormat {
    pub fn from_value(value: u32) -> Option<Self> {
        match value {
            1 => Some(Self::Rgba8),
            2 => Some(Self::Bc7),
            3 => Some(Self::Bc5),
            4 => Some(Self::Astc4x4),
            5 => Some(Self::Astc6x6),
            _ => None,
        }
    }

    pub const fn block(self) -> (u32, u32, u32) {
        match self {
            Self::Rgba8 => (1, 1, 4),
            Self::Bc7 | Self::Bc5 | Self::Astc4x4 => (4, 4, 16),
            Self::Astc6x6 => (6, 6, 16),
        }
    }

    pub const fn name(self) -> &'static str {
        match self {
            Self::Rgba8 => "rgba8",
            Self::Bc7 => "bc7",
            Self::Bc5 => "bc5",
            Self::Astc4x4 => "astc4x4",
            Self::Astc6x6 => "astc6x6",
        }
    }

    pub const fn block_compressed(self) -> bool {
        !matches!(self, Self::Rgba8)
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AlphaMode {
    Opaque,
    Straight,
    Premultiplied,
    Mask,
}

impl AlphaMode {
    pub fn from_value(value: u32) -> Option<Self> {
        match value {
            0 => Some(Self::Opaque),
            1 => Some(Self::Straight),
            2 => Some(Self::Premultiplied),
            3 => Some(Self::Mask),
            _ => None,
        }
    }

    pub const fn name(self) -> &'static str {
        match self {
            Self::Opaque => "opaque",
            Self::Straight => "straight",
            Self::Premultiplied => "premultiplied",
            Self::Mask => "mask",
        }
    }
}

#[derive(Debug, Clone, PartialEq)]
pub struct TextureSummary {
    pub major: u16,
    pub minor: u16,
    pub flags: u32,
    pub format: &'static str,
    pub width: u32,
    pub height: u32,
    pub mip_count: u32,
    pub layer_count: u32,
    pub alpha_mode: &'static str,
    pub alpha_cutoff: u32,
    pub mip_bytes: u64,
    pub declared_file_size: u64,
}

#[derive(Debug, Clone, Copy)]
struct MipRange {
    start: u64,
    end: u64,
}

pub fn parse(bytes: &[u8]) -> Parsed<TextureSummary> {
    let mut ctx = Ctx::new();
    let result = parse_inner(bytes, &mut ctx);
    ctx.finish(result)
}

fn parse_inner(bytes: &[u8], ctx: &mut Ctx) -> ParseResult<TextureSummary> {
    if bytes.len() < TEXTURE_HEADER_SIZE as usize {
        return error(
            "texture.header-size",
            "cooked texture is smaller than its 128-byte header",
        );
    }
    if bytes.len() as u64 > MAX_COOKED_BYTES {
        return error(
            "texture.size-budget",
            format!(
                "cooked texture is {} bytes, over the {MAX_COOKED_BYTES}-byte cap",
                bytes.len()
            ),
        );
    }

    let magic = u32_at(bytes, field::MAGIC)?;
    if magic != TEXTURE_MAGIC {
        return error(
            "texture.magic",
            format!("cooked texture magic is 0x{magic:08x}, expected 0x{TEXTURE_MAGIC:08x}"),
        );
    }
    let major = u16_at(bytes, field::MAJOR)?;
    let minor = u16_at(bytes, field::MINOR)?;
    if major != TEXTURE_MAJOR {
        return error(
            "texture.version-major",
            format!("unsupported cooked texture major version {major}"),
        );
    }
    if minor > TEXTURE_MINOR {
        return error(
            "texture.version-minor",
            format!("unsupported cooked texture minor version {minor}"),
        );
    }
    let header_size = u32_at(bytes, field::HEADER_SIZE)?;
    if u64::from(header_size) != TEXTURE_HEADER_SIZE {
        return error(
            "texture.header-size-field",
            format!("cooked texture header_size is {header_size}, expected {TEXTURE_HEADER_SIZE}"),
        );
    }
    let flags = u32_at(bytes, field::FLAGS)?;
    if flags & !(TEXTURE_FLAG_SRGB | TEXTURE_FLAG_NORMAL_MAP) != 0 {
        return error(
            "texture.flags",
            format!("cooked texture has unknown flag bits 0x{:08x}", flags & !3),
        );
    }
    let format_value = u32_at(bytes, field::FORMAT)?;
    let Some(format) = TextureFormat::from_value(format_value) else {
        return error(
            "texture.format",
            format!("unknown cooked texture format {format_value}"),
        );
    };
    let width = u32_at(bytes, field::WIDTH)?;
    let height = u32_at(bytes, field::HEIGHT)?;
    if width == 0 || height == 0 || width > MAX_TEXTURE_DIMENSION || height > MAX_TEXTURE_DIMENSION
    {
        return error(
            "texture.dimensions",
            format!("texture dimensions {width}x{height} are outside 1..={MAX_TEXTURE_DIMENSION}"),
        );
    }
    let mip_count = u32_at(bytes, field::MIP_COUNT)?;
    if mip_count == 0 || mip_count > MAX_TEXTURE_MIPS || mip_count > full_mip_count(width, height) {
        return error(
            "texture.mip-count",
            format!(
                "mip count {mip_count} is outside 1..={} for {width}x{height}",
                full_mip_count(width, height).min(MAX_TEXTURE_MIPS)
            ),
        );
    }
    let layer_count = u32_at(bytes, field::LAYER_COUNT)?;
    if layer_count != 1 {
        return error(
            "texture.layer-count",
            format!("texture layer count {layer_count} is not 1"),
        );
    }
    let alpha_mode_value = u32_at(bytes, field::ALPHA_MODE)?;
    let Some(alpha_mode) = AlphaMode::from_value(alpha_mode_value) else {
        return error(
            "texture.alpha-mode",
            format!("unknown texture alpha mode {alpha_mode_value}"),
        );
    };
    let alpha_cutoff = u32_at(bytes, field::ALPHA_CUTOFF)?;
    if alpha_cutoff > 255 {
        return error(
            "texture.alpha-cutoff",
            format!("alpha cutoff {alpha_cutoff} is outside 0..=255"),
        );
    }
    let (block_width, block_height, bytes_per_block) = format.block();
    let header_block_width = u32_at(bytes, field::BLOCK_WIDTH)?;
    let header_block_height = u32_at(bytes, field::BLOCK_HEIGHT)?;
    let header_bytes_per_block = u32_at(bytes, field::BYTES_PER_BLOCK)?;
    if header_block_width != block_width
        || header_block_height != block_height
        || header_bytes_per_block != bytes_per_block
    {
        return error(
            "texture.block-layout",
            format!(
                "texture block layout {header_block_width}x{header_block_height}x{header_bytes_per_block} disagrees with {} ({}x{}x{})",
                format.name(),
                block_width,
                block_height,
                bytes_per_block
            ),
        );
    }
    let stored_file_size = u64_at(bytes, field::FILE_SIZE)?;
    if stored_file_size != bytes.len() as u64 {
        return error(
            "texture.file-size",
            format!(
                "cooked texture declares {stored_file_size} bytes but the file is {}",
                bytes.len()
            ),
        );
    }
    if stored_file_size % TEXTURE_MIP_ALIGNMENT != 0 {
        ctx.warn(
            "texture.file-alignment",
            format!("file size {stored_file_size} is not a multiple of {TEXTURE_MIP_ALIGNMENT}"),
        );
    }
    for index in 0..(field::RESERVED_BYTES / 4) {
        let reserved = u32_at(bytes, field::RESERVED + index * 4)?;
        if reserved != 0 {
            ctx.warn(
                "texture.reserved",
                format!("header reserved word {index} is 0x{reserved:08x}, expected zero"),
            );
        }
    }

    let mip_table_offset = u64_at(bytes, field::MIP_TABLE_OFFSET)?;
    if mip_table_offset < TEXTURE_HEADER_SIZE {
        return error(
            "texture.mip-table-offset",
            format!("mip table offset {mip_table_offset} is inside the header"),
        );
    }
    if mip_table_offset != TEXTURE_HEADER_SIZE {
        ctx.warn(
            "texture.mip-table-gap",
            format!("mip table starts at {mip_table_offset}, expected {TEXTURE_HEADER_SIZE}"),
        );
    }
    let table_size = u64::from(mip_count)
        .checked_mul(TEXTURE_MIP_HEADER_SIZE)
        .ok_or_else(|| ParseError::new("texture.table-overflow", "mip table size overflow"))?;
    let Some(table_end) = range_end(
        mip_table_offset,
        u64::from(mip_count),
        TEXTURE_MIP_HEADER_SIZE,
        stored_file_size,
    ) else {
        return error("texture.mip-table-truncated", "mip table is truncated");
    };
    let data_offset = u64_at(bytes, field::DATA_OFFSET)?;
    if data_offset < table_end
        || data_offset > stored_file_size
        || data_offset % TEXTURE_MIP_ALIGNMENT != 0
    {
        return error(
            "texture.data-offset",
            format!(
                "data offset {data_offset} must be >= table end {table_end}, <= {stored_file_size}, and 64-byte aligned"
            ),
        );
    }
    if data_offset < mip_table_offset + table_size {
        return error("texture.data-overlap", "data offset overlaps the mip table");
    }

    let stored_hash = hash128_at(bytes, field::PAYLOAD_HASH)?;
    let computed_hash = hash128_zeroed(bytes, field::PAYLOAD_HASH, 16)
        .ok_or_else(|| ParseError::new("texture.hash-range", "payload hash range is invalid"))?;
    if computed_hash != stored_hash {
        return error(
            "texture.payload-hash",
            format!("payload hash mismatch: stored {stored_hash}, computed {computed_hash}"),
        );
    }

    let mut previous_end = data_offset;
    let mut ranges = Vec::with_capacity(mip_count as usize);
    let mut total_mip_bytes = 0u64;
    for level in 0..mip_count {
        let record_offset =
            (mip_table_offset + u64::from(level) * TEXTURE_MIP_HEADER_SIZE) as usize;
        let mip_width = u32_at(bytes, record_offset)?;
        let mip_height = u32_at(bytes, record_offset + 4)?;
        let mip_offset = u64_at(bytes, record_offset + 8)?;
        let mip_size = u64_at(bytes, record_offset + 16)?;
        let row_pitch = u32_at(bytes, record_offset + 24)?;
        let reserved = u32_at(bytes, record_offset + 28)?;
        if reserved != 0 {
            ctx.warn(
                "texture.mip-reserved",
                format!("mip {level} reserved field is 0x{reserved:08x}, expected zero"),
            );
        }
        let expected_width = (width >> level).max(1);
        let expected_height = (height >> level).max(1);
        let Some(expected_size) = mip_size_for(format, expected_width, expected_height) else {
            return error(
                "texture.mip-dimensions",
                format!("mip {level} dimensions {expected_width}x{expected_height} are invalid"),
            );
        };
        if mip_width != expected_width || mip_height != expected_height {
            return error(
                "texture.mip-dimensions",
                format!(
                    "mip {level} is {mip_width}x{mip_height}, expected {expected_width}x{expected_height}"
                ),
            );
        }
        let Some(expected_pitch) = row_pitch_for(format, expected_width) else {
            return error(
                "texture.mip-pitch",
                format!("mip {level} row pitch is invalid"),
            );
        };
        if u64::from(row_pitch) != expected_pitch {
            return error(
                "texture.mip-pitch",
                format!("mip {level} row pitch {row_pitch} is not {expected_pitch}"),
            );
        }
        if mip_size != expected_size {
            return error(
                "texture.mip-size",
                format!("mip {level} size {mip_size} is not {expected_size}"),
            );
        }
        if mip_offset % TEXTURE_MIP_ALIGNMENT != 0 {
            return error(
                "texture.mip-alignment",
                format!("mip {level} offset {mip_offset} is not 64-byte aligned"),
            );
        }
        let Some(mip_end) = range_end(mip_offset, 1, mip_size, stored_file_size) else {
            return error(
                "texture.mip-truncated",
                format!("mip {level} range {mip_offset}+{mip_size} is outside the file"),
            );
        };
        if mip_offset < previous_end {
            return error(
                "texture.mip-overlap",
                format!(
                    "mip {level} starts at {mip_offset}, overlapping the previous mip end {previous_end}"
                ),
            );
        }
        previous_end = mip_end;
        total_mip_bytes = total_mip_bytes
            .checked_add(mip_size)
            .ok_or_else(|| ParseError::new("texture.mip-overflow", "mip byte total overflow"))?;
        ranges.push(MipRange {
            start: mip_offset,
            end: mip_end,
        });
    }

    // The writer pads the final mip out to 64 bytes, so trailing zero bytes are
    // expected. The gap scan below still flags any nonzero byte there.
    let mut gap_ranges = vec![(0, TEXTURE_HEADER_SIZE), (mip_table_offset, table_end)];
    gap_ranges.extend(ranges.iter().map(|range| (range.start, range.end)));
    if let Some((offset, byte)) =
        first_nonzero_gap(bytes, TEXTURE_HEADER_SIZE, stored_file_size, &gap_ranges)
    {
        ctx.warn(
            "texture.padding-nonzero",
            format!("nonzero byte 0x{byte:02x} in padding at offset {offset}"),
        );
    }

    Ok(TextureSummary {
        major,
        minor,
        flags,
        format: format.name(),
        width,
        height,
        mip_count,
        layer_count,
        alpha_mode: alpha_mode.name(),
        alpha_cutoff,
        mip_bytes: total_mip_bytes,
        declared_file_size: stored_file_size,
    })
}

pub fn full_mip_count(width: u32, height: u32) -> u32 {
    if width == 0 || height == 0 {
        return 0;
    }
    let mut count = 1;
    let mut width = width;
    let mut height = height;
    while width > 1 || height > 1 {
        width = (width >> 1).max(1);
        height = (height >> 1).max(1);
        count += 1;
    }
    count
}

pub fn row_pitch_for(format: TextureFormat, width: u32) -> Option<u64> {
    let (block_width, _, bytes_per_block) = format.block();
    let blocks_x = (u64::from(width) + u64::from(block_width) - 1) / u64::from(block_width);
    blocks_x.checked_mul(u64::from(bytes_per_block))
}

pub fn mip_size_for(format: TextureFormat, width: u32, height: u32) -> Option<u64> {
    if width == 0 || height == 0 {
        return None;
    }
    let (_, block_height, _) = format.block();
    let blocks_y = (u64::from(height) + u64::from(block_height) - 1) / u64::from(block_height);
    row_pitch_for(format, width)?.checked_mul(blocks_y)
}
