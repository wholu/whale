//! `.kmesh` cooked mesh reader and validator.
//!
//! Accepts the documented v1 header and the current v2 header (which adds a
//! 48-byte LOD table between the submesh and vertex sections). Validation is
//! structural first, then semantic: bounds, indices, submesh ranges, LOD
//! tiling, and meshlet ranges.

use crate::common::{
    MAX_COOKED_BYTES, MAX_MESH_LODS, MESH_HEADER_SIZE, MESH_LOD_SIZE, MESH_MESHLET_SIZE,
    MESH_SECTION_ALIGNMENT, MESH_SUBMESH_SIZE, MESH_VERTEX_STRIDE, first_nonzero_gap,
};
use crate::diag::{Ctx, ParseError, ParseResult, Parsed, error};
use crate::hash::hash128_zeroed;
use crate::reader::{f32_at, hash128_at, range_end, u16_at, u32_at, u64_at};

// The little-endian u32 of "WHLM", defined once in C++ by
// format::magic_u32(format::kCookedMesh) in engine/core/include/whale/core/FormatMagic.h.
// A stale value here silently rejects every real .kmesh while the detector in
// audit.rs still sniffs "WHLM", so the two halves of the tool disagree.
pub const MESH_MAGIC: u32 = 0x4D4C_4857; // "WHLM" little-endian
pub const MESH_MAJOR_V1: u16 = 1;
pub const MESH_MAJOR_V2: u16 = 2;
pub const MESH_MINOR: u16 = 0;
pub const MESH_FLAG_MESHLETS: u32 = 1 << 0;
pub const MESH_FLAG_HLOD_PROXY: u32 = 1 << 1;

/// Header field offsets (identical for v1 and v2).
mod field {
    pub const MAGIC: usize = 0;
    pub const MAJOR: usize = 4;
    pub const MINOR: usize = 6;
    pub const HEADER_SIZE: usize = 8;
    pub const FLAGS: usize = 12;
    pub const VERTEX_LAYOUT: usize = 16;
    pub const VERTEX_STRIDE: usize = 20;
    pub const VERTEX_COUNT: usize = 24;
    pub const INDEX_COUNT: usize = 28;
    pub const SUBMESH_COUNT: usize = 32;
    pub const MESHLET_COUNT: usize = 36;
    pub const MESHLET_VERTEX_COUNT: usize = 40;
    pub const MESHLET_TRIANGLE_COUNT: usize = 44;
    pub const BOUNDS_MIN: usize = 48;
    pub const BOUNDS_MAX: usize = 60;
    pub const VERTEX_OFFSET: usize = 72;
    pub const INDEX_OFFSET: usize = 80;
    pub const SUBMESH_OFFSET: usize = 88;
    pub const MESHLET_OFFSET: usize = 96;
    pub const MESHLET_VERTEX_OFFSET: usize = 104;
    pub const MESHLET_TRIANGLE_OFFSET: usize = 112;
    pub const PAYLOAD_HASH: usize = 120;
    pub const FILE_SIZE: usize = 136;
    pub const LOD_OFFSET: usize = 144;
    pub const LOD_COUNT: usize = 152;
    pub const RESERVED_V2: usize = 156;
}

#[derive(Debug, Clone, PartialEq)]
pub struct MeshSummary {
    pub major: u16,
    pub minor: u16,
    pub flags: u32,
    pub vertex_count: u32,
    pub index_count: u32,
    pub submesh_count: u32,
    pub meshlet_count: u32,
    pub meshlet_vertex_count: u32,
    pub meshlet_triangle_count: u32,
    pub lod_count: u32,
    pub bounds_min: [f32; 3],
    pub bounds_max: [f32; 3],
    pub declared_file_size: u64,
}

#[derive(Debug, Clone, Copy)]
struct Section {
    name: &'static str,
    start: u64,
    end: u64,
}

pub fn parse(bytes: &[u8]) -> Parsed<MeshSummary> {
    let mut ctx = Ctx::new();
    let result = parse_inner(bytes, &mut ctx);
    ctx.finish(result)
}

fn parse_inner(bytes: &[u8], ctx: &mut Ctx) -> ParseResult<MeshSummary> {
    if bytes.len() < MESH_HEADER_SIZE as usize {
        return error(
            "mesh.header-size",
            "cooked mesh is smaller than its 160-byte header",
        );
    }
    if bytes.len() as u64 > MAX_COOKED_BYTES {
        return error(
            "mesh.size-budget",
            format!(
                "cooked mesh is {} bytes, over the {MAX_COOKED_BYTES}-byte cap",
                bytes.len()
            ),
        );
    }

    let magic = u32_at(bytes, field::MAGIC)?;
    if magic != MESH_MAGIC {
        return error(
            "mesh.magic",
            format!("cooked mesh magic is 0x{magic:08x}, expected 0x{MESH_MAGIC:08x}"),
        );
    }
    let major = u16_at(bytes, field::MAJOR)?;
    let minor = u16_at(bytes, field::MINOR)?;
    if major != MESH_MAJOR_V1 && major != MESH_MAJOR_V2 {
        return error(
            "mesh.version-major",
            format!("unsupported cooked mesh major version {major}"),
        );
    }
    if minor > MESH_MINOR {
        return error(
            "mesh.version-minor",
            format!("unsupported cooked mesh minor version {minor}"),
        );
    }
    if major == MESH_MAJOR_V1 {
        ctx.info("mesh.legacy-v1", "legacy v1 mesh: no LOD table is present");
    }
    let header_size = u32_at(bytes, field::HEADER_SIZE)?;
    if u64::from(header_size) != MESH_HEADER_SIZE {
        return error(
            "mesh.header-size-field",
            format!("cooked mesh header_size is {header_size}, expected {MESH_HEADER_SIZE}"),
        );
    }
    let flags = u32_at(bytes, field::FLAGS)?;
    let allowed_flags = if major == MESH_MAJOR_V2 {
        MESH_FLAG_MESHLETS | MESH_FLAG_HLOD_PROXY
    } else {
        MESH_FLAG_MESHLETS
    };
    if flags & !allowed_flags != 0 {
        ctx.warn(
            "mesh.flags",
            format!(
                "unknown mesh flag bits 0x{:08x} are set",
                flags & !allowed_flags
            ),
        );
    }
    let vertex_layout = u32_at(bytes, field::VERTEX_LAYOUT)?;
    let vertex_stride = u32_at(bytes, field::VERTEX_STRIDE)?;
    if vertex_layout != 1 || u64::from(vertex_stride) != MESH_VERTEX_STRIDE {
        return error(
            "mesh.vertex-layout",
            format!(
                "unsupported vertex layout {vertex_layout} / stride {vertex_stride}; expected 1 / {MESH_VERTEX_STRIDE}"
            ),
        );
    }

    let vertex_count = u32_at(bytes, field::VERTEX_COUNT)?;
    let index_count = u32_at(bytes, field::INDEX_COUNT)?;
    let submesh_count = u32_at(bytes, field::SUBMESH_COUNT)?;
    let meshlet_count = u32_at(bytes, field::MESHLET_COUNT)?;
    let meshlet_vertex_count = u32_at(bytes, field::MESHLET_VERTEX_COUNT)?;
    let meshlet_triangle_count = u32_at(bytes, field::MESHLET_TRIANGLE_COUNT)?;
    if vertex_count == 0 || index_count == 0 || submesh_count == 0 {
        return error(
            "mesh.no-geometry",
            "cooked mesh has zero vertices, indices, or submeshes",
        );
    }
    if index_count % 3 != 0 {
        return error(
            "mesh.index-count",
            format!("index count {index_count} is not a multiple of 3"),
        );
    }

    let bounds_min = [
        f32_at(bytes, field::BOUNDS_MIN)?,
        f32_at(bytes, field::BOUNDS_MIN + 4)?,
        f32_at(bytes, field::BOUNDS_MIN + 8)?,
    ];
    let bounds_max = [
        f32_at(bytes, field::BOUNDS_MAX)?,
        f32_at(bytes, field::BOUNDS_MAX + 4)?,
        f32_at(bytes, field::BOUNDS_MAX + 8)?,
    ];
    let stored_file_size = u64_at(bytes, field::FILE_SIZE)?;
    if stored_file_size != bytes.len() as u64 {
        return error(
            "mesh.file-size",
            format!(
                "cooked mesh declares {stored_file_size} bytes but the file is {}",
                bytes.len()
            ),
        );
    }

    let (lod_offset, lod_count) = if major == MESH_MAJOR_V2 {
        let offset = u64_at(bytes, field::LOD_OFFSET)?;
        let count = u32_at(bytes, field::LOD_COUNT)?;
        if count == 0 || count > MAX_MESH_LODS {
            return error(
                "mesh.lod-count",
                format!("LOD count {count} is outside 1..={MAX_MESH_LODS}"),
            );
        }
        let reserved = u32_at(bytes, field::RESERVED_V2)?;
        if reserved != 0 {
            ctx.warn(
                "mesh.reserved",
                format!("v2 header reserved field is 0x{reserved:08x}, expected zero"),
            );
        }
        (offset, count)
    } else {
        for offset in [field::LOD_OFFSET, field::LOD_COUNT, field::RESERVED_V2] {
            let value = u32_at(bytes, offset)?;
            if value != 0 {
                return error(
                    "mesh.v1-reserved",
                    "v1 mesh has nonzero reserved/LOD header bytes",
                );
            }
        }
        (0, 0)
    };
    let _ = lod_offset;

    // Sections are absolute, 16-byte aligned, in declared order, and must fit.
    let mut sections = Vec::new();
    let mut previous_end = MESH_HEADER_SIZE;
    let defs: &[(&'static str, u64, u64, u64)] = if major == MESH_MAJOR_V2 {
        &[
            (
                "submesh",
                u64_at(bytes, field::SUBMESH_OFFSET)?,
                u64::from(submesh_count),
                MESH_SUBMESH_SIZE,
            ),
            ("lod", lod_offset, u64::from(lod_count), MESH_LOD_SIZE),
            (
                "vertex",
                u64_at(bytes, field::VERTEX_OFFSET)?,
                u64::from(vertex_count),
                MESH_VERTEX_STRIDE,
            ),
            (
                "index",
                u64_at(bytes, field::INDEX_OFFSET)?,
                u64::from(index_count),
                4,
            ),
            (
                "meshlet",
                u64_at(bytes, field::MESHLET_OFFSET)?,
                u64::from(meshlet_count),
                MESH_MESHLET_SIZE,
            ),
            (
                "meshlet vertex",
                u64_at(bytes, field::MESHLET_VERTEX_OFFSET)?,
                u64::from(meshlet_vertex_count),
                4,
            ),
            (
                "meshlet triangle",
                u64_at(bytes, field::MESHLET_TRIANGLE_OFFSET)?,
                u64::from(meshlet_triangle_count),
                1,
            ),
        ]
    } else {
        &[
            (
                "submesh",
                u64_at(bytes, field::SUBMESH_OFFSET)?,
                u64::from(submesh_count),
                MESH_SUBMESH_SIZE,
            ),
            (
                "vertex",
                u64_at(bytes, field::VERTEX_OFFSET)?,
                u64::from(vertex_count),
                MESH_VERTEX_STRIDE,
            ),
            (
                "index",
                u64_at(bytes, field::INDEX_OFFSET)?,
                u64::from(index_count),
                4,
            ),
            (
                "meshlet",
                u64_at(bytes, field::MESHLET_OFFSET)?,
                u64::from(meshlet_count),
                MESH_MESHLET_SIZE,
            ),
            (
                "meshlet vertex",
                u64_at(bytes, field::MESHLET_VERTEX_OFFSET)?,
                u64::from(meshlet_vertex_count),
                4,
            ),
            (
                "meshlet triangle",
                u64_at(bytes, field::MESHLET_TRIANGLE_OFFSET)?,
                u64::from(meshlet_triangle_count),
                1,
            ),
        ]
    };

    for &(name, offset, count, element_size) in defs {
        if count == 0 {
            // Optional absent sections may be zero or a spare aligned position.
            if offset != 0
                && (offset % MESH_SECTION_ALIGNMENT != 0
                    || offset < MESH_HEADER_SIZE
                    || offset > stored_file_size)
            {
                return error(
                    "mesh.section-absent",
                    format!("absent {name} section has invalid offset {offset}"),
                );
            }
            continue;
        }
        if offset % MESH_SECTION_ALIGNMENT != 0 || offset < MESH_HEADER_SIZE {
            return error(
                "mesh.section-align",
                format!("{name} section offset {offset} is not 16-byte aligned after the header"),
            );
        }
        if offset < previous_end {
            return error(
                "mesh.section-order",
                format!(
                    "{name} section starts at {offset}, overlapping the previous section end {previous_end}"
                ),
            );
        }
        let Some(end) = range_end(offset, count, element_size, stored_file_size) else {
            return error(
                "mesh.section-truncated",
                format!("{name} section ({count} x {element_size} bytes at {offset}) is truncated"),
            );
        };
        sections.push(Section {
            name,
            start: offset,
            end,
        });
        previous_end = end;
    }

    let stored_hash = hash128_at(bytes, field::PAYLOAD_HASH)?;
    let computed_hash = hash128_zeroed(bytes, field::PAYLOAD_HASH, 16)
        .ok_or_else(|| ParseError::new("mesh.hash-range", "payload hash range is invalid"))?;
    if computed_hash != stored_hash {
        return error(
            "mesh.payload-hash",
            format!("payload hash mismatch: stored {stored_hash}, computed {computed_hash}"),
        );
    }

    for &coordinate in &bounds_min {
        if !coordinate.is_finite() {
            return error(
                "mesh.bounds-nonfinite",
                "mesh bounds_min contains NaN or infinity",
            );
        }
    }
    for &coordinate in &bounds_max {
        if !coordinate.is_finite() {
            return error(
                "mesh.bounds-nonfinite",
                "mesh bounds_max contains NaN or infinity",
            );
        }
    }
    for axis in 0..3 {
        if bounds_min[axis] > bounds_max[axis] {
            return error(
                "mesh.bounds-order",
                format!(
                    "bounds_min[{axis}] {} is greater than bounds_max[{axis}] {}",
                    bounds_min[axis], bounds_max[axis]
                ),
            );
        }
    }

    let section = |name: &str| {
        sections
            .iter()
            .find(|section| section.name == name)
            .copied()
            .ok_or_else(|| {
                ParseError::new("mesh.section-missing", format!("{name} section is missing"))
            })
    };
    let submesh_section = section("submesh")?;
    let vertex_section = section("vertex")?;
    let index_section = section("index")?;

    // Vertices: 16 finite f32 values, with position at +0.
    let mut minimum = [f32::INFINITY; 3];
    let mut maximum = [f32::NEG_INFINITY; 3];
    let vertex_bytes = &bytes[vertex_section.start as usize..vertex_section.end as usize];
    for (index, vertex) in vertex_bytes
        .chunks_exact(MESH_VERTEX_STRIDE as usize)
        .enumerate()
    {
        for field_index in 0..16 {
            let offset = field_index * 4;
            let value = f32_from(vertex, offset);
            if !value.is_finite() {
                return error(
                    "mesh.vertex-nonfinite",
                    format!("vertex {index} component {field_index} is NaN or infinity"),
                );
            }
        }
        for axis in 0..3 {
            let value = f32_from(vertex, axis * 4);
            minimum[axis] = minimum[axis].min(value);
            maximum[axis] = maximum[axis].max(value);
        }
    }

    // Indices address the vertex array directly.
    let index_bytes = &bytes[index_section.start as usize..index_section.end as usize];
    for (triangle_index, index_bytes) in index_bytes.chunks_exact(4).enumerate() {
        let index = u32::from_le_bytes(index_bytes.try_into().expect("4-byte chunk"));
        if index >= vertex_count {
            return error(
                "mesh.index-range",
                format!("index {triangle_index} value {index} is outside 0..{vertex_count}"),
            );
        }
    }
    let mut indices = Vec::with_capacity(index_count as usize);
    for chunk in index_bytes.chunks_exact(4) {
        indices.push(u32::from_le_bytes(chunk.try_into().expect("4-byte chunk")));
    }

    // Submeshes: triangle-aligned ranges inside the index buffer.
    let submesh_bytes = &bytes[submesh_section.start as usize..submesh_section.end as usize];
    let mut submeshes = Vec::with_capacity(submesh_count as usize);
    for (submesh_index, record) in submesh_bytes
        .chunks_exact(MESH_SUBMESH_SIZE as usize)
        .enumerate()
    {
        let first_index = u32::from_le_bytes(record[0..4].try_into().expect("4-byte field"));
        let count = u32::from_le_bytes(record[4..8].try_into().expect("4-byte field"));
        let material_index = u32::from_le_bytes(record[8..12].try_into().expect("4-byte field"));
        let reserved = u32::from_le_bytes(record[12..16].try_into().expect("4-byte field"));
        if reserved != 0 {
            ctx.warn(
                "mesh.submesh-reserved",
                format!(
                    "submesh {submesh_index} reserved field is 0x{reserved:08x}, expected zero"
                ),
            );
        }
        if first_index % 3 != 0 || count % 3 != 0 {
            return error(
                "mesh.submesh-alignment",
                format!(
                    "submesh {submesh_index} range ({first_index}, {count}) is not triangle-aligned"
                ),
            );
        }
        if first_index > index_count || count > index_count - first_index {
            return error(
                "mesh.submesh-range",
                format!(
                    "submesh {submesh_index} range ({first_index}, {count}) is outside {index_count} indices"
                ),
            );
        }
        submeshes.push((first_index, count, material_index));
    }

    if major == MESH_MAJOR_V2 {
        let lod_section = section("lod")?;
        let lod_bytes = &bytes[lod_section.start as usize..lod_section.end as usize];
        type LodState = (u32, u32, u32, u32, u32, u32, f32, f32);
        let mut previous: Option<LodState> = None;
        for (level, record) in lod_bytes.chunks_exact(MESH_LOD_SIZE as usize).enumerate() {
            let first_vertex = u32::from_le_bytes(record[0..4].try_into().expect("4-byte field"));
            let vertex_count_level =
                u32::from_le_bytes(record[4..8].try_into().expect("4-byte field"));
            let first_index = u32::from_le_bytes(record[8..12].try_into().expect("4-byte field"));
            let index_count_level =
                u32::from_le_bytes(record[12..16].try_into().expect("4-byte field"));
            let first_submesh =
                u32::from_le_bytes(record[16..20].try_into().expect("4-byte field"));
            let submesh_count_level =
                u32::from_le_bytes(record[20..24].try_into().expect("4-byte field"));
            let screen_size = f32_from(record, 24);
            let geometric_error = f32_from(record, 28);
            for word in 0..4 {
                let reserved = u32::from_le_bytes(
                    record[32 + word * 4..36 + word * 4]
                        .try_into()
                        .expect("4-byte field"),
                );
                if reserved != 0 {
                    ctx.warn(
                        "mesh.lod-reserved",
                        format!(
                            "LOD {level} reserved word {word} is 0x{reserved:08x}, expected zero"
                        ),
                    );
                }
            }
            if vertex_count_level == 0
                || index_count_level == 0
                || submesh_count_level == 0
                || index_count_level % 3 != 0
                || !screen_size.is_finite()
                || !geometric_error.is_finite()
                || screen_size <= 0.0
                || screen_size > 1.0
                || geometric_error < 0.0
            {
                return error("mesh.lod-record", format!("LOD {level} record is invalid"));
            }
            if first_vertex > vertex_count
                || vertex_count_level > vertex_count - first_vertex
                || first_index > index_count
                || index_count_level > index_count - first_index
                || first_submesh > submesh_count
                || submesh_count_level > submesh_count - first_submesh
            {
                return error(
                    "mesh.lod-range",
                    format!("LOD {level} range is outside its vertex/index/submesh arrays"),
                );
            }
            if level == 0 {
                if first_vertex != 0
                    || first_index != 0
                    || first_submesh != 0
                    || screen_size != 1.0
                    || geometric_error != 0.0
                {
                    return error(
                        "mesh.lod0",
                        "LOD0 must start at the first range with screen_size 1.0 and zero error",
                    );
                }
            } else if let Some((
                previous_first_vertex,
                previous_vertex_count,
                previous_first_index,
                previous_index_count,
                previous_first_submesh,
                previous_submesh_count,
                previous_screen_size,
                previous_error,
            )) = previous
            {
                if first_vertex != previous_first_vertex + previous_vertex_count
                    || first_index != previous_first_index + previous_index_count
                    || first_submesh != previous_first_submesh + previous_submesh_count
                    || vertex_count_level > previous_vertex_count
                    || index_count_level > previous_index_count
                    || screen_size >= previous_screen_size
                    || geometric_error < previous_error
                {
                    return error(
                        "mesh.lod-chain",
                        format!(
                            "LOD {level} is not contiguous and monotonic with LOD {}",
                            level - 1
                        ),
                    );
                }
            }
            for offset in 0..index_count_level {
                let index = indices[(first_index + offset) as usize];
                if index < first_vertex || index >= first_vertex + vertex_count_level {
                    return error(
                        "mesh.lod-index",
                        format!(
                            "LOD {level} index {offset} value {index} leaves vertex range {first_vertex}..{}",
                            first_vertex + vertex_count_level
                        ),
                    );
                }
            }
            for offset in 0..submesh_count_level {
                let (submesh_first, submesh_index_count, _) =
                    submeshes[(first_submesh + offset) as usize];
                if submesh_first < first_index
                    || submesh_index_count > index_count_level - (submesh_first - first_index)
                {
                    return error(
                        "mesh.lod-submesh",
                        format!("LOD {level} submesh {offset} leaves its index range"),
                    );
                }
            }
            previous = Some((
                first_vertex,
                vertex_count_level,
                first_index,
                index_count_level,
                first_submesh,
                submesh_count_level,
                screen_size,
                geometric_error,
            ));
        }
        if let Some((
            first_vertex,
            vertex_count_level,
            first_index,
            index_count_level,
            first_submesh,
            submesh_count_level,
            _,
            _,
        )) = previous
        {
            if first_vertex + vertex_count_level != vertex_count
                || first_index + index_count_level != index_count
                || first_submesh + submesh_count_level != submesh_count
            {
                return error(
                    "mesh.lod-coverage",
                    "LOD chain does not end at the end of the vertex/index/submesh arrays",
                );
            }
        }
    }

    if !close(minimum, bounds_min) || !close(maximum, bounds_max) {
        return error(
            "mesh.bounds-mismatch",
            format!(
                "declared bounds {:?}..{:?} do not match vertex bounds {minimum:?}..{maximum:?}",
                bounds_min, bounds_max
            ),
        );
    }

    let expects_meshlets = flags & MESH_FLAG_MESHLETS != 0;
    if expects_meshlets && meshlet_count == 0 {
        return error(
            "mesh.meshlet-missing",
            "mesh declares the meshlet flag but has no meshlet table",
        );
    }
    if !expects_meshlets && meshlet_count != 0 {
        ctx.warn(
            "mesh.meshlet-flag",
            format!("{meshlet_count} meshlets are present without the meshlet flag"),
        );
    }
    if meshlet_count == 0 && (meshlet_vertex_count != 0 || meshlet_triangle_count != 0) {
        ctx.warn(
            "mesh.meshlet-orphan",
            "meshlet vertex/triangle arrays are present without a meshlet table",
        );
    }
    if meshlet_count != 0 {
        let meshlet_section = section("meshlet")?;
        let meshlet_bytes = &bytes[meshlet_section.start as usize..meshlet_section.end as usize];
        let vertex_section = section("meshlet vertex")?;
        let triangle_section = section("meshlet triangle")?;
        let meshlet_vertices = &bytes[vertex_section.start as usize..vertex_section.end as usize];
        let meshlet_triangles =
            &bytes[triangle_section.start as usize..triangle_section.end as usize];
        for (meshlet_index, record) in meshlet_bytes
            .chunks_exact(MESH_MESHLET_SIZE as usize)
            .enumerate()
        {
            let vertex_offset = u32::from_le_bytes(record[0..4].try_into().expect("4-byte field"));
            let triangle_offset =
                u32::from_le_bytes(record[4..8].try_into().expect("4-byte field"));
            let local_vertex_count =
                u32::from_le_bytes(record[8..12].try_into().expect("4-byte field"));
            let local_triangle_count =
                u32::from_le_bytes(record[12..16].try_into().expect("4-byte field"));
            let center = [
                f32_from(record, 16),
                f32_from(record, 20),
                f32_from(record, 24),
            ];
            let radius = f32_from(record, 28);
            if record[36..40].iter().any(|&byte| byte != 0) {
                ctx.warn(
                    "mesh.meshlet-reserved",
                    format!("meshlet {meshlet_index} reserved bytes are not zero"),
                );
            }
            if !radius.is_finite() || radius < 0.0 || center.iter().any(|value| !value.is_finite())
            {
                return error(
                    "mesh.meshlet-bounds",
                    format!("meshlet {meshlet_index} has non-finite or negative bounds"),
                );
            }
            if local_triangle_count % 3 != 0 {
                return error(
                    "mesh.meshlet-triangle-count",
                    format!(
                        "meshlet {meshlet_index} triangle count {local_triangle_count} is not a multiple of 3"
                    ),
                );
            }
            if vertex_offset > meshlet_vertex_count
                || local_vertex_count > meshlet_vertex_count - vertex_offset
                || triangle_offset > meshlet_triangle_count
                || local_triangle_count > meshlet_triangle_count - triangle_offset
            {
                return error(
                    "mesh.meshlet-range",
                    format!("meshlet {meshlet_index} range is outside the meshlet arrays"),
                );
            }
            for offset in vertex_offset..vertex_offset + local_vertex_count {
                let byte_offset = offset as usize * 4;
                let vertex = u32::from_le_bytes(
                    meshlet_vertices[byte_offset..byte_offset + 4]
                        .try_into()
                        .expect("4-byte field"),
                );
                if vertex >= vertex_count {
                    return error(
                        "mesh.meshlet-vertex-range",
                        format!(
                            "meshlet {meshlet_index} references mesh vertex {vertex}, outside 0..{vertex_count}"
                        ),
                    );
                }
            }
            for offset in triangle_offset..triangle_offset + local_triangle_count {
                let micro_index = meshlet_triangles[offset as usize];
                if u32::from(micro_index) >= local_vertex_count {
                    return error(
                        "mesh.meshlet-microindex",
                        format!(
                            "meshlet {meshlet_index} micro-index {micro_index} is outside its {local_vertex_count} local vertices"
                        ),
                    );
                }
            }
        }
    }

    // Only zero padding may sit between the header and sections or after the
    // last section. A nonzero byte there is an unreported payload.
    let ranges: Vec<(u64, u64)> = sections
        .iter()
        .map(|section| (section.start, section.end))
        .collect();
    if let Some((offset, byte)) =
        first_nonzero_gap(bytes, MESH_HEADER_SIZE, stored_file_size, &ranges)
    {
        ctx.warn(
            "mesh.padding-nonzero",
            format!("nonzero byte 0x{byte:02x} in padding at offset {offset}"),
        );
    }
    if let Some(last) = sections.last() {
        if last.end != stored_file_size {
            ctx.warn(
                "mesh.trailing-bytes",
                format!(
                    "{} unused bytes follow the final section at {}",
                    stored_file_size - last.end,
                    last.end
                ),
            );
        }
    }

    Ok(MeshSummary {
        major,
        minor,
        flags,
        vertex_count,
        index_count,
        submesh_count,
        meshlet_count,
        meshlet_vertex_count,
        meshlet_triangle_count,
        lod_count,
        bounds_min,
        bounds_max,
        declared_file_size: stored_file_size,
    })
}

fn f32_from(bytes: &[u8], offset: usize) -> f32 {
    f32::from_le_bytes(
        bytes[offset..offset + 4]
            .try_into()
            .expect("4-byte field in a validated section"),
    )
}

fn close(a: [f32; 3], b: [f32; 3]) -> bool {
    (0..3).all(|axis| {
        let scale = 1.0f32.max(a[axis].abs()).max(b[axis].abs());
        (a[axis] - b[axis]).abs() <= scale * 1.0e-4
    })
}
