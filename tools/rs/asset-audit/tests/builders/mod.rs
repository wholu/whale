//! Deterministic binary fixtures shared by the integration tests.
//!
//! Builders use the public hash helpers and the documented layouts. Corrupt
//! variants are produced by mutating a valid fixture and resealing the hash
//! where the parser is expected to reach a semantic check.

#![allow(dead_code)]

use whale_asset_audit::hash::{Hash128, hash128, hash128_combine, hash128_zeroed};

pub fn align_up(value: usize, alignment: usize) -> usize {
    (value + alignment - 1) & !(alignment - 1)
}

pub fn put_u16(bytes: &mut [u8], offset: usize, value: u16) {
    bytes[offset..offset + 2].copy_from_slice(&value.to_le_bytes());
}

pub fn put_u32(bytes: &mut [u8], offset: usize, value: u32) {
    bytes[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
}

pub fn put_u64(bytes: &mut [u8], offset: usize, value: u64) {
    bytes[offset..offset + 8].copy_from_slice(&value.to_le_bytes());
}

pub fn put_hash(bytes: &mut [u8], offset: usize, hash: Hash128) {
    bytes[offset..offset + 16].copy_from_slice(&hash.to_bytes_le());
}

pub fn read_u32(bytes: &[u8], offset: usize) -> u32 {
    u32::from_le_bytes(bytes[offset..offset + 4].try_into().unwrap())
}

pub fn read_u64(bytes: &[u8], offset: usize) -> u64 {
    u64::from_le_bytes(bytes[offset..offset + 8].try_into().unwrap())
}

// ---------------------------------------------------------------------------
// Mesh
// ---------------------------------------------------------------------------

fn pushed_f32(bytes: &mut Vec<u8>, value: f32) {
    bytes.extend_from_slice(&value.to_le_bytes());
}

fn push_vertex(bytes: &mut Vec<u8>, position: [f32; 3], uv: [f32; 2], tangent: [f32; 4]) {
    for value in position {
        pushed_f32(bytes, value);
    }
    for value in [0.0, 0.0, 1.0] {
        pushed_f32(bytes, value);
    }
    for value in uv {
        pushed_f32(bytes, value);
    }
    for value in tangent {
        pushed_f32(bytes, value);
    }
    for value in [0.0, 0.0, 0.0, 0.0] {
        pushed_f32(bytes, value);
    }
    for value in [1.0, 0.0, 0.0, 0.0] {
        pushed_f32(bytes, value);
    }
}

/// Builds a three-vertex triangle. `version` is 1 or 2; `flags` is written as
/// given (so tests can create flag/count disagreements). `with_meshlet`
/// controls whether the optional meshlet sections exist.
pub fn build_mesh(version: u16, flags: u32, with_meshlet: bool) -> Vec<u8> {
    let mut vertices = Vec::new();
    push_vertex(
        &mut vertices,
        [0.0, 0.0, 0.0],
        [0.0, 0.0],
        [1.0, 0.0, 0.0, 1.0],
    );
    push_vertex(
        &mut vertices,
        [1.0, 0.0, 0.0],
        [1.0, 0.0],
        [1.0, 0.0, 0.0, 1.0],
    );
    push_vertex(
        &mut vertices,
        [0.0, 1.0, 0.0],
        [0.0, 1.0],
        [1.0, 0.0, 0.0, 1.0],
    );
    assert_eq!(vertices.len(), 3 * 80);

    let indices: Vec<u32> = vec![0, 1, 2];
    let mut submesh = Vec::new();
    for value in [0u32, 3, 0, 0] {
        submesh.extend_from_slice(&value.to_le_bytes());
    }
    let mut lod = Vec::new();
    for value in [0u32, 3, 0, 3, 0, 1] {
        lod.extend_from_slice(&value.to_le_bytes());
    }
    lod.extend_from_slice(&1.0f32.to_le_bytes());
    lod.extend_from_slice(&0.0f32.to_le_bytes());
    lod.extend_from_slice(&[0u8; 16]);

    let mut meshlet = Vec::new();
    let mut meshlet_vertices = Vec::new();
    let mut meshlet_triangles = Vec::new();
    if with_meshlet {
        for value in [0u32, 0, 3, 3] {
            meshlet.extend_from_slice(&value.to_le_bytes());
        }
        for value in [0.5f32, 0.5, 0.0, 1.0] {
            meshlet.extend_from_slice(&value.to_le_bytes());
        }
        meshlet.extend_from_slice(&[0, 0, 127, 0]);
        meshlet.extend_from_slice(&[0u8; 4]);
        for value in [0u32, 1, 2] {
            meshlet_vertices.extend_from_slice(&value.to_le_bytes());
        }
        meshlet_triangles.extend_from_slice(&[0u8, 1, 2]);
    }

    let mut offset = 160usize;
    let submesh_offset = offset;
    offset += submesh.len();
    let lod_offset = if version >= 2 {
        offset = align_up(offset, 16);
        let value = offset;
        offset += lod.len();
        value
    } else {
        0
    };
    offset = align_up(offset, 16);
    let vertex_offset = offset;
    offset += vertices.len();
    offset = align_up(offset, 16);
    let index_offset = offset;
    offset += indices.len() * 4;
    let (meshlet_offset, meshlet_vertex_offset, meshlet_triangle_offset) = if with_meshlet {
        offset = align_up(offset, 16);
        let meshlet_offset = offset;
        offset += meshlet.len();
        offset = align_up(offset, 16);
        let meshlet_vertex_offset = offset;
        offset += meshlet_vertices.len();
        offset = align_up(offset, 16);
        let meshlet_triangle_offset = offset;
        offset += meshlet_triangles.len();
        (
            meshlet_offset,
            meshlet_vertex_offset,
            meshlet_triangle_offset,
        )
    } else {
        (0, 0, 0)
    };
    let file_size = offset;

    let mut bytes = vec![0u8; file_size];
    put_u32(&mut bytes, 0, 0x4D4C_4857); // "WHLM" little-endian, matches C++ kCookedMeshMagic
    put_u16(&mut bytes, 4, version);
    put_u16(&mut bytes, 6, 0);
    put_u32(&mut bytes, 8, 160);
    put_u32(&mut bytes, 12, flags);
    put_u32(&mut bytes, 16, 1);
    put_u32(&mut bytes, 20, 80);
    put_u32(&mut bytes, 24, 3);
    put_u32(&mut bytes, 28, 3);
    put_u32(&mut bytes, 32, 1);
    put_u32(&mut bytes, 36, if with_meshlet { 1 } else { 0 });
    put_u32(&mut bytes, 40, if with_meshlet { 3 } else { 0 });
    put_u32(&mut bytes, 44, if with_meshlet { 3 } else { 0 });
    for (index, value) in [0.0f32, 0.0, 0.0].into_iter().enumerate() {
        put_u32(&mut bytes, 48 + index * 4, value.to_bits());
    }
    for (index, value) in [1.0f32, 1.0, 0.0].into_iter().enumerate() {
        put_u32(&mut bytes, 60 + index * 4, value.to_bits());
    }
    put_u64(&mut bytes, 72, vertex_offset as u64);
    put_u64(&mut bytes, 80, index_offset as u64);
    put_u64(&mut bytes, 88, submesh_offset as u64);
    put_u64(&mut bytes, 96, meshlet_offset as u64);
    put_u64(&mut bytes, 104, meshlet_vertex_offset as u64);
    put_u64(&mut bytes, 112, meshlet_triangle_offset as u64);
    put_u64(&mut bytes, 136, file_size as u64);
    if version >= 2 {
        put_u64(&mut bytes, 144, lod_offset as u64);
        put_u32(&mut bytes, 152, 1);
    }
    bytes[submesh_offset..submesh_offset + submesh.len()].copy_from_slice(&submesh);
    if version >= 2 {
        bytes[lod_offset..lod_offset + lod.len()].copy_from_slice(&lod);
    }
    bytes[vertex_offset..vertex_offset + vertices.len()].copy_from_slice(&vertices);
    for (index, value) in indices.iter().enumerate() {
        put_u32(&mut bytes, index_offset + index * 4, *value);
    }
    if with_meshlet {
        bytes[meshlet_offset..meshlet_offset + meshlet.len()].copy_from_slice(&meshlet);
        bytes[meshlet_vertex_offset..meshlet_vertex_offset + meshlet_vertices.len()]
            .copy_from_slice(&meshlet_vertices);
        bytes[meshlet_triangle_offset..meshlet_triangle_offset + meshlet_triangles.len()]
            .copy_from_slice(&meshlet_triangles);
    }
    reseal_mesh(&mut bytes);
    bytes
}

pub fn reseal_mesh(bytes: &mut [u8]) {
    if bytes.len() >= 144 {
        let length = bytes.len() as u64;
        put_u64(bytes, 136, length);
    }
    put_u64(bytes, 120, 0);
    put_u64(bytes, 128, 0);
    if bytes.len() >= 136 {
        let hash = hash128_zeroed(bytes, 120, 16).unwrap();
        put_hash(bytes, 120, hash);
    }
}

// ---------------------------------------------------------------------------
// Texture
// ---------------------------------------------------------------------------

fn texture_layout(format: u32) -> (u32, u32, u32) {
    match format {
        1 => (1, 1, 4),
        2..=4 => (4, 4, 16),
        5 => (6, 6, 16),
        _ => (1, 1, 4),
    }
}

pub fn mip_size(format: u32, width: u32, height: u32) -> u64 {
    let (block_width, block_height, bytes_per_block) = texture_layout(format);
    let blocks_x = (u64::from(width) + u64::from(block_width) - 1) / u64::from(block_width);
    let blocks_y = (u64::from(height) + u64::from(block_height) - 1) / u64::from(block_height);
    blocks_x * u64::from(bytes_per_block) * blocks_y
}

pub fn row_pitch(format: u32, width: u32) -> u32 {
    let (block_width, _, bytes_per_block) = texture_layout(format);
    let blocks_x = (u64::from(width) + u64::from(block_width) - 1) / u64::from(block_width);
    (blocks_x * u64::from(bytes_per_block)) as u32
}

pub fn build_texture(format: u32, width: u32, height: u32, mip_count: u32) -> Vec<u8> {
    let mut widths = Vec::new();
    let mut heights = Vec::new();
    for level in 0..mip_count {
        widths.push((width >> level).max(1));
        heights.push((height >> level).max(1));
    }
    let table_end = 128 + 32 * mip_count as usize;
    let mut offset = align_up(table_end, 64);
    let mut offsets = Vec::new();
    let mut sizes = Vec::new();
    for level in 0..mip_count as usize {
        let size = mip_size(format, widths[level], heights[level]) as usize;
        offsets.push(offset);
        sizes.push(size);
        offset = align_up(offset + size, 64);
    }
    let file_size = offset;
    let mut bytes = vec![0u8; file_size];
    put_u32(&mut bytes, 0, 0x544C_4857); // "WHLT" little-endian, matches C++ kCookedTextureMagic
    put_u16(&mut bytes, 4, 1);
    put_u16(&mut bytes, 6, 0);
    put_u32(&mut bytes, 8, 128);
    put_u32(&mut bytes, 12, 0);
    put_u32(&mut bytes, 16, format);
    put_u32(&mut bytes, 20, width);
    put_u32(&mut bytes, 24, height);
    put_u32(&mut bytes, 28, mip_count);
    put_u32(&mut bytes, 32, 1);
    put_u32(&mut bytes, 36, 0);
    put_u32(&mut bytes, 40, 128);
    let (block_width, block_height, bytes_per_block) = texture_layout(format);
    put_u32(&mut bytes, 44, block_width);
    put_u32(&mut bytes, 48, block_height);
    put_u32(&mut bytes, 52, bytes_per_block);
    put_u64(&mut bytes, 56, 128);
    put_u64(&mut bytes, 64, offsets[0] as u64);
    put_u64(&mut bytes, 72, file_size as u64);
    for level in 0..mip_count as usize {
        let record = 128 + level * 32;
        put_u32(&mut bytes, record, widths[level]);
        put_u32(&mut bytes, record + 4, heights[level]);
        put_u64(&mut bytes, record + 8, offsets[level] as u64);
        put_u64(&mut bytes, record + 16, sizes[level] as u64);
        put_u32(&mut bytes, record + 24, row_pitch(format, widths[level]));
        put_u32(&mut bytes, record + 28, 0);
        for byte in &mut bytes[offsets[level]..offsets[level] + sizes[level]] {
            *byte = 0x11u8.wrapping_add(level as u8);
        }
    }
    reseal_texture(&mut bytes);
    bytes
}

pub fn reseal_texture(bytes: &mut [u8]) {
    put_u64(bytes, 80, 0);
    put_u64(bytes, 88, 0);
    let length = bytes.len() as u64;
    put_u64(bytes, 72, length);
    let hash = hash128_zeroed(bytes, 80, 16).unwrap();
    put_hash(bytes, 80, hash);
}

// ---------------------------------------------------------------------------
// Manifest
// ---------------------------------------------------------------------------

#[derive(Clone)]
pub struct ProductSpec {
    pub kind: u32,
    pub sub: u32,
    pub codec: u32,
    pub size: u64,
    pub path: String,
}

impl ProductSpec {
    pub fn mesh(path: impl Into<String>) -> Self {
        Self {
            kind: 0,
            sub: 0,
            codec: 0,
            size: 128,
            path: path.into(),
        }
    }
}

#[derive(Clone)]
pub struct AssetSpec {
    pub id: (u64, u64),
    pub name: String,
    pub source: String,
    pub flags: u32,
    pub importer: String,
    pub products: Vec<ProductSpec>,
    pub source_dependencies: Vec<String>,
    pub dependencies: Vec<(u64, u64, u32, u32)>,
}

impl AssetSpec {
    pub fn cube() -> Self {
        Self {
            id: (1, 2),
            name: "Cube".to_owned(),
            source: "assets/cube.gltf".to_owned(),
            flags: 0,
            importer: "gltf".to_owned(),
            products: vec![ProductSpec::mesh("meshes/cube.kmesh")],
            source_dependencies: Vec::new(),
            dependencies: Vec::new(),
        }
    }
}

fn push_u32(bytes: &mut Vec<u8>, value: u32) {
    bytes.extend_from_slice(&value.to_le_bytes());
}

fn push_u64(bytes: &mut Vec<u8>, value: u64) {
    bytes.extend_from_slice(&value.to_le_bytes());
}

fn push_hash(bytes: &mut Vec<u8>, hash: Hash128) {
    push_u64(bytes, hash.hi);
    push_u64(bytes, hash.lo);
}

fn push_string(bytes: &mut Vec<u8>, value: &str) {
    push_u32(bytes, value.len() as u32);
    bytes.extend_from_slice(value.as_bytes());
}

pub fn build_manifest(assets: &[AssetSpec]) -> Vec<u8> {
    let package = "test-package";
    let platform = "windows";
    let profile = "test";
    let cooker = "whale_cook test";
    let mut payload = Vec::new();
    push_string(&mut payload, package);
    push_string(&mut payload, platform);
    push_string(&mut payload, profile);
    push_string(&mut payload, cooker);
    for asset in assets {
        push_u64(&mut payload, asset.id.0);
        push_u64(&mut payload, asset.id.1);
        push_u64(&mut payload, 4096);
        push_hash(&mut payload, hash128(asset.name.as_bytes()));
        push_u32(&mut payload, 1);
        push_u32(&mut payload, asset.flags);
        push_u32(&mut payload, asset.importer.len() as u32);
        push_u32(&mut payload, asset.name.len() as u32);
        push_u32(&mut payload, asset.source.len() as u32);
        push_u32(&mut payload, asset.products.len() as u32);
        push_u32(&mut payload, asset.source_dependencies.len() as u32);
        push_u32(&mut payload, asset.dependencies.len() as u32);
        push_u32(&mut payload, 0);
        push_string(&mut payload, &asset.importer);
        push_string(&mut payload, &asset.name);
        push_string(&mut payload, &asset.source);
        for product in &asset.products {
            push_u32(&mut payload, product.kind);
            push_u32(&mut payload, product.sub);
            push_u32(&mut payload, product.codec);
            push_u64(&mut payload, product.size);
            push_hash(&mut payload, hash128(product.path.as_bytes()));
            push_u32(&mut payload, product.path.len() as u32);
            push_u32(&mut payload, 0);
            push_string(&mut payload, &product.path);
        }
        for dependency in &asset.source_dependencies {
            push_u64(&mut payload, 32);
            push_hash(&mut payload, hash128(dependency.as_bytes()));
            push_u32(&mut payload, dependency.len() as u32);
            push_u32(&mut payload, 0);
            push_string(&mut payload, dependency);
        }
        for dependency in &asset.dependencies {
            push_u64(&mut payload, dependency.0);
            push_u64(&mut payload, dependency.1);
            push_u32(&mut payload, dependency.2);
            push_u32(&mut payload, dependency.3);
        }
    }
    let hash = hash128(&payload);
    let mut bytes = vec![0u8; 64 + payload.len()];
    bytes[0..8].copy_from_slice(b"WHLMANIF");
    put_u16(&mut bytes, 8, 1);
    put_u16(&mut bytes, 10, 0);
    put_u32(&mut bytes, 12, 0);
    put_u32(&mut bytes, 16, package.len() as u32);
    put_u32(&mut bytes, 20, assets.len() as u32);
    put_u32(&mut bytes, 24, 0);
    put_u32(&mut bytes, 28, 0);
    put_u64(&mut bytes, 32, payload.len() as u64);
    put_hash(&mut bytes, 40, hash);
    let length = bytes.len() as u64;
    put_u64(&mut bytes, 56, length);
    bytes[64..].copy_from_slice(&payload);
    bytes
}

pub fn reseal_manifest(bytes: &mut [u8]) {
    let payload = bytes[64..].to_vec();
    put_u64(bytes, 32, payload.len() as u64);
    put_hash(bytes, 40, hash128(&payload));
    let length = bytes.len() as u64;
    put_u64(bytes, 56, length);
}

// ---------------------------------------------------------------------------
// Pak
// ---------------------------------------------------------------------------

#[derive(Clone)]
pub struct PakSpec {
    pub path: String,
    pub id: (u64, u64),
    pub kind: u32,
    pub sub: u32,
    pub data: Vec<u8>,
    pub compress: bool,
    pub delta_base: Option<Vec<u8>>,
}

impl PakSpec {
    pub fn plain(path: impl Into<String>, id: (u64, u64), data: Vec<u8>) -> Self {
        Self {
            path: path.into(),
            id,
            kind: 0,
            sub: 0,
            data,
            compress: false,
            delta_base: None,
        }
    }
}

fn zstd_compress(data: &[u8]) -> Vec<u8> {
    let mut compressor = zstd::bulk::Compressor::new(3).unwrap();
    compressor.compress(data).unwrap()
}

pub fn build_delta(base: &[u8], new: &[u8]) -> Vec<u8> {
    let mut compressor = zstd::bulk::Compressor::with_dictionary(3, base).unwrap();
    let frame = compressor.compress(new).unwrap();
    let mut delta = vec![0u8; 64];
    delta[0..4].copy_from_slice(b"WHLD");
    delta[4] = 1;
    delta[5] = 1;
    put_u64(&mut delta, 8, base.len() as u64);
    put_u64(&mut delta, 16, new.len() as u64);
    put_hash(&mut delta, 24, hash128(base));
    put_u64(&mut delta, 40, frame.len() as u64);
    delta.extend_from_slice(&frame);
    delta
}

pub fn build_pak(specs: &[PakSpec], minor: u16) -> Vec<u8> {
    let mut prepared: Vec<PakSpec> = specs.to_vec();
    prepared.sort_by(|a, b| {
        (a.id.0, a.id.1, a.kind, a.sub, &a.path).cmp(&(b.id.0, b.id.1, b.kind, b.sub, &b.path))
    });

    let mut payloads: Vec<Vec<u8>> = Vec::new();
    let mut codecs: Vec<u8> = Vec::new();
    let mut raw_sizes: Vec<u64> = Vec::new();
    for spec in &prepared {
        let raw_size = spec.data.len() as u64;
        let mut payload = if spec.compress {
            let compressed = zstd_compress(&spec.data);
            if compressed.len() < spec.data.len() {
                compressed
            } else {
                spec.data.clone()
            }
        } else {
            spec.data.clone()
        };
        let mut codec = if payload.len() < spec.data.len() {
            1
        } else {
            0
        };
        if let Some(base) = &spec.delta_base {
            let delta = build_delta(base, &spec.data);
            if delta.len() < payload.len() {
                payload = delta;
                codec = 2;
            }
        }
        payloads.push(payload);
        codecs.push(codec);
        raw_sizes.push(raw_size);
    }

    let mut offset = 112usize;
    let mut offsets = Vec::new();
    for payload in &payloads {
        offset = align_up(offset, 16);
        offsets.push(offset);
        offset += payload.len();
    }
    let strings_offset = align_up(offset, 16);
    let mut strings = Vec::new();
    let mut name_offsets = Vec::new();
    for spec in &prepared {
        name_offsets.push(strings.len() as u32);
        strings.extend_from_slice(spec.path.as_bytes());
    }
    let index_offset = align_up(strings_offset + strings.len(), 16);
    let index_size = prepared.len() * 96;
    let file_size = index_offset + index_size;
    let mut bytes = vec![0u8; file_size];
    bytes[0..8].copy_from_slice(b"WHLPAK\0\0");
    put_u16(&mut bytes, 8, 1);
    put_u16(&mut bytes, 10, minor);
    put_u32(&mut bytes, 12, 0);
    put_u32(&mut bytes, 16, prepared.len() as u32);
    put_u32(&mut bytes, 20, 0);
    put_u64(&mut bytes, 24, index_offset as u64);
    put_u64(&mut bytes, 32, index_size as u64);
    put_u64(&mut bytes, 40, strings_offset as u64);
    put_u64(&mut bytes, 48, strings.len() as u64);
    put_u64(&mut bytes, 56, 112);
    for (entry, spec) in prepared.iter().enumerate() {
        let record = index_offset + entry * 96;
        put_u64(&mut bytes, record, spec.id.0);
        put_u64(&mut bytes, record + 8, spec.id.1);
        put_u32(&mut bytes, record + 16, spec.kind);
        put_u32(&mut bytes, record + 20, spec.sub);
        put_u64(&mut bytes, record + 24, offsets[entry] as u64);
        put_u64(&mut bytes, record + 32, payloads[entry].len() as u64);
        put_u64(&mut bytes, record + 40, raw_sizes[entry]);
        put_hash(&mut bytes, record + 48, hash128(&spec.data));
        put_hash(&mut bytes, record + 64, hash128(spec.path.as_bytes()));
        put_u32(&mut bytes, record + 80, name_offsets[entry]);
        put_u32(&mut bytes, record + 84, spec.path.len() as u32);
        put_u32(&mut bytes, record + 88, 16);
        bytes[record + 92] = codecs[entry];
        bytes[record + 93] = 0;
        bytes[record + 94] = 0;
        bytes[record + 95] = 0;
    }
    for (entry, payload) in payloads.iter().enumerate() {
        bytes[offsets[entry]..offsets[entry] + payload.len()].copy_from_slice(payload);
    }
    bytes[strings_offset..strings_offset + strings.len()].copy_from_slice(&strings);
    reseal_pak(&mut bytes);
    bytes
}

pub fn reseal_pak(bytes: &mut [u8]) {
    let index_offset = read_u64(bytes, 24) as usize;
    let index_size = read_u64(bytes, 32) as usize;
    let strings_offset = read_u64(bytes, 40) as usize;
    let strings_size = read_u64(bytes, 48) as usize;
    let index_hash = hash128(&bytes[index_offset..index_offset + index_size]);
    let strings_hash = hash128(&bytes[strings_offset..strings_offset + strings_size]);
    put_hash(bytes, 72, index_hash);
    put_hash(bytes, 88, strings_hash);
    put_u64(bytes, 64, hash128_combine(index_hash, strings_hash).hi);
}

// ---------------------------------------------------------------------------
// Patch manifest
// ---------------------------------------------------------------------------

pub fn build_patch_manifest(
    sequence: u64,
    change_path: &str,
    removal_path: Option<&str>,
) -> Vec<u8> {
    build_patch_manifest_with_kinds(sequence, change_path, removal_path, 0, 1)
}

pub fn build_patch_manifest_with_kinds(
    sequence: u64,
    change_path: &str,
    removal_path: Option<&str>,
    change_kind: u32,
    removal_kind: u32,
) -> Vec<u8> {
    let mut payload = Vec::new();
    push_u64(&mut payload, sequence);
    push_u64(&mut payload, 0x1122_3344_5566_7788);
    push_u64(&mut payload, 0x99aa_bbcc_ddee_ff00);
    push_hash(&mut payload, Hash128::new(1, 2));
    push_hash(&mut payload, Hash128::default());
    push_string(&mut payload, "test-package");
    push_string(&mut payload, "windows");
    push_u32(&mut payload, 1);
    push_u32(&mut payload, if removal_path.is_some() { 1 } else { 0 });
    push_string(&mut payload, change_path);
    push_u64(&mut payload, 7);
    push_u64(&mut payload, 8);
    push_u32(&mut payload, change_kind);
    push_u32(&mut payload, 0);
    push_u32(&mut payload, 1);
    push_u32(&mut payload, 0);
    push_u64(&mut payload, 100);
    push_hash(&mut payload, hash128(b"new product"));
    if let Some(removal) = removal_path {
        push_string(&mut payload, removal);
        push_u64(&mut payload, 9);
        push_u64(&mut payload, 10);
        push_u32(&mut payload, removal_kind);
        push_u32(&mut payload, 0);
    }
    let chain_hash = hash128(&payload);
    let mut bytes = vec![0u8; 64 + payload.len()];
    bytes[0..8].copy_from_slice(b"WHLPATCH");
    put_u16(&mut bytes, 8, 1);
    put_u16(&mut bytes, 10, 0);
    put_u32(&mut bytes, 12, 0);
    put_u64(&mut bytes, 16, payload.len() as u64);
    put_hash(&mut bytes, 24, chain_hash);
    let length = bytes.len() as u64;
    put_u64(&mut bytes, 40, length);
    bytes[64..].copy_from_slice(&payload);
    bytes
}

pub fn reseal_patch(bytes: &mut [u8]) {
    let payload = bytes[64..].to_vec();
    put_u64(bytes, 16, payload.len() as u64);
    put_hash(bytes, 24, hash128(&payload));
    let length = bytes.len() as u64;
    put_u64(bytes, 40, length);
}
