//! Native measurements for item 5 (mixer) and item 7 (wasm-safe exports).
//!
//! Provenance: wall-clock averages via `std::time::Instant`, debug profile,
//! single package only (`cargo test -p whale-dsp-core -- --nocapture`).
//! The wasm32 target is not installed, so the same exports are timed natively
//! as a proxy; they contain no std/allocator usage by construction.

use std::time::Instant;

use whale_dsp_core::mixer::Mixer;
use whale_dsp_core::wasm_api::{wa_crc32, wa_gzip, wa_gzip_bound};

#[test]
fn measurement_mixer_and_wasm_exports() {
    let source = [0.5f32; 128];
    let mut mixer = Mixer::new();
    for voice in 0..8 {
        mixer.set_source(voice, &source, true).unwrap();
        mixer.set_gain(voice, 0.25).unwrap();
        mixer.set_active(voice, true).unwrap();
    }
    let mut left = [0.0f32; 128];
    let mut right = [0.0f32; 128];
    let iterations = 10_000u128;
    let t0 = Instant::now();
    for _ in 0..iterations {
        mixer.process(&mut left, &mut right);
    }
    let mixer_ns = t0.elapsed().as_nanos() / iterations;
    eprintln!("MEASURE mixer.process (8 voices x 128 frames): {mixer_ns} ns/call (debug)");

    let payload = vec![0xABu8; 4096];
    let bound = wa_gzip_bound(payload.len() as u32) as usize;
    let mut packed = vec![0u8; bound];
    let t1 = Instant::now();
    for _ in 0..iterations {
        unsafe { wa_gzip(payload.as_ptr(), payload.len() as u32, packed.as_mut_ptr(), bound as u32) };
    }
    let gzip_ns = t1.elapsed().as_nanos() / iterations;
    let t2 = Instant::now();
    for _ in 0..iterations {
        unsafe { wa_crc32(payload.as_ptr(), payload.len() as u32) };
    }
    let crc_ns = t2.elapsed().as_nanos() / iterations;
    eprintln!("MEASURE wasm exports (4 KiB): wa_gzip {gzip_ns} ns/call, wa_crc32 {crc_ns} ns/call (native debug)");

    assert!(mixer_ns > 0 && gzip_ns > 0 && crc_ns > 0);
    assert!(left.iter().chain(right.iter()).all(|v| v.is_finite()));
}
