//! Shared limits and path policy.
//!
//! The numeric limits mirror `docs/asset-security.md` and the C++ readers so a
//! valid engine artifact is not rejected by the auditor. The auditor adds a few
//! absolute ceilings of its own (entry count, total decompressed bytes) to keep
//! a hostile archive from consuming unbounded CPU.

/// One cooked mesh or texture file (`kMaxCookedMeshBytes` /
/// `kMaxCookedTextureBytes`).
pub const MAX_COOKED_BYTES: u64 = 512 * 1024 * 1024;
/// One cooked manifest (`kMaxManifestBytes`).
pub const MAX_MANIFEST_BYTES: u64 = 512 * 1024 * 1024;
/// One product described by a manifest (`kMaxProductBytes`).
pub const MAX_PRODUCT_BYTES: u64 = 2 * 1024 * 1024 * 1024;
/// One source file described by a manifest (`kMaxSourceBytes`).
pub const MAX_SOURCE_BYTES: u64 = 8 * 1024 * 1024 * 1024;
/// One pak entry after decompression (`kPakMaxRawSize`, `kDeltaMaxSize`).
pub const MAX_PAK_RAW_BYTES: u64 = 2 * 1024 * 1024 * 1024;
/// Largest accepted pak file. The engine reader has no whole-file cap, but an
/// audit that must read the image into memory needs a ceiling.
pub const MAX_PAK_BYTES: u64 = 8 * 1024 * 1024 * 1024;
/// Highest entry count the auditor will index. A 4M-entry index alone is
/// 384 MiB; larger archives need streaming support that v1 does not have.
pub const MAX_PAK_ENTRIES: u32 = 1 << 22;
/// Total decompressed bytes across every codec-1 entry in one audit. This is a
/// CPU budget, not a format field; it stops a small archive from expanding into
/// an arbitrarily long audit.
pub const MAX_TOTAL_DECOMPRESSED_BYTES: u64 = 8 * 1024 * 1024 * 1024;

pub const MAX_MANIFEST_ASSETS: u32 = 1 << 20;
pub const MAX_PRODUCTS_PER_ASSET: u32 = 1 << 16;
pub const MAX_DEPENDENCIES_PER_ASSET: u32 = 1 << 20;
pub const MAX_PATH_BYTES: usize = 4096;
pub const MAX_NAME_BYTES: usize = 1024;
pub const MAX_IMPORTER_BYTES: usize = 128;
pub const MAX_TOOL_STRING_BYTES: usize = 256;
pub const MAX_MANIFEST_STRING_BYTES: usize = 64 * 1024;

pub const MESH_HEADER_SIZE: u64 = 160;
pub const MESH_SECTION_ALIGNMENT: u64 = 16;
pub const MESH_VERTEX_STRIDE: u64 = 80;
pub const MESH_SUBMESH_SIZE: u64 = 16;
pub const MESH_LOD_SIZE: u64 = 48;
pub const MESH_MESHLET_SIZE: u64 = 40;
pub const MAX_MESH_LODS: u32 = 8;

pub const TEXTURE_HEADER_SIZE: u64 = 128;
pub const TEXTURE_MIP_HEADER_SIZE: u64 = 32;
pub const TEXTURE_MIP_ALIGNMENT: u64 = 64;
pub const MAX_TEXTURE_MIPS: u32 = 32;
pub const MAX_TEXTURE_DIMENSION: u32 = 65536;

pub const MANIFEST_HEADER_SIZE: u64 = 64;
pub const MANIFEST_ASSET_FIXED_SIZE: u64 = 72;
pub const MANIFEST_PRODUCT_FIXED_SIZE: u64 = 44;
pub const MANIFEST_SOURCE_DEP_FIXED_SIZE: u64 = 32;
pub const MANIFEST_ASSET_DEP_SIZE: u64 = 24;

pub const PAK_HEADER_SIZE: u64 = 112;
pub const PAK_ENTRY_SIZE: u64 = 96;
pub const PAK_ALIGNMENT: u64 = 16;
pub const PAK_MAX_ALIGNMENT: u32 = 4096;
pub const PAK_MINOR_DELTA: u16 = 1;

pub const DELTA_HEADER_SIZE: u64 = 64;
pub const DELTA_MAX_BYTES: u64 = 2 * 1024 * 1024 * 1024;
pub const PATCH_HEADER_SIZE: u64 = 64;

/// Highest `ProductKind` accepted by the C++ containers
/// (`kProductKindMax` in `CookedFormat.h`): 9 = Glint cards.
pub const PRODUCT_KIND_MAX: u32 = 9;

/// Manifest path policy. Mirrors `Manifest.cpp::valid_relative_path`.
pub fn valid_relative_path(path: &str) -> bool {
    if path.is_empty()
        || path.len() > MAX_PATH_BYTES
        || path.starts_with('/')
        || path.ends_with('/')
    {
        return false;
    }
    let bytes = path.as_bytes();
    if bytes.len() >= 2 && bytes[0].is_ascii_alphabetic() && bytes[1] == b':' {
        return false;
    }
    for component in path.split('/') {
        if component.is_empty() || component == "." || component == ".." {
            return false;
        }
    }
    bytes.iter().all(|&byte| byte >= 0x20 && byte != b'\\')
}

/// Pak path policy. Matches `Pak.cpp::normalize_pak_path`: returns the
/// normalized path, or `None` when the input is not already canonical.
pub fn normalize_pak_path(path: &str) -> Option<String> {
    if path.is_empty() {
        return None;
    }
    let mut normalized = String::with_capacity(path.len());
    let mut remaining = path;
    loop {
        let separator = remaining.find(['/', '\\']);
        let component = match separator {
            Some(index) => &remaining[..index],
            None => remaining,
        };
        if component.is_empty() || component == "." || component == ".." {
            return None;
        }
        for &byte in component.as_bytes() {
            if byte == 0
                || byte < 0x20
                || matches!(byte, b':' | b'*' | b'?' | b'"' | b'<' | b'>' | b'|')
            {
                return None;
            }
        }
        if !normalized.is_empty() {
            normalized.push('/');
        }
        normalized.push_str(component);
        match separator {
            None => break,
            Some(index) => {
                remaining = &remaining[index + 1..];
                if remaining.is_empty() {
                    return None;
                }
            }
        }
    }
    Some(normalized)
}

/// `valid_text` from `Manifest.cpp`: length cap and no C0 control bytes.
pub fn valid_text(text: &str, max_length: usize) -> bool {
    text.len() <= max_length && text.as_bytes().iter().all(|&byte| byte >= 0x20)
}

pub fn align_up(value: u64, alignment: u64) -> Option<u64> {
    if alignment == 0 || !alignment.is_power_of_two() {
        return None;
    }
    value
        .checked_add(alignment - 1)
        .map(|v| v & !(alignment - 1))
}

pub fn is_valid_alignment(alignment: u32) -> bool {
    alignment != 0 && alignment.is_power_of_two() && alignment <= PAK_MAX_ALIGNMENT
}

/// Reports whether the bytes in `ranges` gaps within `[start, end)` are zero.
/// Returns the first nonzero gap `(offset, byte)` so the caller can emit one
/// deterministic warning without dumping the whole file.
pub fn first_nonzero_gap(
    bytes: &[u8],
    start: u64,
    end: u64,
    ranges: &[(u64, u64)],
) -> Option<(u64, u8)> {
    let mut cursor = start;
    for &(range_start, range_end) in ranges {
        if range_start > cursor {
            if let Some(found) = first_nonzero(bytes, cursor, range_start) {
                return Some(found);
            }
        }
        cursor = cursor.max(range_end);
        if cursor >= end {
            break;
        }
    }
    if cursor < end {
        return first_nonzero(bytes, cursor, end);
    }
    None
}

fn first_nonzero(bytes: &[u8], start: u64, end: u64) -> Option<(u64, u8)> {
    let start = usize::try_from(start).ok()?;
    let end = usize::try_from(end).ok()?.min(bytes.len());
    let start = start.min(end);
    bytes[start..end]
        .iter()
        .position(|&byte| byte != 0)
        .map(|index| ((start + index) as u64, bytes[start + index]))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn relative_path_policy_rejects_traversal_and_absolutes() {
        assert!(valid_relative_path("meshes/cube.kmesh"));
        assert!(valid_relative_path("a.b/c-d_e"));
        assert!(!valid_relative_path(""));
        assert!(!valid_relative_path("/abs"));
        assert!(!valid_relative_path("../x"));
        assert!(!valid_relative_path("a/../b"));
        assert!(!valid_relative_path("a/./b"));
        assert!(!valid_relative_path("a//b"));
        assert!(!valid_relative_path("a/"));
        assert!(!valid_relative_path("C:/x"));
        assert!(!valid_relative_path("a\\b"));
        assert!(!valid_relative_path("a\u{0}b"));
    }

    #[test]
    fn pak_path_normalization_matches_the_engine() {
        assert_eq!(
            normalize_pak_path("meshes/cube.kmesh").as_deref(),
            Some("meshes/cube.kmesh")
        );
        assert_eq!(
            normalize_pak_path("meshes\\cube.kmesh").as_deref(),
            Some("meshes/cube.kmesh")
        );
        assert!(normalize_pak_path("/abs").is_none());
        assert!(normalize_pak_path("../x").is_none());
        assert!(normalize_pak_path("a//b").is_none());
        assert!(normalize_pak_path("a/").is_none());
        assert!(normalize_pak_path("C:/x").is_none());
        assert!(normalize_pak_path("a:b").is_none());
    }

    #[test]
    fn alignment_helpers_are_checked() {
        assert_eq!(align_up(112, 16), Some(112));
        assert_eq!(align_up(113, 16), Some(128));
        assert_eq!(align_up(1, 3), None);
        assert!(is_valid_alignment(4096));
        assert!(!is_valid_alignment(8192));
        assert!(!is_valid_alignment(0));
    }

    #[test]
    fn gap_scan_reports_the_first_nonzero_byte() {
        let bytes = [0u8, 0, 5, 0, 0, 0];
        assert_eq!(first_nonzero_gap(&bytes, 0, 6, &[]), Some((2, 5)));
        assert_eq!(first_nonzero_gap(&bytes, 0, 6, &[(2, 3)]), None);
    }
}
