//! whale-dsp-core — the allocation-free, `no_std` heart of the audio tools.
//!
//! Spec (items 5 + 7): fixed-capacity realtime mixer/spatial panner whose
//! `process` path touches only stack + caller memory, plus raw C exports that
//! are valid on `wasm32-unknown-unknown` linear memory with no allocator and
//! no `wasm-bindgen`.
//!
//! Provenance:
//!   * equal-power panning (cos/sin at +/-45 deg) is the standard game-audio
//!     constant-power law; distance attenuation is the usual `1/(1+k*d^2)`.
//!   * CRC-32 = IEEE 802.3 / RFC 1952 reflected polynomial 0xEDB88320.
//!   * gzip = RFC 1952 wrapper around RFC 1951 DEFLATE *stored* blocks.
//!   * the `#[unsafe(no_mangle)] extern "C"` spelling matches
//!     `engine/safety/src/lib.rs` in this repository (house style).
//!
//! Test: `cargo test --manifest-path rust/audio_tools_wasm_ffi/Cargo.toml
//!        -p whale-dsp-core --parallel 2` (unit tests in each module; the
//!        hard allocation count test lives in the asset-pack/ffi crates'
//!        integration tests where a custom global allocator can be installed).
//!
//! Measurement: see README.md. The DSP hot path is constant work per frame
//! (MAX_VOICES x MAX_BLOCK_FRAMES) and performs zero heap operations.

#![no_std]

// Unit tests need the std test harness; production builds stay no_std.
#[cfg(test)]
extern crate std;

pub mod crc;
pub mod gzip;
pub mod mixer;
pub mod spatial;
pub mod wasm_api;

/// Bumped on any layout/behaviour change of the exported `wa_*` surface.
pub const CORE_VERSION: u32 = 1;
