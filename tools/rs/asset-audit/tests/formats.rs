mod builders;

use builders::*;
use whale_asset_audit::diag::{Parsed, Severity};
use whale_asset_audit::{PakLayer, manifest, mesh, pak, patch, texture};

fn has_code<T>(parsed: &Parsed<T>, code: &str) -> bool {
    parsed
        .diagnostics
        .iter()
        .any(|diagnostic| diagnostic.code == code)
}

fn assert_invalid<T>(parsed: &Parsed<T>, code: &str) {
    assert!(parsed.summary.is_none(), "expected rejection with {code}");
    assert!(
        parsed
            .diagnostics
            .iter()
            .any(|diagnostic| diagnostic.severity == Severity::Error && diagnostic.code == code),
        "expected error {code}, got {:?}",
        parsed.diagnostics
    );
}

fn assert_warning<T>(parsed: &Parsed<T>, code: &str) {
    assert!(
        parsed.summary.is_some(),
        "expected a summary with warning {code}"
    );
    assert!(
        parsed
            .diagnostics
            .iter()
            .any(|diagnostic| diagnostic.severity == Severity::Warning && diagnostic.code == code),
        "expected warning {code}, got {:?}",
        parsed.diagnostics
    );
}

fn fuzz_no_panic(label: &str, bytes: &[u8], parse: impl Fn(&[u8])) {
    let mut state = 0x9E37_79B9_7F4A_7C15u64 ^ (label.len() as u64);
    for iteration in 0..2000 {
        let mut data = bytes.to_vec();
        let mutations = 1 + (iteration % 4);
        for _ in 0..mutations {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            let index = (state as usize) % data.len();
            data[index] ^= ((state >> 32) as u8) | 1;
        }
        parse(&data);
    }
    for length in 0..bytes.len().min(512) {
        parse(&bytes[..length]);
    }
    parse(&[]);
}

// The cooked magics are declared once in C++ (FormatMagic.h) as the little-endian
// u32 of "WHLM"/"WHLT". When the project was renamed from ELN the Rust constants
// were left behind: the detector sniffed "WHLM" but the parsers demanded "ELNM",
// so every real .kmesh/.ktex was rejected. Pin the byte spelling here so a future
// rename cannot split the detector from the parsers again.
#[test]
fn cooked_magics_match_the_cpp_format_magic() {
    assert_eq!(mesh::MESH_MAGIC, u32::from_le_bytes(*b"WHLM"));
    assert_eq!(texture::TEXTURE_MAGIC, u32::from_le_bytes(*b"WHLT"));
    assert_eq!(&build_mesh(2, 0, false)[..4], b"WHLM");
    assert_eq!(&build_texture(1, 4, 4, 1)[..4], b"WHLT");
}

// ---------------------------------------------------------------------------
// Mesh
// ---------------------------------------------------------------------------

#[test]
fn mesh_v2_with_meshlet_is_valid() {
    let parsed = mesh::parse(&build_mesh(2, 1, true));
    let summary = parsed.summary.expect("valid mesh");
    assert_eq!(summary.major, 2);
    assert_eq!(summary.vertex_count, 3);
    assert_eq!(summary.index_count, 3);
    assert_eq!(summary.lod_count, 1);
    assert_eq!(summary.meshlet_count, 1);
    assert_eq!(parsed.diagnostics, Vec::new());
}

#[test]
fn mesh_v1_legacy_is_valid() {
    let parsed = mesh::parse(&build_mesh(1, 0, false));
    let summary = parsed.summary.expect("valid v1 mesh");
    assert_eq!(summary.major, 1);
    assert_eq!(summary.lod_count, 0);
    assert!(
        parsed
            .diagnostics
            .iter()
            .any(|diagnostic| diagnostic.code == "mesh.legacy-v1")
    );
}

#[test]
fn mesh_rejects_magic_version_hash_and_truncation() {
    let mut bytes = build_mesh(2, 1, true);
    bytes[0] ^= 0xff;
    assert_invalid(&mesh::parse(&bytes), "mesh.magic");

    let mut bytes = build_mesh(2, 1, true);
    put_u16(&mut bytes, 4, 3);
    assert_invalid(&mesh::parse(&bytes), "mesh.version-major");

    let mut bytes = build_mesh(2, 1, true);
    let vertex_offset = read_u64(&bytes, 72) as usize;
    bytes[vertex_offset + 4] ^= 0x80;
    assert_invalid(&mesh::parse(&bytes), "mesh.payload-hash");

    let mut bytes = build_mesh(2, 1, true);
    bytes.truncate(64);
    assert_invalid(&mesh::parse(&bytes), "mesh.header-size");
}

#[test]
fn mesh_rejects_section_alignment_order_and_truncation() {
    let mut bytes = build_mesh(2, 1, true);
    let vertex_offset = read_u64(&bytes, 72);
    put_u64(&mut bytes, 72, vertex_offset + 1);
    assert_invalid(&mesh::parse(&bytes), "mesh.section-align");

    let mut bytes = build_mesh(2, 1, true);
    let vertex_offset = read_u64(&bytes, 72);
    put_u64(&mut bytes, 80, vertex_offset);
    assert_invalid(&mesh::parse(&bytes), "mesh.section-order");

    let mut bytes = build_mesh(2, 1, true);
    put_u32(&mut bytes, 24, 100_000);
    assert_invalid(&mesh::parse(&bytes), "mesh.section-truncated");

    // A 64-bit offset must not be truncated to its low 32 bits. If it were,
    // the high bits would silently point the parser at the wrong section.
    let mut bytes = build_mesh(2, 1, true);
    let vertex_offset = read_u64(&bytes, 72);
    put_u64(&mut bytes, 72, vertex_offset | (1u64 << 32));
    reseal_mesh(&mut bytes);
    assert_invalid(&mesh::parse(&bytes), "mesh.section-truncated");
}

#[test]
fn mesh_rejects_semantic_geometry_errors() {
    let mut bytes = build_mesh(2, 1, true);
    let vertex_offset = read_u64(&bytes, 72) as usize;
    put_u32(&mut bytes, vertex_offset, f32::NAN.to_bits());
    reseal_mesh(&mut bytes);
    assert_invalid(&mesh::parse(&bytes), "mesh.vertex-nonfinite");

    let mut bytes = build_mesh(2, 1, true);
    put_u32(&mut bytes, 60, 2.0f32.to_bits());
    reseal_mesh(&mut bytes);
    assert_invalid(&mesh::parse(&bytes), "mesh.bounds-mismatch");

    let mut bytes = build_mesh(2, 1, true);
    let index_offset = read_u64(&bytes, 80) as usize;
    put_u32(&mut bytes, index_offset + 4, 9);
    reseal_mesh(&mut bytes);
    assert_invalid(&mesh::parse(&bytes), "mesh.index-range");

    let mut bytes = build_mesh(2, 1, true);
    let submesh_offset = read_u64(&bytes, 88) as usize;
    put_u32(&mut bytes, submesh_offset + 4, 6);
    reseal_mesh(&mut bytes);
    assert_invalid(&mesh::parse(&bytes), "mesh.submesh-range");

    let mut bytes = build_mesh(2, 1, true);
    let lod_offset = read_u64(&bytes, 144) as usize;
    put_u32(&mut bytes, lod_offset + 24, 0.5f32.to_bits());
    reseal_mesh(&mut bytes);
    assert_invalid(&mesh::parse(&bytes), "mesh.lod0");

    let bytes = build_mesh(2, 1, false);
    assert_invalid(&mesh::parse(&bytes), "mesh.meshlet-missing");
}

#[test]
fn mesh_meshlet_microindex_is_checked() {
    let mut bytes = build_mesh(2, 1, true);
    let triangle_offset = read_u64(&bytes, 112) as usize;
    bytes[triangle_offset] = 9;
    reseal_mesh(&mut bytes);
    assert_invalid(&mesh::parse(&bytes), "mesh.meshlet-microindex");
}

#[test]
fn mesh_padding_and_trailing_bytes_are_warnings() {
    let mut bytes = build_mesh(2, 1, true);
    let index_offset = read_u64(&bytes, 80) as usize;
    let meshlet_offset = read_u64(&bytes, 96) as usize;
    assert!(meshlet_offset > index_offset + 12);
    bytes[index_offset + 12] = 0xaa;
    reseal_mesh(&mut bytes);
    assert_warning(&mesh::parse(&bytes), "mesh.padding-nonzero");

    let mut bytes = build_mesh(2, 1, true);
    bytes.extend_from_slice(&[0, 0, 0, 0]);
    reseal_mesh(&mut bytes);
    assert_warning(&mesh::parse(&bytes), "mesh.trailing-bytes");
}

#[test]
fn mesh_mutations_do_not_panic() {
    fuzz_no_panic("mesh-v2", &build_mesh(2, 1, true), |data| {
        let _ = mesh::parse(data);
    });
    fuzz_no_panic("mesh-v1", &build_mesh(1, 0, false), |data| {
        let _ = mesh::parse(data);
    });
}

// ---------------------------------------------------------------------------
// Texture
// ---------------------------------------------------------------------------

#[test]
fn texture_all_formats_are_valid() {
    for (format, width, height, mips) in [
        (1, 4, 4, 3),
        (2, 32, 32, 6),
        (3, 32, 32, 6),
        (4, 16, 16, 5),
        (5, 24, 24, 4),
    ] {
        let bytes = build_texture(format, width, height, mips);
        let parsed = texture::parse(&bytes);
        let summary = parsed
            .summary
            .unwrap_or_else(|| panic!("format {format} should parse: {:?}", parsed.diagnostics));
        assert_eq!(summary.width, width);
        assert_eq!(summary.height, height);
        assert_eq!(summary.mip_count, mips);
        assert!(summary.mip_bytes > 0);
    }
}

#[test]
fn texture_rejects_magic_version_and_hash() {
    let mut bytes = build_texture(1, 4, 4, 3);
    bytes[0] ^= 0xff;
    assert_invalid(&texture::parse(&bytes), "texture.magic");

    let mut bytes = build_texture(1, 4, 4, 3);
    put_u16(&mut bytes, 4, 2);
    assert_invalid(&texture::parse(&bytes), "texture.version-major");

    let mut bytes = build_texture(1, 4, 4, 3);
    let data_offset = read_u64(&bytes, 64) as usize;
    bytes[data_offset] ^= 0x40;
    assert_invalid(&texture::parse(&bytes), "texture.payload-hash");
}

#[test]
fn texture_rejects_mip_layout_errors() {
    let mut bytes = build_texture(1, 4, 4, 3);
    put_u64(&mut bytes, 128 + 16, 0);
    reseal_texture(&mut bytes);
    assert_invalid(&texture::parse(&bytes), "texture.mip-size");

    let mut bytes = build_texture(1, 4, 4, 3);
    let mip0 = read_u64(&bytes, 128 + 8);
    put_u64(&mut bytes, 128 + 32 + 8, mip0);
    reseal_texture(&mut bytes);
    assert_invalid(&texture::parse(&bytes), "texture.mip-overlap");

    let mut bytes = build_texture(1, 4, 4, 3);
    let data_offset = read_u64(&bytes, 64);
    put_u64(&mut bytes, 64, data_offset + 1);
    reseal_texture(&mut bytes);
    assert_invalid(&texture::parse(&bytes), "texture.data-offset");

    let mut bytes = build_texture(1, 4, 4, 3);
    put_u32(&mut bytes, 28, 4);
    assert_invalid(&texture::parse(&bytes), "texture.mip-count");
}

#[test]
fn texture_nonzero_padding_is_a_warning() {
    let mut bytes = build_texture(1, 4, 4, 3);
    let last = bytes.len() - 1;
    bytes[last] = 0x7f;
    reseal_texture(&mut bytes);
    assert_warning(&texture::parse(&bytes), "texture.padding-nonzero");
}

#[test]
fn texture_mutations_do_not_panic() {
    fuzz_no_panic("texture", &build_texture(1, 8, 8, 4), |data| {
        let _ = texture::parse(data);
    });
    fuzz_no_panic("texture-bc7", &build_texture(2, 32, 32, 6), |data| {
        let _ = texture::parse(data);
    });
}

// ---------------------------------------------------------------------------
// Manifest
// ---------------------------------------------------------------------------

#[test]
fn manifest_valid_and_dependency_order() {
    let parsed = manifest::parse(&build_manifest(&[AssetSpec::cube()]));
    let summary = parsed.summary.expect("valid manifest");
    assert_eq!(summary.asset_count, 1);
    assert_eq!(summary.product_count, 1);
    assert!(parsed.diagnostics.is_empty());

    let mut first = AssetSpec::cube();
    first.id = (1, 1);
    let mut second = AssetSpec::cube();
    second.id = (2, 2);
    second.name = "Other".to_owned();
    second.source = "assets/other.gltf".to_owned();
    second.products = vec![ProductSpec::mesh("meshes/other.kmesh")];
    second.dependencies = vec![(1, 1, 0, 0)];
    let parsed = manifest::parse(&build_manifest(&[first, second]));
    assert!(parsed.summary.is_some());
    assert!(!has_code(&parsed, "manifest.dependency-order"));
    assert!(!has_code(&parsed, "manifest.dependency-missing"));
}

#[test]
fn manifest_accepts_strata_vtex_and_glint_card_kinds() {
    for kind in [7u32, 8, 9] {
        let mut asset = AssetSpec::cube();
        asset.products = vec![ProductSpec {
            kind,
            sub: 0,
            codec: 0,
            size: 128,
            path: format!("products/kind-{kind}.bin"),
        }];
        let parsed = manifest::parse(&build_manifest(&[asset]));
        assert!(parsed.summary.is_some(), "kind {kind} should be accepted");
        assert!(!has_code(&parsed, "manifest.product-kind"));
    }

    let mut asset = AssetSpec::cube();
    asset.products = vec![ProductSpec {
        kind: 10,
        sub: 0,
        codec: 0,
        size: 128,
        path: "products/unknown.bin".to_owned(),
    }];
    let parsed = manifest::parse(&build_manifest(&[asset]));
    assert!(
        has_code(&parsed, "manifest.product-kind"),
        "kind 10 must be rejected"
    );
}

#[test]
fn manifest_dependencies_share_the_product_kind_ceiling() {
    let mut asset = AssetSpec::cube();
    asset.id = (2, 2);
    asset.name = "Other".to_owned();
    asset.source = "assets/other.gltf".to_owned();
    asset.products = vec![ProductSpec::mesh("meshes/other.kmesh")];
    asset.dependencies = vec![(1, 2, 9, 0)];
    let parsed = manifest::parse(&build_manifest(&[AssetSpec::cube(), asset]));
    assert!(
        parsed.summary.is_some(),
        "dependency kind 9 should be accepted"
    );
    assert!(!has_code(&parsed, "manifest.asset-dep-kind"));

    let mut asset = AssetSpec::cube();
    asset.dependencies = vec![(1, 2, 10, 0)];
    let parsed = manifest::parse(&build_manifest(&[asset]));
    assert_invalid(&parsed, "manifest.asset-dep-kind");
}

#[test]
fn manifest_dependency_forward_edge_is_a_warning() {
    let mut first = AssetSpec::cube();
    first.id = (1, 1);
    first.dependencies = vec![(2, 2, 0, 0)];
    let mut second = AssetSpec::cube();
    second.id = (2, 2);
    second.name = "Other".to_owned();
    second.source = "assets/other.gltf".to_owned();
    second.products = vec![ProductSpec::mesh("meshes/other.kmesh")];
    let parsed = manifest::parse(&build_manifest(&[first, second]));
    assert!(parsed.summary.is_some());
    assert_warning(&parsed, "manifest.dependency-order");
}

#[test]
fn manifest_rejects_path_policy_violations() {
    let mut asset = AssetSpec::cube();
    asset.source = "../escape.gltf".to_owned();
    assert_invalid(
        &manifest::parse(&build_manifest(&[asset])),
        "manifest.source-path",
    );

    let mut asset = AssetSpec::cube();
    asset.products[0].path = "/absolute.kmesh".to_owned();
    assert_invalid(
        &manifest::parse(&build_manifest(&[asset])),
        "manifest.product-path",
    );

    let mut asset = AssetSpec::cube();
    asset.products[0].path = "a/../b.kmesh".to_owned();
    assert_invalid(
        &manifest::parse(&build_manifest(&[asset])),
        "manifest.product-path",
    );
}

#[test]
fn manifest_rejects_duplicates_and_bad_counts() {
    let mut first = AssetSpec::cube();
    first.id = (1, 1);
    let mut second = AssetSpec::cube();
    second.id = (1, 1);
    second.name = "Other".to_owned();
    second.source = "assets/other.gltf".to_owned();
    second.products = vec![ProductSpec::mesh("meshes/other.kmesh")];
    assert_invalid(
        &manifest::parse(&build_manifest(&[first, second])),
        "manifest.duplicate-asset-id",
    );

    let mut first = AssetSpec::cube();
    first.id = (1, 1);
    let mut second = AssetSpec::cube();
    second.id = (2, 2);
    second.name = "Other".to_owned();
    second.source = "assets/other.gltf".to_owned();
    second.products = vec![ProductSpec::mesh("meshes/cube.kmesh")];
    assert_invalid(
        &manifest::parse(&build_manifest(&[first, second])),
        "manifest.duplicate-product-path",
    );

    let mut asset = AssetSpec::cube();
    asset.products.push(ProductSpec::mesh("meshes/other.kmesh"));
    assert_invalid(
        &manifest::parse(&build_manifest(&[asset])),
        "manifest.duplicate-product",
    );

    let mut bytes = build_manifest(&[AssetSpec::cube()]);
    put_u32(&mut bytes, 20, 1 << 20);
    assert_invalid(&manifest::parse(&bytes), "manifest.asset-count");
}

#[test]
fn manifest_hash_trailing_and_codec_warnings() {
    let mut bytes = build_manifest(&[AssetSpec::cube()]);
    bytes[70] ^= 0x20;
    assert_invalid(&manifest::parse(&bytes), "manifest.payload-hash");

    let mut bytes = build_manifest(&[AssetSpec::cube()]);
    bytes.extend_from_slice(b"tail");
    reseal_manifest(&mut bytes);
    assert_invalid(&manifest::parse(&bytes), "manifest.trailing-payload");

    let mut asset = AssetSpec::cube();
    asset.products[0].codec = 1;
    let parsed = manifest::parse(&build_manifest(&[asset]));
    assert_warning(&parsed, "manifest.product-codec-reserved");
}

#[test]
fn manifest_mutations_do_not_panic() {
    fuzz_no_panic("manifest", &build_manifest(&[AssetSpec::cube()]), |data| {
        let _ = manifest::parse(data);
    });
}

// ---------------------------------------------------------------------------
// Pak
// ---------------------------------------------------------------------------

fn plain_pak() -> Vec<u8> {
    build_pak(
        &[
            PakSpec::plain("a/plain.bin", (1, 1), vec![1, 2, 3, 4, 5]),
            PakSpec {
                compress: true,
                ..PakSpec::plain("z/zeros.bin", (2, 2), vec![0u8; 4096])
            },
        ],
        1,
    )
}

#[test]
fn pak_plain_and_zstd_entries_verify() {
    let bytes = plain_pak();
    let summary = pak::parse(&bytes).summary.expect("valid pak");
    assert_eq!(summary.entry_count, 2);
    assert_eq!(summary.codec_none, 1);
    assert_eq!(summary.codec_zstd, 1);
    assert_eq!(summary.verified_entries, 2);
}

#[test]
fn pak_empty_archive_is_valid() {
    let bytes = build_pak(&[], 1);
    let summary = pak::parse(&bytes).summary.expect("empty pak");
    assert_eq!(summary.entry_count, 0);
}

#[test]
fn pak_accepts_every_declared_product_kind() {
    for kind in 0u32..=9 {
        let bytes = build_pak(
            &[PakSpec {
                kind,
                ..PakSpec::plain(format!("products/kind-{kind}.bin"), (1, 1), vec![1, 2, 3])
            }],
            1,
        );
        let parsed = pak::parse(&bytes);
        assert!(
            parsed.summary.is_some(),
            "pak kind {kind} should be accepted: {:?}",
            parsed.diagnostics
        );
        assert!(!has_code(&parsed, "pak.entry-kind"));
    }

    let bytes = build_pak(
        &[PakSpec {
            kind: 10,
            ..PakSpec::plain("products/kind-10.bin", (1, 1), vec![1, 2, 3])
        }],
        1,
    );
    assert_invalid(&pak::parse(&bytes), "pak.entry-kind");
}

#[test]
fn pak_delta_entry_is_parsed_but_flagged_unverified() {
    let base = vec![0x5au8; 4096];
    let mut new = base.clone();
    new[100] = 0x11;
    let bytes = build_pak(
        &[PakSpec {
            delta_base: Some(base),
            ..PakSpec::plain("delta.bin", (3, 3), new)
        }],
        1,
    );
    let summary = pak::parse(&bytes).summary.expect("delta pak");
    assert_eq!(summary.codec_delta, 1);
    assert_eq!(summary.verified_entries, 0);
    assert_warning(&pak::parse(&bytes), "pak.delta-unverified");
}

#[test]
fn pak_rejects_header_and_table_tampering() {
    let mut bytes = plain_pak();
    bytes[0] ^= 0xff;
    assert_invalid(&pak::parse(&bytes), "pak.magic");

    let mut bytes = plain_pak();
    let index_offset = read_u64(&bytes, 24) as usize;
    bytes[index_offset] ^= 0x01;
    assert_invalid(&pak::parse(&bytes), "pak.index-hash");

    let mut bytes = plain_pak();
    let strings_offset = read_u64(&bytes, 40) as usize;
    bytes[strings_offset] ^= 0x01;
    assert_invalid(&pak::parse(&bytes), "pak.strings-hash");

    let mut bytes = plain_pak();
    let build_id = read_u64(&bytes, 64);
    put_u64(&mut bytes, 64, build_id ^ 1);
    assert_invalid(&pak::parse(&bytes), "pak.build-id");
}

#[test]
fn pak_rejects_index_order_overlap_and_duplicate_paths() {
    let mut bytes = plain_pak();
    let index_offset = read_u64(&bytes, 24) as usize;
    // Keep the data ranges in order but make the identity key descend.
    put_u64(&mut bytes, index_offset, 3);
    reseal_pak(&mut bytes);
    assert_invalid(&pak::parse(&bytes), "pak.entry-order");

    let mut bytes = plain_pak();
    let index_offset = read_u64(&bytes, 24) as usize;
    let first_offset = read_u64(&bytes, index_offset + 24);
    put_u64(&mut bytes, index_offset + 96 + 24, first_offset);
    reseal_pak(&mut bytes);
    assert_invalid(&pak::parse(&bytes), "pak.entry-overlap");

    let bytes = build_pak(
        &[
            PakSpec::plain("same.bin", (1, 1), vec![1]),
            PakSpec::plain("same.bin", (2, 2), vec![2]),
        ],
        1,
    );
    assert_invalid(&pak::parse(&bytes), "pak.duplicate-path");
}

#[test]
fn pak_path_policy_and_hashes_are_checked() {
    let bytes = build_pak(&[PakSpec::plain("../escape.bin", (1, 1), vec![1])], 1);
    assert_invalid(&pak::parse(&bytes), "pak.entry-path-policy");

    let mut bytes = plain_pak();
    let index_offset = read_u64(&bytes, 24) as usize;
    let path_hash = bytes[index_offset + 64..index_offset + 80].to_vec();
    bytes[index_offset + 64] ^= 0x01;
    reseal_pak(&mut bytes);
    assert_invalid(&pak::parse(&bytes), "pak.entry-path-hash");
    let _ = path_hash;
}

#[test]
fn pak_content_hash_and_zstd_bounds_are_checked() {
    let mut bytes = plain_pak();
    let index_offset = read_u64(&bytes, 24) as usize;
    let data_offset = read_u64(&bytes, index_offset + 24) as usize;
    bytes[data_offset] ^= 0x80;
    assert_invalid(&pak::parse(&bytes), "pak.entry-hash");

    let mut bytes = plain_pak();
    let index_offset = read_u64(&bytes, 24) as usize;
    // Second entry is the zstd one; shrink its declared raw size.
    put_u64(&mut bytes, index_offset + 96 + 40, 100);
    reseal_pak(&mut bytes);
    assert_invalid(&pak::parse(&bytes), "pak.zstd-size");

    let mut bytes = plain_pak();
    let index_offset = read_u64(&bytes, 24) as usize;
    let stored_size = read_u64(&bytes, index_offset + 96 + 32);
    put_u64(&mut bytes, index_offset + 96 + 32, stored_size + 1);
    reseal_pak(&mut bytes);
    assert_invalid(&pak::parse(&bytes), "pak.zstd-trailing");
}

#[test]
fn pak_delta_minor_and_header_are_checked() {
    let base = vec![0x33u8; 4096];
    let mut new = base.clone();
    new[7] = 0x44;
    let bytes = build_pak(
        &[PakSpec {
            delta_base: Some(base),
            ..PakSpec::plain("delta.bin", (3, 3), new)
        }],
        0,
    );
    assert_invalid(&pak::parse(&bytes), "pak.delta-minor");

    let base = vec![0x33u8; 4096];
    let mut new = base.clone();
    new[7] = 0x44;
    let mut bytes = build_pak(
        &[PakSpec {
            delta_base: Some(base),
            ..PakSpec::plain("delta.bin", (3, 3), new)
        }],
        1,
    );
    let index_offset = read_u64(&bytes, 24) as usize;
    let data_offset = read_u64(&bytes, index_offset + 24) as usize;
    bytes[data_offset] = 0;
    assert_invalid(&pak::parse(&bytes), "delta.magic");
}

#[test]
fn pak_v2_verifies_delta_entries_with_a_mounted_base() {
    let base = vec![0x31u8; 4096];
    let mut new = base.clone();
    new[7] = 0x44;

    // The lower pak stores the exact base bytes in an uncompressed entry, so
    // its content hash matches the WHALED header of the patch entry.
    let base_pak = build_pak(&[PakSpec::plain("base.bin", (1, 1), base.clone())], 1);
    let layer = PakLayer::new(base_pak).expect("valid base layer");
    let patch_pak = build_pak(
        &[PakSpec {
            delta_base: Some(base),
            ..PakSpec::plain("delta.bin", (2, 2), new)
        }],
        1,
    );

    // v1 keeps the delta unverified (informational warning).
    let v1 = pak::parse(&patch_pak);
    assert!(v1.summary.is_some());
    assert_eq!(v1.summary.as_ref().unwrap().verified_entries, 0);
    assert!(has_code(&v1, "pak.delta-unverified"));

    // v2 reconstructs it from the layer and verifies the declared hash.
    let v2 = pak::parse_with_layers(&patch_pak, &[layer]);
    assert!(
        v2.summary.is_some(),
        "v2 should accept the patch: {:?}",
        v2.diagnostics
    );
    assert_eq!(v2.summary.as_ref().unwrap().verified_entries, 1);
    assert!(!has_code(&v2, "pak.delta-unverified"));

    // A layer that cannot supply the base leaves v1 behaviour unchanged.
    let wrong_base = build_pak(
        &[PakSpec::plain("other.bin", (9, 9), vec![0x77u8; 4096])],
        1,
    );
    let wrong_layer = PakLayer::new(wrong_base).expect("valid unrelated layer");
    let unmatched = pak::parse_with_layers(&patch_pak, &[wrong_layer]);
    assert!(has_code(&unmatched, "pak.delta-unverified"));
}

#[test]
fn pak_v2_resolves_a_multi_layer_delta_chain() {
    let v0 = vec![0x41u8; 4096];
    let mut v1 = v0.clone();
    v1[3] = 0x42;
    let mut v2 = v1.clone();
    v2[9] = 0x43;

    let base = build_pak(&[PakSpec::plain("p.bin", (1, 1), v0.clone())], 1);
    let patch1 = build_pak(
        &[PakSpec {
            delta_base: Some(v0),
            ..PakSpec::plain("p.bin", (1, 1), v1.clone())
        }],
        1,
    );
    let patch2 = build_pak(
        &[PakSpec {
            delta_base: Some(v1),
            ..PakSpec::plain("p.bin", (1, 1), v2)
        }],
        1,
    );

    let base_layer = PakLayer::new(base).expect("base layer");
    let patch1_layer = PakLayer::new(patch1).expect("intermediate delta layer");

    // With only the original base, the v2 product cannot be reconstructed.
    let partial = pak::parse_with_layers(&patch2, &[base_layer]);
    assert!(has_code(&partial, "pak.delta-unverified"));

    // With both layers the chain resolves: patch1's delta is rebuilt from base,
    // then used as the prefix for patch2's delta.
    let base_layer = PakLayer::new(build_pak(
        &[PakSpec::plain("p.bin", (1, 1), vec![0x41u8; 4096])],
        1,
    ))
    .expect("base layer");
    let full = pak::parse_with_layers(&patch2, &[base_layer, patch1_layer]);
    assert!(
        full.summary.is_some(),
        "chain should verify: {:?}",
        full.diagnostics
    );
    assert_eq!(full.summary.as_ref().unwrap().verified_entries, 1);
    assert!(!has_code(&full, "pak.delta-unverified"));
}

#[test]
fn pak_mutations_do_not_panic() {
    fuzz_no_panic("pak", &plain_pak(), |data| {
        let _ = pak::parse(data);
    });
}

// ---------------------------------------------------------------------------
// Patch manifest
// ---------------------------------------------------------------------------

#[test]
fn patch_manifest_is_valid() {
    let parsed = patch::parse(&build_patch_manifest(
        1,
        "textures/new.ktex",
        Some("textures/old.ktex"),
    ));
    let summary = parsed.summary.expect("valid patch");
    assert_eq!(summary.sequence, 1);
    assert_eq!(summary.change_count, 1);
    assert_eq!(summary.removal_count, 1);
    assert_eq!(summary.delta_count, 1);
    assert!(
        parsed
            .diagnostics
            .iter()
            .any(|diagnostic| diagnostic.code == "patch.chain-isolated")
    );
}

#[test]
fn patch_changes_and_removals_accept_the_shared_kind_ceiling() {
    for kind in [7u32, 8, 9] {
        let parsed = patch::parse(&build_patch_manifest_with_kinds(
            1,
            "content/a.kmesh",
            Some("content/old.kmesh"),
            kind,
            kind,
        ));
        assert!(
            parsed.summary.is_some(),
            "patch kind {kind} should be accepted: {:?}",
            parsed.diagnostics
        );
        assert!(!has_code(&parsed, "patch.change-fields"));
        assert!(!has_code(&parsed, "patch.removal-fields"));
    }

    let parsed = patch::parse(&build_patch_manifest_with_kinds(
        1,
        "content/a.kmesh",
        None,
        10,
        1,
    ));
    assert_invalid(&parsed, "patch.change-fields");

    let parsed = patch::parse(&build_patch_manifest_with_kinds(
        1,
        "content/a.kmesh",
        Some("content/old.kmesh"),
        0,
        10,
    ));
    assert_invalid(&parsed, "patch.removal-fields");
}

#[test]
fn patch_manifest_rejects_tampering() {
    let mut bytes = build_patch_manifest(1, "a.bin", None);
    bytes[0] ^= 0xff;
    assert_invalid(&patch::parse(&bytes), "patch.magic");

    let mut bytes = build_patch_manifest(1, "a.bin", None);
    bytes[70] ^= 0x01;
    assert_invalid(&patch::parse(&bytes), "patch.payload-hash");

    let mut bytes = build_patch_manifest(1, "a.bin", None);
    bytes[50] = 1;
    assert_invalid(&patch::parse(&bytes), "patch.reserved");

    let bytes = build_patch_manifest(1, "../escape.bin", None);
    assert_invalid(&patch::parse(&bytes), "patch.change-path");
}

#[test]
fn patch_mutations_do_not_panic() {
    fuzz_no_panic("patch", &build_patch_manifest(1, "a.bin", None), |data| {
        let _ = patch::parse(data);
    });
}
