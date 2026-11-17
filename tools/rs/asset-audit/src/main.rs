//! `whale_asset_audit <path...> [--json out.json] [--strict]`
//!
//! Exit codes: 0 all inputs are valid, 2 at least one input is invalid (or a
//! warning under `--strict`), 3 at least one input or the report file could not
//! be read/written. IO takes precedence over invalidity so a truncated audit is
//! never reported as a clean content failure.

#![forbid(unsafe_code)]

use std::path::PathBuf;
use std::process::ExitCode;

use whale_asset_audit::{AuditReport, PakLayer, audit_path_with_layers, render_json, render_text};

struct Options {
    paths: Vec<PathBuf>,
    json: Option<PathBuf>,
    strict: bool,
    layers: Vec<PathBuf>,
}

fn usage() -> &'static str {
    "usage: whale_asset_audit <path...> [--json <out.json>] [--strict] [--layer <base.whalepak>...]\n\
     \n\
     Parses .kmesh, .ktex, manifest.whalebin, WHLPATCH manifests, and .whalepak\n\
     (including zstd codec-1 entries). With --layer, WHALED delta entries are\n\
     reconstructed against the mounted lower paks and their content hash is\n\
     verified; without it they remain informational warnings (v1 behaviour).\n\
     Reports are deterministic.\n\
     \n\
     exit: 0 valid, 2 invalid, 3 IO error"
}

fn parse_args() -> Result<Options, String> {
    let mut paths = Vec::new();
    let mut json = None;
    let mut strict = false;
    let mut layers = Vec::new();
    let mut args = std::env::args().skip(1);
    let mut options_done = false;
    while let Some(argument) = args.next() {
        if !options_done && argument == "--" {
            options_done = true;
        } else if !options_done && argument == "--strict" {
            strict = true;
        } else if !options_done && (argument == "--help" || argument == "-h") {
            print!("{}", usage());
            std::process::exit(0);
        } else if !options_done && (argument == "--version" || argument == "-V") {
            println!("whale_asset_audit {}", env!("CARGO_PKG_VERSION"));
            std::process::exit(0);
        } else if !options_done && argument == "--json" {
            let value = args
                .next()
                .ok_or_else(|| "--json requires an output path".to_owned())?;
            json = Some(PathBuf::from(value));
        } else if !options_done && argument == "--layer" {
            let value = args
                .next()
                .ok_or_else(|| "--layer requires a pak path".to_owned())?;
            layers.push(PathBuf::from(value));
        } else if !options_done {
            if let Some(value) = argument.strip_prefix("--layer=") {
                if value.is_empty() {
                    return Err("--layer requires a non-empty pak path".to_owned());
                }
                layers.push(PathBuf::from(value));
            } else if let Some(value) = argument.strip_prefix("--json=") {
                if value.is_empty() {
                    return Err("--json requires a non-empty output path".to_owned());
                }
                json = Some(PathBuf::from(value));
            } else if argument.starts_with('-') && argument != "-" {
                return Err(format!("unknown option {argument}"));
            } else {
                paths.push(PathBuf::from(argument));
            }
        } else {
            paths.push(PathBuf::from(argument));
        }
    }
    if paths.is_empty() {
        return Err("no input paths".to_owned());
    }
    Ok(Options {
        paths,
        json,
        strict,
        layers,
    })
}

fn main() -> ExitCode {
    let options = match parse_args() {
        Ok(options) => options,
        Err(message) => {
            eprintln!("whale_asset_audit: {message}");
            eprintln!("{}", usage());
            return ExitCode::from(2);
        }
    };

    let mut layers = Vec::with_capacity(options.layers.len());
    for path in &options.layers {
        let bytes = match std::fs::read(path) {
            Ok(bytes) => bytes,
            Err(error) => {
                eprintln!(
                    "whale_asset_audit: failed to read layer \"{}\": {error}",
                    path.display()
                );
                return ExitCode::from(3);
            }
        };
        match PakLayer::new(bytes) {
            Ok(layer) => layers.push(layer),
            Err(error) => {
                eprintln!(
                    "whale_asset_audit: layer \"{}\" is not a valid pak: {}",
                    path.display(),
                    error
                );
                return ExitCode::from(3);
            }
        }
    }

    let mut files = Vec::with_capacity(options.paths.len());
    for path in &options.paths {
        files.push(audit_path_with_layers(path, options.strict, &layers));
    }
    let report = AuditReport {
        strict: options.strict,
        files,
    };

    print!("{}", render_text(&report));

    if let Some(path) = options.json {
        let json = render_json(&report);
        if let Err(error) = std::fs::write(&path, json) {
            eprintln!(
                "whale_asset_audit: failed to write JSON report \"{}\": {error}",
                path.display()
            );
            return ExitCode::from(3);
        }
    }

    ExitCode::from(report.exit_code() as u8)
}
