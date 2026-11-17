//! Item 6 tests: round-trip, dry-run, corruption and timing.
//!
//! Provenance: exercises the same `whale_asset_pack` library the CLI uses;
//! temp dirs are built from pid + a counter so no extra tempfile dependency.

use std::path::PathBuf;
use std::process::Command;
use std::sync::atomic::{AtomicUsize, Ordering};

use whale_asset_pack::{AssetFile, PackError, pack, unpack, verify};

static COUNTER: AtomicUsize = AtomicUsize::new(0);

fn temp_dir(tag: &str) -> PathBuf {
    let n = COUNTER.fetch_add(1, Ordering::Relaxed);
    let dir = std::env::temp_dir().join(format!("wpack-{tag}-{}-{n}", std::process::id()));
    std::fs::create_dir_all(&dir).expect("create temp dir");
    dir
}

#[test]
fn library_roundtrip_and_verify() {
    let empty: Vec<u8> = Vec::new();
    let small = b"hello whale audio".to_vec();
    let large: Vec<u8> = (0..200_000u32).map(|i| (i % 251) as u8).collect();
    let files = [
        AssetFile { name: "empty.bin", data: &empty },
        AssetFile { name: "small.txt", data: &small },
        AssetFile { name: "large.bin", data: &large },
    ];

    let (pak, report) = pack(&files).expect("pack");
    assert_eq!(report.files, 3);
    assert_eq!(report.raw_bytes, 200_017);
    assert!(report.gzip_bytes > report.raw_bytes, "stored-block gzip has container overhead");

    let v = verify(&pak).expect("verify");
    assert_eq!(v.files, 3);
    assert_eq!(v.raw_bytes, report.raw_bytes);

    let out = unpack(&pak).expect("unpack");
    assert_eq!(out.len(), 3);
    assert_eq!(out[0].name, "empty.bin");
    assert_eq!(out[0].data, empty);
    assert_eq!(out[1].name, "small.txt");
    assert_eq!(out[1].data, small);
    assert_eq!(out[2].name, "large.bin");
    assert_eq!(out[2].data, large);
}

#[test]
fn corrupt_package_is_rejected() {
    let data = b"integrity matters".to_vec();
    let files = [AssetFile { name: "a.bin", data: &data }];
    let (mut pak, _) = pack(&files).unwrap();
    let last = pak.len() - 1;
    pak[last] ^= 0xFF;
    assert_eq!(verify(&pak), Err(PackError::ChecksumMismatch));
    assert_eq!(unpack(&pak), Err(PackError::ChecksumMismatch));

    let (mut pak, _) = pack(&files).unwrap();
    pak[0] ^= 0xFF;
    assert_eq!(verify(&pak), Err(PackError::BadMagic));
}

#[test]
fn cli_dry_run_writes_nothing() {
    let dir = temp_dir("dry");
    let input = dir.join("input.bin");
    let out = dir.join("should-not-exist.pak");
    std::fs::write(&input, b"dry run payload").unwrap();

    let output = Command::new(env!("CARGO_BIN_EXE_wpack"))
        .args(["pack", "--dry-run", "--out"])
        .arg(&out)
        .arg(&input)
        .output()
        .expect("run wpack");
    assert!(output.status.success(), "{}", String::from_utf8_lossy(&output.stderr));
    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(stdout.contains("[dry-run]"), "{stdout}");
    assert!(!out.exists(), "dry-run must not create the output file");
}

#[test]
fn cli_full_roundtrip() {
    let dir = temp_dir("cli");
    let input = dir.join("source.bin");
    let payload: Vec<u8> = (0..4096u32).map(|i| (i % 257) as u8).collect();
    std::fs::write(&input, &payload).unwrap();
    let pak = dir.join("bundle.pak");
    let extracted = dir.join("out");

    for args in [
        vec!["pack", "--out"],
        vec!["verify", "--pak"],
        vec!["unpack", "--pak"],
    ] {
        let mut cmd = Command::new(env!("CARGO_BIN_EXE_wpack"));
        match args[0] {
            "pack" => {
                cmd.args(["pack", "--out"]).arg(&pak).arg(&input);
            }
            "verify" => {
                cmd.args(["verify", "--pak"]).arg(&pak);
            }
            _ => {
                cmd.args(["unpack", "--pak"]).arg(&pak).args(["--out"]).arg(&extracted);
            }
        }
        let output = cmd.output().expect("run wpack");
        assert!(output.status.success(), "{}", String::from_utf8_lossy(&output.stderr));
    }
    assert_eq!(std::fs::read(extracted.join("source.bin")).unwrap(), payload);
}

#[test]
fn measurement_gzip_crc_time() {
    let payload: Vec<u8> = (0..65_536u32).map(|i| (i % 101) as u8).collect();
    let files = [AssetFile { name: "measured.bin", data: &payload }];
    let iterations = 5u128;
    let mut total_crc = 0u128;
    let mut total_gzip = 0u128;
    for _ in 0..iterations {
        let (_, report) = pack(&files).unwrap();
        total_crc += report.crc_ns;
        total_gzip += report.gzip_ns;
    }
    let avg_crc = total_crc / iterations;
    let avg_gzip = total_gzip / iterations;
    eprintln!(
        "MEASURE 64 KiB stored-gzip: crc {avg_crc} ns/op, gzip-container {avg_gzip} ns/op (5 runs)"
    );
    assert!(avg_crc > 0 && avg_gzip > 0);
}
