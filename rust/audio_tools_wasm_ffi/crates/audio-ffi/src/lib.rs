//! C ABI for the realtime engine — item 8.
//!
//! Spec: `cdylib` with `#[unsafe(no_mangle)] pub extern "C"` functions. Every
//! scalar crosses the boundary as a C type (`uint32_t`, `int32_t`, `float`,
//! opaque struct pointer); no C++ type, enum layout or Rust type is exposed.
//! All panics are caught and mapped to a status code, so nothing unwinds into
//! C++. The realtime `process` entry point performs zero allocations — the
//! mixer is created/destroyed explicitly outside the audio callback.
//!
//! Provenance: this mirrors `engine/safety/src/lib.rs` in the same repository
//! (ABI version constant, status codes, `catch_unwind` + `AssertUnwindSafe`),
//! with the hand-written counterpart of its cbindgen header at
//! `../../include/whale_audio_ffi.h`.
//!
//! Test: `tests/ffi_roundtrip.rs` declares the extern block exactly as C would
//! and drives create -> configure -> process -> destroy plus error paths;
//! `tests/no_alloc.rs` installs a counting global allocator and asserts the
//! `process` path performs zero allocations.
//!
//! Measurement: see README.md; `process` work is bounded by 16 voices x 128
//! frames and has no heap interaction.

use std::panic::{AssertUnwindSafe, catch_unwind};

use whale_dsp_core::mixer::{MAX_BLOCK_FRAMES, MAX_VOICES, Mixer};

/// Bump whenever a signature, status code or struct layout changes.
pub const WHALE_AUDIO_ABI_VERSION: u32 = 1;

pub const STATUS_OK: i32 = 0;
pub const STATUS_NULL_POINTER: i32 = -1;
pub const STATUS_OUT_OF_RANGE: i32 = -2;
pub const STATUS_PANIC: i32 = -3;

/// Opaque handle. C sees only `typedef struct WhaleAudioMixer WhaleAudioMixer;`.
pub struct WhaleAudioMixer {
    inner: Mixer,
}

fn guard<F: FnOnce() -> i32>(f: F) -> i32 {
    match catch_unwind(AssertUnwindSafe(f)) {
        Ok(code) => code,
        Err(_) => STATUS_PANIC,
    }
}

/// ABI version compiled into this library.
#[unsafe(no_mangle)]
pub extern "C" fn whale_audio_abi_version() -> u32 {
    WHALE_AUDIO_ABI_VERSION
}

/// `sizeof(Mixer)` on the Rust side, for C-side static assertions.
#[unsafe(no_mangle)]
pub extern "C" fn whale_audio_mixer_size() -> u32 {
    core::mem::size_of::<Mixer>() as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn whale_audio_max_voices() -> u32 {
    MAX_VOICES as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn whale_audio_max_block_frames() -> u32 {
    MAX_BLOCK_FRAMES as u32
}

/// Allocate a mixer. Caller must eventually call `whale_audio_mixer_destroy`.
#[unsafe(no_mangle)]
pub extern "C" fn whale_audio_mixer_create() -> *mut WhaleAudioMixer {
    match catch_unwind(|| Box::into_raw(Box::new(WhaleAudioMixer { inner: Mixer::new() }))) {
        Ok(p) => p,
        Err(_) => core::ptr::null_mut(),
    }
}

/// Destroy a mixer created by `whale_audio_mixer_create`. Null is a no-op.
///
/// # Safety
/// `m` must be null or a pointer returned by `whale_audio_mixer_create` that
/// has not already been destroyed.
#[unsafe(no_mangle)]
pub extern "C" fn whale_audio_mixer_destroy(m: *mut WhaleAudioMixer) {
    if m.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| unsafe {
        drop(Box::from_raw(m));
    }));
}

/// Set the listener position (world xyz). Non-finite values become 0.
///
/// # Safety
/// `m` must be null or a live mixer handle.
#[unsafe(no_mangle)]
pub extern "C" fn whale_audio_mixer_set_listener(m: *mut WhaleAudioMixer, x: f32, y: f32, z: f32) -> i32 {
    if m.is_null() {
        return STATUS_NULL_POINTER;
    }
    guard(|| {
        unsafe { &mut *m }.inner.set_listener(x, y, z);
        STATUS_OK
    })
}

/// Set a voice position (world xyz). Out-of-range voice -> STATUS_OUT_OF_RANGE.
///
/// # Safety
/// `m` must be null or a live mixer handle.
#[unsafe(no_mangle)]
pub extern "C" fn whale_audio_mixer_set_position(
    m: *mut WhaleAudioMixer,
    voice: u32,
    x: f32,
    y: f32,
    z: f32,
) -> i32 {
    if m.is_null() {
        return STATUS_NULL_POINTER;
    }
    guard(|| {
        match unsafe { &mut *m }.inner.set_position(voice as usize, x, y, z) {
            Ok(()) => STATUS_OK,
            Err(_) => STATUS_OUT_OF_RANGE,
        }
    })
}

/// Set a voice linear gain, clamped to [0, 4]; non-finite becomes 0.
///
/// # Safety
/// `m` must be null or a live mixer handle.
#[unsafe(no_mangle)]
pub extern "C" fn whale_audio_mixer_set_gain(m: *mut WhaleAudioMixer, voice: u32, gain: f32) -> i32 {
    if m.is_null() {
        return STATUS_NULL_POINTER;
    }
    guard(|| {
        match unsafe { &mut *m }.inner.set_gain(voice as usize, gain) {
            Ok(()) => STATUS_OK,
            Err(_) => STATUS_OUT_OF_RANGE,
        }
    })
}

/// Borrow `frames` f32 samples as a voice's source (no copy is made).
/// `looping` is a C-style 0/1 int. The buffer must outlive the active voice.
///
/// # Safety
/// `m` must be null or a live mixer handle; `src` must be readable for
/// `frames` f32s (or null when `frames == 0`).
#[unsafe(no_mangle)]
pub extern "C" fn whale_audio_mixer_set_source(
    m: *mut WhaleAudioMixer,
    voice: u32,
    src: *const f32,
    frames: u32,
    looping: i32,
) -> i32 {
    if m.is_null() || (src.is_null() && frames != 0) {
        return STATUS_NULL_POINTER;
    }
    guard(|| {
        // SAFETY: checked above; frames is bounded by the caller's buffer.
        let samples: &[f32] = if frames == 0 {
            &[]
        } else {
            unsafe { core::slice::from_raw_parts(src, frames as usize) }
        };
        match unsafe { &mut *m }.inner.set_source(voice as usize, samples, looping != 0) {
            Ok(()) => STATUS_OK,
            Err(_) => STATUS_OUT_OF_RANGE,
        }
    })
}

/// Activate (1) or deactivate (0) a voice.
///
/// # Safety
/// `m` must be null or a live mixer handle.
#[unsafe(no_mangle)]
pub extern "C" fn whale_audio_mixer_set_active(m: *mut WhaleAudioMixer, voice: u32, active: i32) -> i32 {
    if m.is_null() {
        return STATUS_NULL_POINTER;
    }
    guard(|| {
        match unsafe { &mut *m }.inner.set_active(voice as usize, active != 0) {
            Ok(()) => STATUS_OK,
            Err(_) => STATUS_OUT_OF_RANGE,
        }
    })
}

/// Realtime process: mix into caller-owned `left`/`right` f32 arrays.
/// `frames` is clamped to MAX_BLOCK_FRAMES (128). Zero allocation, zero unwind.
///
/// # Safety
/// `m` must be a live mixer handle; `left`/`right` must each be writable for
/// at least `min(frames, 128)` f32s, or null when that count is 0.
#[unsafe(no_mangle)]
pub extern "C" fn whale_audio_mixer_process(
    m: *mut WhaleAudioMixer,
    left: *mut f32,
    right: *mut f32,
    frames: u32,
) -> i32 {
    if m.is_null() || left.is_null() || right.is_null() {
        return STATUS_NULL_POINTER;
    }
    guard(|| {
        let n = (frames as usize).min(MAX_BLOCK_FRAMES);
        // SAFETY: non-null and caller guarantees n writable f32s in each buffer.
        unsafe {
            let l = core::slice::from_raw_parts_mut(left, n);
            let r = core::slice::from_raw_parts_mut(right, n);
            (&mut *m).inner.process(l, r);
        }
        STATUS_OK
    })
}

/// CRC-32 over `len` bytes; 0 for a null pointer with non-zero length.
///
/// # Safety
/// `bytes` must be readable for `len` bytes, or null when `len == 0`.
#[unsafe(no_mangle)]
pub extern "C" fn whale_audio_crc32(bytes: *const u8, len: u32) -> u32 {
    if bytes.is_null() && len != 0 {
        return 0;
    }
    if len == 0 {
        return whale_dsp_core::crc::crc32(&[]);
    }
    // SAFETY: checked above.
    let slice = unsafe { core::slice::from_raw_parts(bytes, len as usize) };
    whale_dsp_core::crc::crc32(slice)
}
