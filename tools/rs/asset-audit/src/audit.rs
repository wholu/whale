//! File audit orchestration, deterministic text/JSON reports, and exit policy.

use std::fmt::Write as _;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

use crate::common::{MAX_COOKED_BYTES, MAX_MANIFEST_BYTES, MAX_PAK_BYTES};
use crate::diag::{Diagnostic, Parsed, Severity};
use crate::hash::hash64;
use crate::manifest::ManifestSummary;
use crate::mesh::MeshSummary;
use crate::pak::{PakLayer, PakSummary};
use crate::patch::PatchSummary;
use crate::texture::TextureSummary;
use crate::{manifest, mesh, pak, patch, texture};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FormatKind {
    Mesh,
    Texture,
    Manifest,
    Patch,
    Pak,
    Unknown,
}

impl FormatKind {
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Mesh => "mesh",
            Self::Texture => "texture",
            Self::Manifest => "manifest",
            Self::Patch => "patch",
            Self::Pak => "pak",
            Self::Unknown => "unknown",
        }
    }

    pub const fn extension(self) -> &'static str {
        match self {
            Self::Mesh => ".kmesh",
            Self::Texture => ".ktex",
            Self::Manifest => ".whalebin",
            Self::Patch => ".whalebin",
            Self::Pak => ".whalepak",
            Self::Unknown => "",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Status {
    Ok,
    Invalid,
    IoError,
}

impl Status {
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Ok => "ok",
            Self::Invalid => "invalid",
            Self::IoError => "io-error",
        }
    }
}

#[derive(Debug, Clone)]
pub enum Details {
    Mesh(MeshSummary),
    Texture(TextureSummary),
    Manifest(ManifestSummary),
    Patch(PatchSummary),
    Pak(PakSummary),
    Unknown,
}

#[derive(Debug, Clone)]
pub struct FileReport {
    pub path: String,
    pub format: FormatKind,
    pub status: Status,
    pub size: u64,
    pub fingerprint: u64,
    pub details: Details,
    pub diagnostics: Vec<Diagnostic>,
}

#[derive(Debug, Clone)]
pub struct AuditReport {
    pub strict: bool,
    pub files: Vec<FileReport>,
}

#[derive(Debug, Clone)]
pub struct AuditSummary {
    pub files: usize,
    pub ok: usize,
    pub invalid: usize,
    pub io_errors: usize,
    pub warnings: usize,
}

impl AuditReport {
    pub fn summary(&self) -> AuditSummary {
        let mut summary = AuditSummary {
            files: self.files.len(),
            ok: 0,
            invalid: 0,
            io_errors: 0,
            warnings: 0,
        };
        for file in &self.files {
            match file.status {
                Status::Ok => summary.ok += 1,
                Status::Invalid => summary.invalid += 1,
                Status::IoError => summary.io_errors += 1,
            }
            summary.warnings += file
                .diagnostics
                .iter()
                .filter(|diagnostic| diagnostic.severity == Severity::Warning)
                .count();
        }
        summary
    }

    pub fn exit_code(&self) -> i32 {
        if self.files.iter().any(|file| file.status == Status::IoError) {
            3
        } else if self.files.iter().any(|file| file.status == Status::Invalid) {
            2
        } else {
            0
        }
    }
}

enum InputError {
    Io(String),
    Invalid(&'static str, String),
}

pub fn audit_path(path: &Path, strict: bool) -> FileReport {
    audit_path_with_layers(path, strict, &[])
}

pub fn audit_path_with_layers(path: &Path, strict: bool, layers: &[PakLayer]) -> FileReport {
    let display_path = path.to_string_lossy().into_owned();
    match read_input(path) {
        Ok((bytes, detected)) => {
            audit_bytes_with_layers(&display_path, detected, &bytes, strict, layers)
        }
        Err(InputError::Io(message)) => FileReport {
            path: display_path,
            format: FormatKind::Unknown,
            status: Status::IoError,
            size: 0,
            fingerprint: 0,
            details: Details::Unknown,
            diagnostics: vec![Diagnostic::error("io.open", message)],
        },
        Err(InputError::Invalid(code, message)) => FileReport {
            path: display_path,
            format: FormatKind::Unknown,
            status: Status::Invalid,
            size: 0,
            fingerprint: 0,
            details: Details::Unknown,
            diagnostics: vec![Diagnostic::error(code, message)],
        },
    }
}

fn read_input(path: &Path) -> Result<(Vec<u8>, FormatKind), InputError> {
    let mut file = File::open(path).map_err(|error| {
        InputError::Io(format!("failed to open \"{}\": {error}", path.display()))
    })?;
    let metadata = file.metadata().map_err(|error| {
        InputError::Io(format!("failed to stat \"{}\": {error}", path.display()))
    })?;
    let size = metadata.len();
    let extension_kind = kind_from_extension(path);
    // Sniff the magic before pulling the whole file into memory so an oversized
    // input under an unknown extension cannot force a multi-gigabyte allocation
    // just to discover that it is not a container.
    let mut head = [0u8; 8];
    let head_length = usize::try_from(size.min(8)).unwrap_or(0);
    file.read_exact(&mut head[..head_length]).map_err(|error| {
        InputError::Io(format!("failed to read \"{}\": {error}", path.display()))
    })?;
    file.seek(SeekFrom::Start(0)).map_err(|error| {
        InputError::Io(format!("failed to rewind \"{}\": {error}", path.display()))
    })?;
    let hint = detect_kind(&head[..head_length]).or(if extension_kind == FormatKind::Unknown {
        None
    } else {
        Some(extension_kind)
    });
    let cap = match hint {
        Some(FormatKind::Pak) => MAX_PAK_BYTES,
        Some(FormatKind::Mesh | FormatKind::Texture | FormatKind::Manifest | FormatKind::Patch) => {
            MAX_COOKED_BYTES.max(MAX_MANIFEST_BYTES)
        }
        Some(FormatKind::Unknown) | None => MAX_COOKED_BYTES.max(MAX_MANIFEST_BYTES),
    };
    if size > cap {
        return Err(InputError::Invalid(
            "io.size-budget",
            format!(
                "\"{}\" is {size} bytes, over the {cap}-byte input cap",
                path.display()
            ),
        ));
    }
    let mut bytes = Vec::with_capacity(usize::try_from(size).unwrap_or(0).min(16 * 1024 * 1024));
    file.read_to_end(&mut bytes).map_err(|error| {
        InputError::Io(format!("failed to read \"{}\": {error}", path.display()))
    })?;
    if bytes.is_empty() {
        return Err(InputError::Invalid(
            "format.empty",
            "file is empty".to_owned(),
        ));
    }
    let detected = detect_kind(&bytes).or(if extension_kind == FormatKind::Unknown {
        None
    } else {
        Some(extension_kind)
    });
    match detected {
        Some(kind) => Ok((bytes, kind)),
        None => Err(InputError::Invalid(
            "format.unknown",
            "unrecognized magic and no known extension".to_owned(),
        )),
    }
}

fn kind_from_extension(path: &Path) -> FormatKind {
    match path
        .extension()
        .and_then(|extension| extension.to_str())
        .unwrap_or_default()
        .to_ascii_lowercase()
        .as_str()
    {
        "kmesh" => FormatKind::Mesh,
        "ktex" => FormatKind::Texture,
        "whalepak" => FormatKind::Pak,
        "whalebin" => FormatKind::Manifest,
        _ => FormatKind::Unknown,
    }
}

fn detect_kind(bytes: &[u8]) -> Option<FormatKind> {
    if bytes.starts_with(b"WHLMANIF") {
        Some(FormatKind::Manifest)
    } else if bytes.starts_with(b"WHLPATCH") {
        Some(FormatKind::Patch)
    } else if bytes.starts_with(b"WHLPAK\0\0") {
        Some(FormatKind::Pak)
    } else if bytes.starts_with(b"WHLM") {
        Some(FormatKind::Mesh)
    } else if bytes.starts_with(b"WHLT") {
        Some(FormatKind::Texture)
    } else {
        None
    }
}

pub fn audit_bytes(path: &str, kind: FormatKind, bytes: &[u8], strict: bool) -> FileReport {
    audit_bytes_with_layers(path, kind, bytes, strict, &[])
}

/// v2: same audit with lower paks mounted, so WHALED delta entries can be
/// reconstructed and verified instead of only reported as unverified.
pub fn audit_bytes_with_layers(
    path: &str,
    kind: FormatKind,
    bytes: &[u8],
    strict: bool,
    layers: &[PakLayer],
) -> FileReport {
    let parsed = match kind {
        FormatKind::Mesh => as_details(mesh::parse(bytes), Details::Mesh),
        FormatKind::Texture => as_details(texture::parse(bytes), Details::Texture),
        FormatKind::Manifest => as_details(manifest::parse(bytes), Details::Manifest),
        FormatKind::Patch => as_details(patch::parse(bytes), Details::Patch),
        FormatKind::Pak => as_details(pak::parse_with_layers(bytes, layers), Details::Pak),
        FormatKind::Unknown => Parsed::invalid(vec![Diagnostic::error(
            "format.unknown",
            "unrecognized cooked asset magic",
        )]),
    };
    let mut parsed = parsed;
    if parsed.summary.is_none()
        && !parsed
            .diagnostics
            .iter()
            .any(|diagnostic| diagnostic.severity == Severity::Error)
    {
        parsed.diagnostics.push(Diagnostic::error(
            "internal.no-summary",
            "parser returned neither a summary nor an error",
        ));
    }
    let has_error = parsed
        .diagnostics
        .iter()
        .any(|diagnostic| diagnostic.severity == Severity::Error);
    let has_warning = parsed
        .diagnostics
        .iter()
        .any(|diagnostic| diagnostic.severity == Severity::Warning);
    let invalid = has_error || (strict && has_warning);
    let details = parsed.summary.unwrap_or(Details::Unknown);
    FileReport {
        path: path.to_owned(),
        format: kind,
        status: if invalid { Status::Invalid } else { Status::Ok },
        size: bytes.len() as u64,
        fingerprint: hash64(bytes),
        details,
        diagnostics: parsed.diagnostics,
    }
}

fn as_details<T>(parsed: Parsed<T>, wrap: impl FnOnce(T) -> Details) -> Parsed<Details> {
    Parsed {
        summary: parsed.summary.map(wrap),
        diagnostics: parsed.diagnostics,
    }
}

pub fn render_text(report: &AuditReport) -> String {
    let summary = report.summary();
    let mut out = String::new();
    let _ = writeln!(
        out,
        "whale_asset_audit {} (strict={})",
        env!("CARGO_PKG_VERSION"),
        if report.strict { "on" } else { "off" }
    );
    let _ = writeln!(
        out,
        "files: {}, ok: {}, invalid: {}, io-errors: {}, warnings: {}",
        summary.files, summary.ok, summary.invalid, summary.io_errors, summary.warnings
    );
    for file in &report.files {
        let _ = writeln!(
            out,
            "{:<8} {:<9} {:>10} B  {}",
            file.status.as_str(),
            file.format.as_str(),
            file.size,
            file.path
        );
        if let Some(detail) = detail_line(&file.details) {
            let _ = writeln!(out, "         {detail}");
        }
        for diagnostic in &file.diagnostics {
            let _ = writeln!(
                out,
                "         {} [{}]: {}",
                diagnostic.severity.as_str(),
                diagnostic.code,
                diagnostic.message
            );
        }
    }
    out
}

fn detail_line(details: &Details) -> Option<String> {
    match details {
        Details::Mesh(mesh) => Some(format!(
            "v{}.{} flags=0x{:08x} vertices={} indices={} submeshes={} lods={} meshlets={}",
            mesh.major,
            mesh.minor,
            mesh.flags,
            mesh.vertex_count,
            mesh.index_count,
            mesh.submesh_count,
            mesh.lod_count,
            mesh.meshlet_count
        )),
        Details::Texture(texture) => Some(format!(
            "v{}.{} flags=0x{:08x} {} {}x{} mips={} layers={} alpha={} cutoff={}",
            texture.major,
            texture.minor,
            texture.flags,
            texture.format,
            texture.width,
            texture.height,
            texture.mip_count,
            texture.layer_count,
            texture.alpha_mode,
            texture.alpha_cutoff
        )),
        Details::Manifest(manifest) => Some(format!(
            "package={} platform={} profile={} cooker={} assets={} products={}",
            manifest.package,
            manifest.platform,
            manifest.profile,
            manifest.cooker,
            manifest.asset_count,
            manifest.product_count
        )),
        Details::Patch(patch) => Some(format!(
            "sequence={} changes={} removals={} deltas={} package={} platform={}",
            patch.sequence,
            patch.change_count,
            patch.removal_count,
            patch.delta_count,
            patch.package,
            patch.platform
        )),
        Details::Pak(pak) => Some(format!(
            "v{}.{} entries={} codecs(none={} zstd={} delta={}) stored={} raw={} verified={}",
            pak.major,
            pak.minor,
            pak.entry_count,
            pak.codec_none,
            pak.codec_zstd,
            pak.codec_delta,
            pak.total_stored_bytes,
            pak.total_raw_bytes,
            pak.verified_entries
        )),
        Details::Unknown => None,
    }
}

pub fn render_json(report: &AuditReport) -> String {
    let summary = report.summary();
    let mut out = String::with_capacity(4096);
    out.push_str("{\n");
    let _ = writeln!(out, "  \"tool\": \"whale_asset_audit\",");
    let _ = writeln!(out, "  \"version\": \"{}\",", env!("CARGO_PKG_VERSION"));
    let _ = writeln!(out, "  \"strict\": {},", report.strict);
    out.push_str("  \"summary\": {\n");
    let _ = writeln!(out, "    \"files\": {},", summary.files);
    let _ = writeln!(out, "    \"ok\": {},", summary.ok);
    let _ = writeln!(out, "    \"invalid\": {},", summary.invalid);
    let _ = writeln!(out, "    \"io_errors\": {},", summary.io_errors);
    let _ = writeln!(out, "    \"warnings\": {}", summary.warnings);
    out.push_str("  },\n");
    out.push_str("  \"files\": [");
    if report.files.is_empty() {
        out.push_str("]\n");
    } else {
        out.push('\n');
        for (index, file) in report.files.iter().enumerate() {
            render_file_json(&mut out, file);
            if index + 1 != report.files.len() {
                out.push(',');
            }
            out.push('\n');
        }
        out.push_str("  ]\n");
    }
    out.push_str("}\n");
    out
}

fn render_file_json(out: &mut String, file: &FileReport) {
    out.push_str("    {\n");
    let _ = writeln!(out, "      \"path\": {},", json_string(&file.path));
    let _ = writeln!(
        out,
        "      \"format\": {},",
        json_string(file.format.as_str())
    );
    let _ = writeln!(
        out,
        "      \"status\": {},",
        json_string(file.status.as_str())
    );
    let _ = writeln!(out, "      \"size\": {},", file.size);
    let _ = writeln!(
        out,
        "      \"fingerprint_fnv1a64\": \"{:016x}\",",
        file.fingerprint
    );
    out.push_str("      \"details\": ");
    render_details_json(out, &file.details);
    out.push_str(",\n");
    out.push_str("      \"diagnostics\": [");
    if file.diagnostics.is_empty() {
        out.push_str("]\n");
    } else {
        out.push('\n');
        for (index, diagnostic) in file.diagnostics.iter().enumerate() {
            let _ = write!(
                out,
                "        {{\"severity\": {}, \"code\": {}, \"message\": {}}}",
                json_string(diagnostic.severity.as_str()),
                json_string(diagnostic.code),
                json_string(&diagnostic.message)
            );
            if index + 1 != file.diagnostics.len() {
                out.push(',');
            }
            out.push('\n');
        }
        out.push_str("      ]\n");
    }
    out.push_str("    }");
}

fn render_details_json(out: &mut String, details: &Details) {
    match details {
        Details::Mesh(mesh) => {
            let _ = write!(
                out,
                "{{\"major\": {}, \"minor\": {}, \"flags\": {}, \"vertex_count\": {}, \"index_count\": {}, \"submesh_count\": {}, \"meshlet_count\": {}, \"meshlet_vertex_count\": {}, \"meshlet_triangle_count\": {}, \"lod_count\": {}, \"bounds_min\": [{}, {}, {}], \"bounds_max\": [{}, {}, {}], \"declared_file_size\": {}}}",
                mesh.major,
                mesh.minor,
                mesh.flags,
                mesh.vertex_count,
                mesh.index_count,
                mesh.submesh_count,
                mesh.meshlet_count,
                mesh.meshlet_vertex_count,
                mesh.meshlet_triangle_count,
                mesh.lod_count,
                json_float(mesh.bounds_min[0]),
                json_float(mesh.bounds_min[1]),
                json_float(mesh.bounds_min[2]),
                json_float(mesh.bounds_max[0]),
                json_float(mesh.bounds_max[1]),
                json_float(mesh.bounds_max[2]),
                mesh.declared_file_size
            );
        }
        Details::Texture(texture) => {
            let _ = write!(
                out,
                "{{\"major\": {}, \"minor\": {}, \"flags\": {}, \"format\": {}, \"width\": {}, \"height\": {}, \"mip_count\": {}, \"layer_count\": {}, \"alpha_mode\": {}, \"alpha_cutoff\": {}, \"mip_bytes\": {}, \"declared_file_size\": {}}}",
                texture.major,
                texture.minor,
                texture.flags,
                json_string(texture.format),
                texture.width,
                texture.height,
                texture.mip_count,
                texture.layer_count,
                json_string(texture.alpha_mode),
                texture.alpha_cutoff,
                texture.mip_bytes,
                texture.declared_file_size
            );
        }
        Details::Manifest(manifest) => {
            let _ = write!(
                out,
                "{{\"package\": {}, \"platform\": {}, \"profile\": {}, \"cooker\": {}, \"asset_count\": {}, \"product_count\": {}, \"source_dependency_count\": {}, \"asset_dependency_count\": {}, \"declared_file_size\": {}}}",
                json_string(&manifest.package),
                json_string(&manifest.platform),
                json_string(&manifest.profile),
                json_string(&manifest.cooker),
                manifest.asset_count,
                manifest.product_count,
                manifest.source_dependency_count,
                manifest.asset_dependency_count,
                manifest.declared_file_size
            );
        }
        Details::Patch(patch) => {
            let _ = write!(
                out,
                "{{\"sequence\": {}, \"base_build_id\": \"{:016x}\", \"pak_build_id\": \"{:016x}\", \"pak_digest\": \"{}\", \"parent_chain_hash\": \"{}\", \"package\": {}, \"platform\": {}, \"change_count\": {}, \"removal_count\": {}, \"delta_count\": {}, \"declared_file_size\": {}}}",
                patch.sequence,
                patch.base_build_id,
                patch.pak_build_id,
                patch.pak_digest.hex(),
                patch.parent_chain_hash.hex(),
                json_string(&patch.package),
                json_string(&patch.platform),
                patch.change_count,
                patch.removal_count,
                patch.delta_count,
                patch.declared_file_size
            );
        }
        Details::Pak(pak) => {
            let _ = write!(
                out,
                "{{\"major\": {}, \"minor\": {}, \"entry_count\": {}, \"build_id\": \"{:016x}\", \"index_hash\": \"{}\", \"strings_hash\": \"{}\", \"codec_none\": {}, \"codec_zstd\": {}, \"codec_delta\": {}, \"total_stored_bytes\": {}, \"total_raw_bytes\": {}, \"verified_entries\": {}}}",
                pak.major,
                pak.minor,
                pak.entry_count,
                pak.build_id,
                pak.index_hash.hex(),
                pak.strings_hash.hex(),
                pak.codec_none,
                pak.codec_zstd,
                pak.codec_delta,
                pak.total_stored_bytes,
                pak.total_raw_bytes,
                pak.verified_entries
            );
        }
        Details::Unknown => out.push_str("null"),
    }
}

fn json_float(value: f32) -> String {
    if value == 0.0 && value.is_sign_negative() {
        "-0".to_owned()
    } else {
        format!("{value}")
    }
}

pub fn json_string(value: &str) -> String {
    let mut out = String::with_capacity(value.len() + 2);
    out.push('"');
    for character in value.chars() {
        match character {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            character if (character as u32) < 0x20 => {
                let _ = write!(out, "\\u{:04x}", character as u32);
            }
            character => out.push(character),
        }
    }
    out.push('"');
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn json_string_escapes_control_and_quotes() {
        assert_eq!(json_string("a\"b\\c\n"), "\"a\\\"b\\\\c\\n\"");
        assert_eq!(json_string("\u{1}"), "\"\\u0001\"");
    }

    #[test]
    fn exit_code_prefers_io_error() {
        let mut report = AuditReport {
            strict: false,
            files: vec![FileReport {
                path: "x".into(),
                format: FormatKind::Unknown,
                status: Status::Invalid,
                size: 0,
                fingerprint: 0,
                details: Details::Unknown,
                diagnostics: Vec::new(),
            }],
        };
        assert_eq!(report.exit_code(), 2);
        report.files.push(FileReport {
            path: "y".into(),
            format: FormatKind::Unknown,
            status: Status::IoError,
            size: 0,
            fingerprint: 0,
            details: Details::Unknown,
            diagnostics: Vec::new(),
        });
        assert_eq!(report.exit_code(), 3);
    }
}
