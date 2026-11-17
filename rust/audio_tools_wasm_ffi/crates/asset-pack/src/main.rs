//! `wpack` — minimal asset pack/verify/unpack CLI (item 6).
//!
//! Spec: `pack --out <pak> [--dry-run] <files...>`, `verify --pak <pak>`,
//! `unpack --pak <pak> --out <dir>`. Dry-run runs the full CRC + gzip + report
//! pipeline but never creates or overwrites the output file.
//!
//! Provenance: hand-rolled argument parsing keeps the dependency set at zero
//! (clap is cached but unnecessary here); all codec work is delegated to
//! `whale_asset_pack` so the CLI and the tests exercise the same code path.
//!
//! Test: `tests/roundtrip.rs` drives this binary through
//! `env!("CARGO_BIN_EXE_wpack")` for dry-run and full round-trip.
//!
//! Measurement: timings come from the library `Report` and are printed in ns.

use std::path::Path;

use whale_asset_pack::{AssetFile, pack, unpack, verify};

fn usage() {
    eprintln!("usage:");
    eprintln!("  wpack pack   --out <pak> [--dry-run] <file>...");
    eprintln!("  wpack verify --pak <pak>");
    eprintln!("  wpack unpack --pak <pak> --out <dir>");
}

fn flag_value(args: &[String], i: &mut usize, flag: &str) -> Result<String, String> {
    *i += 1;
    args.get(*i)
        .cloned()
        .ok_or_else(|| format!("missing value for {flag}"))
}

fn cmd_pack(args: &[String]) -> Result<(), String> {
    let mut out: Option<String> = None;
    let mut dry_run = false;
    let mut inputs: Vec<String> = Vec::new();
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--out" => out = Some(flag_value(args, &mut i, "--out")?),
            "--dry-run" => dry_run = true,
            s if s.starts_with('-') => return Err(format!("unknown flag: {s}")),
            s => inputs.push(s.to_string()),
        }
        i += 1;
    }
    let out = out.ok_or("--out is required")?;
    if inputs.is_empty() {
        return Err("at least one input file is required".to_string());
    }

    let owned: Vec<(String, Vec<u8>)> = inputs
        .iter()
        .map(|path| {
            let data = std::fs::read(path).map_err(|e| format!("read {path}: {e}"))?;
            let name = Path::new(path)
                .file_name()
                .map(|n| n.to_string_lossy().into_owned())
                .ok_or_else(|| format!("no file name in {path}"))?;
            Ok((name, data))
        })
        .collect::<Result<_, String>>()?;
    let files: Vec<AssetFile<'_>> = owned
        .iter()
        .map(|(name, data)| AssetFile { name, data })
        .collect();

    let (bytes, report) = pack(&files).map_err(|e| format!("pack: {e:?}"))?;
    println!(
        "packed {} file(s): raw {} B -> gzip {} B; crc {} ns, gzip {} ns (total {} ns)",
        report.files,
        report.raw_bytes,
        report.gzip_bytes,
        report.crc_ns,
        report.gzip_ns,
        report.total_ns()
    );
    if dry_run {
        println!("[dry-run] no file written to {out} ({} B would be written)", bytes.len());
    } else {
        std::fs::write(&out, &bytes).map_err(|e| format!("write {out}: {e}"))?;
        println!("wrote {out} ({} B)", bytes.len());
    }
    Ok(())
}

fn cmd_verify(args: &[String]) -> Result<(), String> {
    let mut pak: Option<String> = None;
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--pak" => pak = Some(flag_value(args, &mut i, "--pak")?),
            s if s.starts_with('-') => return Err(format!("unknown flag: {s}")),
            s => return Err(format!("unexpected argument: {s}")),
        }
        i += 1;
    }
    let pak = pak.ok_or("--pak is required")?;
    let bytes = std::fs::read(&pak).map_err(|e| format!("read {pak}: {e}"))?;
    let report = verify(&bytes).map_err(|e| format!("verify failed: {e:?}"))?;
    println!(
        "verify OK: {} file(s), raw {} B, gzip {} B, checksums valid",
        report.files, report.raw_bytes, report.gzip_bytes
    );
    Ok(())
}

fn cmd_unpack(args: &[String]) -> Result<(), String> {
    let mut pak: Option<String> = None;
    let mut out: Option<String> = None;
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--pak" => pak = Some(flag_value(args, &mut i, "--pak")?),
            "--out" => out = Some(flag_value(args, &mut i, "--out")?),
            s if s.starts_with('-') => return Err(format!("unknown flag: {s}")),
            s => return Err(format!("unexpected argument: {s}")),
        }
        i += 1;
    }
    let pak = pak.ok_or("--pak is required")?;
    let out = out.ok_or("--out is required")?;
    let bytes = std::fs::read(&pak).map_err(|e| format!("read {pak}: {e}"))?;
    let files = unpack(&bytes).map_err(|e| format!("unpack failed: {e:?}"))?;
    std::fs::create_dir_all(&out).map_err(|e| format!("mkdir {out}: {e}"))?;
    for file in &files {
        // Strip any stored path component to avoid traversal on extraction.
        let safe = Path::new(&file.name)
            .file_name()
            .map(|n| n.to_string_lossy().into_owned())
            .ok_or_else(|| format!("bad stored name: {}", file.name))?;
        let dest = Path::new(&out).join(safe);
        std::fs::write(&dest, &file.data).map_err(|e| format!("write {}: {e}", dest.display()))?;
        println!("extracted {} ({} B)", dest.display(), file.data.len());
    }
    Ok(())
}

fn run() -> Result<(), String> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    match args.first().map(String::as_str) {
        Some("pack") => cmd_pack(&args[1..]),
        Some("verify") => cmd_verify(&args[1..]),
        Some("unpack") => cmd_unpack(&args[1..]),
        _ => {
            usage();
            Err("unknown or missing command".to_string())
        }
    }
}

fn main() {
    if let Err(e) = run() {
        eprintln!("wpack: {e}");
        std::process::exit(1);
    }
}
