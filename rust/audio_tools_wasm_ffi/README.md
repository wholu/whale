# audio_tools_wasm_ffi — items 5–8

Standalone Rust tree for the last four tasks. It is a **nested workspace**: the
`[workspace]` table in this directory's `Cargo.toml` detaches it from the repo
root workspace. **The root `Cargo.toml` / `Cargo.lock` were not modified.**
Nothing under `resources/`, `samples/` or `samples/pbr/main.cpp` was touched.
No commit or push was made.

```
rust/audio_tools_wasm_ffi/
├── Cargo.toml              # nested workspace root (3 members)
├── .cargo/config.toml      # wasm target aliases/config
├── README.md               # this file
├── include/whale_audio_ffi.h
└── crates/
    ├── dsp-core/           # no_std, zero deps: mixer, spatial, CRC-32, gzip, wa_* exports
    ├── asset-pack/         # wpack CLI + WPAK container, checksums, dry-run
    └── audio-ffi/          # cdylib C ABI + Rust-side FFI/no-alloc tests
```

## Build / test (weak-machine friendly)

Only one package at a time, only this manifest, offline:

```powershell
$M = "rust/audio_tools_wasm_ffi/Cargo.toml"   # from the worktree root
cargo test --manifest-path $M -p whale-dsp-core     -j 2 --offline -- --test-threads=2 --nocapture
cargo test --manifest-path $M -p whale-asset-pack   -j 2 --offline -- --test-threads=2 --nocapture
cargo test --manifest-path $M -p whale-audio-ffi    -j 2 --offline -- --test-threads=2 --nocapture
cargo build --manifest-path $M -p whale-audio-ffi   -j 2 --offline   # cdylib
```

Note: `cargo test --parallel 2` is **not** a valid flag on this toolchain
(cargo 1.99.1); the equivalent used above is `-j 2` (build jobs) plus
`-- --test-threads=2` (test harness threads). No external crates are used, so
`--offline` always resolves.

**Result:** 21 + 1 + 5 + 3 + 1 = **31 tests passed, 0 failed** (plus 0 doc
tests). `whale_audio_ffi.dll` builds successfully.

## Per-item summary

| # | Spec (ngắn) | Provenance | Test | Measurement |
|---|---|---|---|---|
| 5 | Fixed-capacity mixer (`MAX_VOICES=16`, `MAX_BLOCK_FRAMES=128`); allocation-free `process`; equal-power pan; all outputs finite | Equal-power law `sqrt((1±pan)/2)` + `1/(1+0.01·d²)`; fixed-array design follows `engine/safety` status-code style | `dsp-core` 21 unit tests (finite/determinism/caps); `audio-ffi/tests/no_alloc.rs` counting global allocator | `dsp-core/tests/measurement.rs`: **22,204 ns/call** (8 voices ×128, debug); `no_alloc.rs`: **6,678 ns/call**, **0 allocations** over 1000 calls |
| 6 | `wpack` CLI: `pack --out … [--dry-run]`, `verify --pak …`, `unpack --pak … --out …`; per-file CRC-32 + whole-package checksum; round-trip | CRC-32 IEEE 802.3 / RFC 1952; gzip RFC 1952 + RFC 1951 stored blocks; report style from `tools/rs/asset-audit` | `asset-pack/tests/roundtrip.rs`: library + CLI round-trip, dry-run no-write, corruption rejection | `measurement_gzip_crc_time` (64 KiB, 5 runs, debug): CRC **310,640 ns/op**, gzip container **364,960 ns/op** |
| 7 | `no_std` core with raw-pointer `wa_*` exports valid on wasm32 linear memory; no allocator, no wasm-bindgen | Standard C-ABI wasm pointer/length pattern; `#[unsafe(no_mangle)]` spelling from `engine/safety/src/lib.rs` | Native unit tests call exports directly (`wa_crc32`, `wa_gzip`, `wa_spatial_gains`); `dsp-core/tests/measurement.rs` | Native debug proxy (4 KiB): `wa_gzip` **18,545 ns/call**, `wa_crc32` **18,931 ns/call** |
| 8 | `cdylib` with `#[unsafe(no_mangle)] pub extern "C"`, opaque handle, `catch_unwind` → status codes, C types only | Mirrors `engine/safety/src/lib.rs` (ABI version, status codes, catch_unwind) + hand-written header `include/whale_audio_ffi.h` | `audio-ffi/tests/ffi_roundtrip.rs` declares the extern block like C and drives create→configure→process→destroy + error paths | Same `process` path timed in `no_alloc.rs`: 6,678 ns/call, 0 allocations |

Measurements are wall-clock averages in the **debug** profile on this machine;
they vary between runs. Timings are indicative, not a benchmark claim.

## Item 5 — realtime mixer details

* `process(&mut [f32], &mut [f32]) -> usize` writes only caller buffers and the
  fixed `[Voice; 16]` array. No `Vec`, `Box`, `String`, formatting, lazy static
  or lock appears anywhere on the call path.
* Source buffers are **borrowed** (`set_source`), never copied. Non-finite
  gains/positions/samples are folded to 0; each output sample is finite-checked.
* Allocation proof: `audio-ffi/tests/no_alloc.rs` wraps `System` in a
  `GlobalAlloc` counter, warms up once, then counts `alloc`/`realloc`/
  `alloc_zeroed` across 1000 FFI `process` calls → delta 0. It is the only test
  in that binary so the global flag cannot be disturbed.

## Item 6 — WPAK format

Little-endian, no existing whale asset format is modified:

```
"WPAK" | version u32 | file_count u32
repeat file_count:
  name_len u16 | name bytes | raw_len u32 | raw_crc32 u32
  gzip_len u32 | payload_offset u32        # offset within payload region
payload bytes (concatenated gzip members)
package_crc32 u32                           # CRC over everything above
```

`gzip` here is a **valid** gzip member using DEFLATE *stored* blocks
(`BTYPE=00`): byte-exact round-trip, ratio 1:1 by design. `flate2`/`miniz_oxide`
are not in the offline cache, so this keeps the dependency set at zero; a real
compressor can be swapped behind the same two functions later.

Dry-run performs all reads, CRC, gzip and report generation, then prints
`[dry-run] … no file written` — the integration test asserts the output path
does not exist.

## Item 7 — wasm notes

`whale-dsp-core` is `#![no_std]` with zero dependencies and no allocator. Its
exports (`wa_version`, `wa_crc32`, `wa_gzip_bound`, `wa_gzip`,
`wa_spatial_gains`) take raw pointers/lengths, i.e. wasm32 linear-memory
offsets, so no bindgen glue is needed.

The `wasm32-unknown-unknown` target is **not installed** on this machine, so
the crate was made wasm-compatible by construction and tested natively instead.
When the target is available:

```powershell
rustup target add wasm32-unknown-unknown
cargo wasm-check   # alias -> cargo check  --target wasm32-unknown-unknown -p whale-dsp-core
cargo wasm-build   # alias -> cargo build  --target wasm32-unknown-unknown --release -p whale-dsp-core
```

(aliases live in `.cargo/config.toml`).

## Item 8 — FFI / ABI

* ABI uses **C types only**: `uint32_t`, `int32_t`, `float` (IEEE-754 binary32),
  opaque `struct WhaleAudioMixer*`, and default platform C calling convention.
  No Rust/C++ types, no unwinding across the boundary (panics → `STATUS_PANIC`).
* Header: `include/whale_audio_ffi.h` (hand-written, `extern "C"` guarded).
* `process` clamps `frames` to 128; the caller must provide that many writable
  `float`s per channel. `set_source` borrows the caller's buffer for the
  lifetime of the active voice. Create/destroy are the only allocating calls.
* Status codes: `0` OK, `-1` null pointer, `-2` out-of-range voice, `-3` panic.
