//! `manifest.whalebin` reader and validator.
//!
//! The manifest is a count-delimited record stream after a fixed 64-byte
//! header. Validation covers the payload hash, exact payload length, toolchain
//! strings, per-record counts, product identity, path policy, and duplicate
//! products/assets/dependencies.

use std::collections::{HashMap, HashSet};

use crate::common::{
    MANIFEST_ASSET_DEP_SIZE, MANIFEST_ASSET_FIXED_SIZE, MANIFEST_HEADER_SIZE,
    MANIFEST_PRODUCT_FIXED_SIZE, MANIFEST_SOURCE_DEP_FIXED_SIZE, MAX_DEPENDENCIES_PER_ASSET,
    MAX_IMPORTER_BYTES, MAX_MANIFEST_ASSETS, MAX_MANIFEST_BYTES, MAX_MANIFEST_STRING_BYTES,
    MAX_NAME_BYTES, MAX_PATH_BYTES, MAX_PRODUCT_BYTES, MAX_PRODUCTS_PER_ASSET, MAX_SOURCE_BYTES,
    MAX_TOOL_STRING_BYTES, PRODUCT_KIND_MAX, valid_relative_path, valid_text,
};
use crate::diag::{Ctx, ParseResult, Parsed, error};
use crate::hash::hash128;
use crate::reader::{Reader, hash128_at, u16_at, u32_at, u64_at};

pub const MANIFEST_MAGIC: &[u8; 8] = b"WHLMANIF";
pub const MANIFEST_MAJOR: u16 = 1;
pub const MANIFEST_MINOR: u16 = 0;
pub const ASSET_FLAG_MESHLETS: u32 = 1 << 0;
pub const ASSET_FLAG_HLOD: u32 = 1 << 1;

mod field {
    pub const MAGIC: usize = 0;
    pub const MAJOR: usize = 8;
    pub const MINOR: usize = 10;
    pub const FLAGS: usize = 12;
    pub const PACKAGE_LEN: usize = 16;
    pub const ASSET_COUNT: usize = 20;
    pub const RESERVED0: usize = 24;
    pub const RESERVED1: usize = 28;
    pub const PAYLOAD_SIZE: usize = 32;
    pub const PAYLOAD_HASH: usize = 40;
    pub const FILE_SIZE: usize = 56;
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ManifestSummary {
    pub package: String,
    pub platform: String,
    pub profile: String,
    pub cooker: String,
    pub asset_count: u32,
    pub product_count: u64,
    pub source_dependency_count: u64,
    pub asset_dependency_count: u64,
    pub declared_file_size: u64,
}

pub fn parse(bytes: &[u8]) -> Parsed<ManifestSummary> {
    let mut ctx = Ctx::new();
    let result = parse_inner(bytes, &mut ctx);
    ctx.finish(result)
}

fn parse_inner(bytes: &[u8], ctx: &mut Ctx) -> ParseResult<ManifestSummary> {
    if bytes.len() < MANIFEST_HEADER_SIZE as usize {
        return error(
            "manifest.header-size",
            "cooked manifest is smaller than its 64-byte header",
        );
    }
    if bytes.len() as u64 > MAX_MANIFEST_BYTES {
        return error(
            "manifest.size-budget",
            format!(
                "cooked manifest is {} bytes, over the {MAX_MANIFEST_BYTES}-byte cap",
                bytes.len()
            ),
        );
    }
    if &bytes[field::MAGIC..field::MAGIC + 8] != MANIFEST_MAGIC {
        return error("manifest.magic", "cooked manifest magic mismatch");
    }
    let major = u16_at(bytes, field::MAJOR)?;
    let minor = u16_at(bytes, field::MINOR)?;
    if major != MANIFEST_MAJOR {
        return error(
            "manifest.version-major",
            format!("unsupported cooked manifest major version {major}"),
        );
    }
    if minor > MANIFEST_MINOR {
        return error(
            "manifest.version-minor",
            format!("unsupported cooked manifest minor version {minor}"),
        );
    }
    let flags = u32_at(bytes, field::FLAGS)?;
    if flags != 0 {
        return error(
            "manifest.flags",
            format!("manifest flags are 0x{flags:08x}, expected zero"),
        );
    }
    for (name, offset) in [
        ("reserved0", field::RESERVED0),
        ("reserved1", field::RESERVED1),
    ] {
        let value = u32_at(bytes, offset)?;
        if value != 0 {
            return error(
                "manifest.reserved",
                format!("manifest {name} is 0x{value:08x}, expected zero"),
            );
        }
    }
    let payload_size = u64_at(bytes, field::PAYLOAD_SIZE)?;
    let stored_file_size = u64_at(bytes, field::FILE_SIZE)?;
    if stored_file_size != bytes.len() as u64 {
        return error(
            "manifest.file-size",
            format!(
                "cooked manifest declares {stored_file_size} bytes but the file is {}",
                bytes.len()
            ),
        );
    }
    let actual_payload_size = bytes.len() as u64 - MANIFEST_HEADER_SIZE;
    if payload_size != actual_payload_size {
        return error(
            "manifest.payload-size",
            format!(
                "payload size {payload_size} does not match the {actual_payload_size} bytes after the header"
            ),
        );
    }
    let payload = &bytes[MANIFEST_HEADER_SIZE as usize..];
    let stored_hash = hash128_at(bytes, field::PAYLOAD_HASH)?;
    let computed_hash = hash128(payload);
    if stored_hash != computed_hash {
        return error(
            "manifest.payload-hash",
            format!("payload hash mismatch: stored {stored_hash}, computed {computed_hash}"),
        );
    }

    let mut reader = Reader::new(payload);
    let package = reader.string(MAX_MANIFEST_STRING_BYTES)?.to_owned();
    let platform = reader.string(MAX_MANIFEST_STRING_BYTES)?.to_owned();
    let profile = reader.string(MAX_MANIFEST_STRING_BYTES)?.to_owned();
    let cooker = reader.string(MAX_MANIFEST_STRING_BYTES)?.to_owned();
    for (name, text) in [
        ("package", &package),
        ("platform", &platform),
        ("profile", &profile),
        ("cooker", &cooker),
    ] {
        if !valid_text(text, MAX_TOOL_STRING_BYTES) {
            return error(
                "manifest.toolchain-string",
                format!("manifest {name} string is invalid or too long"),
            );
        }
    }
    let declared_package_len = u32_at(bytes, field::PACKAGE_LEN)?;
    if usize::try_from(declared_package_len).ok() != Some(package.len()) {
        ctx.warn(
            "manifest.package-len",
            format!(
                "header package_len is {declared_package_len}, but the package string is {} bytes",
                package.len()
            ),
        );
    }

    let asset_count = u32_at(bytes, field::ASSET_COUNT)?;
    if asset_count > MAX_MANIFEST_ASSETS
        || u64::from(asset_count) > payload.len() as u64 / MANIFEST_ASSET_FIXED_SIZE + 1
    {
        return error(
            "manifest.asset-count",
            format!(
                "asset count {asset_count} is implausible for a {}-byte payload",
                payload.len()
            ),
        );
    }

    let mut product_paths: HashSet<String> = HashSet::new();
    let mut asset_ids: HashSet<(u64, u64)> = HashSet::new();
    let mut asset_order: Vec<(u64, u64)> = Vec::with_capacity(asset_count as usize);
    let mut dependencies_by_asset: Vec<(usize, Vec<(u64, u64)>)> = Vec::new();
    let mut product_count_total = 0u64;
    let mut source_dependency_total = 0u64;
    let mut asset_dependency_total = 0u64;

    for asset_index in 0..asset_count {
        let id_hi = reader.u64()?;
        let id_lo = reader.u64()?;
        let asset_id = (id_hi, id_lo);
        let source_size = reader.u64()?;
        let _source_hash_hi = reader.u64()?;
        let _source_hash_lo = reader.u64()?;
        let _importer_version = reader.u32()?;
        let asset_flags = reader.u32()?;
        let importer_len = reader.u32()?;
        let name_len = reader.u32()?;
        let source_len = reader.u32()?;
        let product_count = reader.u32()?;
        let source_dependency_count = reader.u32()?;
        let asset_dependency_count = reader.u32()?;
        let reserved = reader.u32()?;
        let importer = reader.string(MAX_MANIFEST_STRING_BYTES)?;
        let name = reader.string(MAX_MANIFEST_STRING_BYTES)?;
        let source = reader.string(MAX_MANIFEST_STRING_BYTES)?;

        if reserved != 0 {
            ctx.warn(
                "manifest.asset-reserved",
                format!("asset {asset_index} reserved field is 0x{reserved:08x}, expected zero"),
            );
        }
        if usize::try_from(importer_len).ok() != Some(importer.len())
            || usize::try_from(name_len).ok() != Some(name.len())
            || usize::try_from(source_len).ok() != Some(source.len())
        {
            return error(
                "manifest.string-length",
                format!("asset {asset_index} declared string lengths do not match their strings"),
            );
        }
        if !valid_text(importer, MAX_IMPORTER_BYTES)
            || !valid_text(name, MAX_NAME_BYTES)
            || name.is_empty()
        {
            return error(
                "manifest.asset-metadata",
                format!("asset {asset_index} has invalid importer or name metadata"),
            );
        }
        if asset_flags & !(ASSET_FLAG_MESHLETS | ASSET_FLAG_HLOD) != 0 {
            ctx.warn(
                "manifest.asset-flags",
                format!(
                    "asset {asset_index} has unknown flag bits 0x{:08x}",
                    asset_flags & !(ASSET_FLAG_MESHLETS | ASSET_FLAG_HLOD)
                ),
            );
        }
        let hlod_proxy = asset_flags & ASSET_FLAG_HLOD != 0;
        if source.is_empty() {
            if !hlod_proxy {
                return error(
                    "manifest.source-empty",
                    format!(
                        "asset {asset_index} has an empty source path but is not an HLOD proxy"
                    ),
                );
            }
        } else if !valid_relative_path(source) {
            return error(
                "manifest.source-path",
                format!(
                    "asset {asset_index} source path \"{source}\" is not a canonical relative path"
                ),
            );
        }
        if source_size > MAX_SOURCE_BYTES {
            return error(
                "manifest.source-size",
                format!("asset {asset_index} source size {source_size} exceeds {MAX_SOURCE_BYTES}"),
            );
        }
        if id_hi == 0 && id_lo == 0 {
            return error(
                "manifest.asset-id",
                format!("asset {asset_index} has a zero id"),
            );
        }
        if !asset_ids.insert(asset_id) {
            return error(
                "manifest.duplicate-asset-id",
                format!("duplicate asset id {id_hi:016x}:{id_lo:016x}"),
            );
        }
        asset_order.push(asset_id);

        if product_count > MAX_PRODUCTS_PER_ASSET
            || source_dependency_count > MAX_DEPENDENCIES_PER_ASSET
            || asset_dependency_count > MAX_DEPENDENCIES_PER_ASSET
            || u64::from(product_count) > reader.remaining() as u64 / MANIFEST_PRODUCT_FIXED_SIZE
            || u64::from(source_dependency_count)
                > reader.remaining() as u64 / MANIFEST_SOURCE_DEP_FIXED_SIZE
            || u64::from(asset_dependency_count)
                > reader.remaining() as u64 / MANIFEST_ASSET_DEP_SIZE
        {
            return error(
                "manifest.record-count",
                format!("asset {asset_index} has implausible product/dependency counts"),
            );
        }

        let mut product_keys: HashSet<(u32, u32)> = HashSet::new();
        let mut asset_product_paths: HashSet<String> = HashSet::new();
        for product_index in 0..product_count {
            let kind = reader.u32()?;
            let sub = reader.u32()?;
            let codec = reader.u32()?;
            let size = reader.u64()?;
            let _hash_hi = reader.u64()?;
            let _hash_lo = reader.u64()?;
            let path_len = reader.u32()?;
            let product_reserved = reader.u32()?;
            let path = reader.string(MAX_PATH_BYTES)?.to_owned();
            if product_reserved != 0 {
                ctx.warn(
                    "manifest.product-reserved",
                    format!(
                        "asset {asset_index} product {product_index} reserved field is 0x{product_reserved:08x}, expected zero"
                    ),
                );
            }
            if usize::try_from(path_len).ok() != Some(path.len()) {
                return error(
                    "manifest.product-path-length",
                    format!("asset {asset_index} product {product_index} path length mismatch"),
                );
            }
            // One shared ceiling: 7 = Strata, 8 = virtual texture, 9 = Glint
            // cards, matching kProductKindMax in CookedFormat.h.
            if kind > PRODUCT_KIND_MAX {
                return error(
                    "manifest.product-kind",
                    format!("asset {asset_index} product {product_index} has kind {kind}"),
                );
            }
            if codec > 2 {
                return error(
                    "manifest.product-codec",
                    format!("asset {asset_index} product {product_index} has codec {codec}"),
                );
            }
            if codec != 0 {
                ctx.warn(
                    "manifest.product-codec-reserved",
                    format!(
                        "asset {asset_index} product {product_index} uses codec {codec}; loose cooked products are stored uncompressed"
                    ),
                );
            }
            if size == 0 || size > MAX_PRODUCT_BYTES {
                return error(
                    "manifest.product-size",
                    format!("asset {asset_index} product {product_index} size {size} is invalid"),
                );
            }
            if !valid_relative_path(&path) {
                return error(
                    "manifest.product-path",
                    format!(
                        "asset {asset_index} product {product_index} path \"{path}\" is not a canonical relative path"
                    ),
                );
            }
            if !product_keys.insert((kind, sub)) {
                return error(
                    "manifest.duplicate-product",
                    format!("asset {asset_index} has duplicate (kind, sub) = ({kind}, {sub})"),
                );
            }
            if !asset_product_paths.insert(path.clone()) || !product_paths.insert(path) {
                return error(
                    "manifest.duplicate-product-path",
                    format!("asset {asset_index} product {product_index} duplicates product path"),
                );
            }
            product_count_total += 1;
        }

        let mut source_paths: HashSet<String> = HashSet::new();
        for dependency_index in 0..source_dependency_count {
            let size = reader.u64()?;
            let _hash_hi = reader.u64()?;
            let _hash_lo = reader.u64()?;
            let path_len = reader.u32()?;
            let dependency_reserved = reader.u32()?;
            let path = reader.string(MAX_PATH_BYTES)?.to_owned();
            if dependency_reserved != 0 {
                ctx.warn(
                    "manifest.source-dep-reserved",
                    format!(
                        "asset {asset_index} source dependency {dependency_index} reserved field is 0x{dependency_reserved:08x}, expected zero"
                    ),
                );
            }
            if usize::try_from(path_len).ok() != Some(path.len()) {
                return error(
                    "manifest.source-dep-path-length",
                    format!(
                        "asset {asset_index} source dependency {dependency_index} path length mismatch"
                    ),
                );
            }
            if !valid_relative_path(&path) || size > MAX_SOURCE_BYTES {
                return error(
                    "manifest.source-dep",
                    format!("asset {asset_index} source dependency {dependency_index} is invalid"),
                );
            }
            if !source_paths.insert(path) {
                return error(
                    "manifest.duplicate-source-dep",
                    format!("asset {asset_index} has a duplicate source dependency"),
                );
            }
            source_dependency_total += 1;
        }

        let mut dependency_keys: HashSet<(u64, u64, u32, u32)> = HashSet::new();
        let mut dependencies = Vec::with_capacity(asset_dependency_count as usize);
        for dependency_index in 0..asset_dependency_count {
            let dependency_hi = reader.u64()?;
            let dependency_lo = reader.u64()?;
            let kind = reader.u32()?;
            let sub = reader.u32()?;
            if dependency_hi == 0 && dependency_lo == 0 {
                return error(
                    "manifest.asset-dep-id",
                    format!("asset {asset_index} dependency {dependency_index} has a zero id"),
                );
            }
            if kind > PRODUCT_KIND_MAX {
                return error(
                    "manifest.asset-dep-kind",
                    format!("asset {asset_index} dependency {dependency_index} has kind {kind}"),
                );
            }
            if !dependency_keys.insert((dependency_hi, dependency_lo, kind, sub)) {
                return error(
                    "manifest.duplicate-asset-dep",
                    format!("asset {asset_index} has a duplicate asset dependency"),
                );
            }
            dependencies.push((dependency_hi, dependency_lo));
            asset_dependency_total += 1;
        }
        dependencies_by_asset.push((asset_index as usize, dependencies));
        if product_count == 0 {
            return error(
                "manifest.asset-no-products",
                format!("asset {asset_index} has no products"),
            );
        }
    }

    if !reader.at_end() {
        return error(
            "manifest.trailing-payload",
            format!("{} trailing payload bytes remain", reader.remaining()),
        );
    }

    // Dependency order: the documented invariant is dependencies first. A
    // missing target or a forward edge is a warning in a normal audit and a
    // failure under --strict.
    let positions: HashMap<(u64, u64), usize> = asset_order
        .iter()
        .enumerate()
        .map(|(index, &id)| (id, index))
        .collect();
    for &(asset_index, ref dependencies) in &dependencies_by_asset {
        for &(dependency_hi, dependency_lo) in dependencies {
            match positions.get(&(dependency_hi, dependency_lo)) {
                None => ctx.warn(
                    "manifest.dependency-missing",
                    format!(
                        "asset {asset_index} depends on {dependency_hi:016x}:{dependency_lo:016x}, which is not in this manifest"
                    ),
                ),
                Some(&position) if position >= asset_index => ctx.warn(
                    "manifest.dependency-order",
                    format!(
                        "asset {asset_index} depends on asset {position}, which is not earlier in dependency order"
                    ),
                ),
                Some(_) => {}
            }
        }
    }

    Ok(ManifestSummary {
        package,
        platform,
        profile,
        cooker,
        asset_count,
        product_count: product_count_total,
        source_dependency_count: source_dependency_total,
        asset_dependency_count: asset_dependency_total,
        declared_file_size: stored_file_size,
    })
}
