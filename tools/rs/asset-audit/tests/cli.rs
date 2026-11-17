mod builders;

use std::path::{Path, PathBuf};
use std::process::{Command, Output};
use std::sync::atomic::{AtomicU64, Ordering};

use builders::*;

static NEXT: AtomicU64 = AtomicU64::new(0);

struct TempDir(PathBuf);

impl TempDir {
    fn new() -> Self {
        let path = std::env::temp_dir().join(format!(
            "whale-asset-audit-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        std::fs::create_dir_all(&path).unwrap();
        Self(path)
    }

    fn path(&self, name: &str) -> PathBuf {
        self.0.join(name)
    }

    fn write(&self, name: &str, bytes: &[u8]) -> PathBuf {
        let path = self.path(name);
        std::fs::write(&path, bytes).unwrap();
        path
    }
}

impl Drop for TempDir {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

fn binary() -> &'static str {
    env!("CARGO_BIN_EXE_whale_asset_audit")
}

fn run(args: &[&Path]) -> Output {
    Command::new(binary())
        .args(args)
        .output()
        .expect("run whale_asset_audit")
}

fn run_owned(args: &[String]) -> Output {
    Command::new(binary())
        .args(args)
        .output()
        .expect("run whale_asset_audit")
}

#[test]
fn cli_exit_codes_for_valid_invalid_and_missing_inputs() {
    let dir = TempDir::new();
    let valid = dir.write("cube.kmesh", &build_mesh(2, 1, true));
    let mut corrupt = build_mesh(2, 1, true);
    corrupt[0] ^= 0xff;
    let invalid = dir.write("corrupt.kmesh", &corrupt);
    let missing = dir.path("missing.kmesh");

    let output = run(&[&valid]);
    assert_eq!(
        output.status.code(),
        Some(0),
        "{}",
        String::from_utf8_lossy(&output.stderr)
    );

    let output = run(&[&invalid]);
    assert_eq!(output.status.code(), Some(2));

    let output = run(&[&missing]);
    assert_eq!(output.status.code(), Some(3));
}

#[test]
fn cli_detects_magic_without_a_cooked_extension() {
    let dir = TempDir::new();
    let path = dir.write("mystery.bin", &build_texture(1, 8, 8, 4));
    let output = run(&[&path]);
    assert_eq!(output.status.code(), Some(0));
    assert!(String::from_utf8_lossy(&output.stdout).contains("texture"));
}

#[test]
fn cli_strict_promotes_warnings() {
    let dir = TempDir::new();
    // Meshlets without the flag are a valid format but an advisory warning.
    let path = dir.write("warn.kmesh", &build_mesh(2, 0, true));
    let normal = run(&[&path]);
    assert_eq!(normal.status.code(), Some(0));
    let strict = run_owned(&[path.to_string_lossy().into_owned(), "--strict".to_owned()]);
    assert_eq!(strict.status.code(), Some(2));
}

#[test]
fn cli_json_is_deterministic_and_written_atomically_enough() {
    let dir = TempDir::new();
    let mesh = dir.write("cube.kmesh", &build_mesh(1, 0, false));
    let json_one = dir.path("one.json");
    let json_two = dir.path("two.json");

    let output = run_owned(&[
        mesh.to_string_lossy().into_owned(),
        "--json".to_owned(),
        json_one.to_string_lossy().into_owned(),
    ]);
    assert_eq!(output.status.code(), Some(0));
    let output = run_owned(&[
        mesh.to_string_lossy().into_owned(),
        "--json".to_owned(),
        json_two.to_string_lossy().into_owned(),
    ]);
    assert_eq!(output.status.code(), Some(0));

    let first = std::fs::read(&json_one).unwrap();
    let second = std::fs::read(&json_two).unwrap();
    assert_eq!(
        first, second,
        "JSON report must be byte-for-byte deterministic"
    );
    let text = String::from_utf8(first).unwrap();
    assert!(text.contains("\"tool\": \"whale_asset_audit\""));
    assert!(text.contains("\"format\": \"mesh\""));
    assert!(text.contains("\"status\": \"ok\""));
    assert!(text.contains("\"lod_count\": 0"));
    assert!(!text.contains("timestamp"));
}

#[test]
fn cli_text_report_is_deterministic() {
    let dir = TempDir::new();
    let pak = dir.write(
        "archive.whalepak",
        &build_pak(&[PakSpec::plain("a.bin", (1, 1), vec![1, 2, 3])], 1),
    );
    let first = run(&[&pak]);
    let second = run(&[&pak]);
    assert_eq!(first.status.code(), Some(0));
    assert_eq!(first.stdout, second.stdout);
    let text = String::from_utf8(first.stdout).unwrap();
    assert!(text.contains("ok       pak"));
    assert!(text.contains("entries=1"));
}

#[test]
fn cli_reports_usage_errors_as_invalid() {
    let output = Command::new(binary()).output().unwrap();
    assert_eq!(output.status.code(), Some(2));
    assert!(String::from_utf8_lossy(&output.stderr).contains("no input paths"));

    let output = Command::new(binary()).arg("--unknown").output().unwrap();
    assert_eq!(output.status.code(), Some(2));
}

#[test]
fn cli_audits_all_four_container_families() {
    let dir = TempDir::new();
    let mesh = dir.write("cube.kmesh", &build_mesh(2, 1, true));
    let texture = dir.write("checker.ktex", &build_texture(2, 16, 16, 5));
    let manifest = dir.write("manifest.whalebin", &build_manifest(&[AssetSpec::cube()]));
    let pak = dir.write(
        "archive.whalepak",
        &build_pak(
            &[PakSpec::plain("meshes/cube.kmesh", (1, 1), vec![0u8; 128])],
            1,
        ),
    );

    let output = run(&[&mesh, &texture, &manifest, &pak]);
    assert_eq!(output.status.code(), Some(0));
    let text = String::from_utf8(output.stdout).unwrap();
    assert!(text.contains("mesh"));
    assert!(text.contains("texture"));
    assert!(text.contains("manifest"));
    assert!(text.contains("pak"));
}

#[test]
fn cli_layer_verifies_a_delta_pak() {
    let temp = TempDir::new();
    let base = vec![0x61u8; 4096];
    let mut new = base.clone();
    new[9] = 0x62;
    let layer = temp.write(
        "base.whalepak",
        &build_pak(&[PakSpec::plain("base.bin", (1, 1), base.clone())], 1),
    );
    let patch = temp.write(
        "patch.whalepak",
        &build_pak(
            &[PakSpec {
                delta_base: Some(base),
                ..PakSpec::plain("delta.bin", (2, 2), new)
            }],
            1,
        ),
    );

    let v1 = Command::new(binary()).arg(&patch).output().unwrap();
    assert_eq!(v1.status.code(), Some(0));
    let v1_text = String::from_utf8(v1.stdout).unwrap();
    assert!(v1_text.contains("pak.delta-unverified"));
    assert!(v1_text.contains("verified=0"));

    let v2 = Command::new(binary())
        .arg("--layer")
        .arg(&layer)
        .arg(&patch)
        .output()
        .unwrap();
    assert_eq!(v2.status.code(), Some(0));
    let v2_text = String::from_utf8(v2.stdout).unwrap();
    assert!(!v2_text.contains("pak.delta-unverified"));
    assert!(v2_text.contains("verified=1"));
}
