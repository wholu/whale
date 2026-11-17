//! Item 8 tests: call the exported C ABI exactly as a C++ caller would.
//!
//! Provenance: the extern block below mirrors `include/whale_audio_ffi.h`
//! one-for-one; `cargo test` links the crate's rlib so the `no_mangle` symbols
//! resolve without building a separate C++ binary.

use core::ffi::c_void;

// Force the rlib to be linked: the extern declarations below resolve to its
// no_mangle symbols, but rustc would otherwise drop the unused dependency.
#[allow(unused_extern_crates)]
extern crate whale_audio_ffi;

unsafe extern "C" {
    fn whale_audio_abi_version() -> u32;
    fn whale_audio_mixer_size() -> u32;
    fn whale_audio_max_voices() -> u32;
    fn whale_audio_max_block_frames() -> u32;
    fn whale_audio_mixer_create() -> *mut c_void;
    fn whale_audio_mixer_destroy(m: *mut c_void);
    fn whale_audio_mixer_set_listener(m: *mut c_void, x: f32, y: f32, z: f32) -> i32;
    fn whale_audio_mixer_set_position(m: *mut c_void, v: u32, x: f32, y: f32, z: f32) -> i32;
    fn whale_audio_mixer_set_gain(m: *mut c_void, v: u32, gain: f32) -> i32;
    fn whale_audio_mixer_set_source(m: *mut c_void, v: u32, src: *const f32, frames: u32, looping: i32) -> i32;
    fn whale_audio_mixer_set_active(m: *mut c_void, v: u32, active: i32) -> i32;
    fn whale_audio_mixer_process(m: *mut c_void, left: *mut f32, right: *mut f32, frames: u32) -> i32;
    fn whale_audio_crc32(bytes: *const u8, len: u32) -> u32;
}

const OK: i32 = 0;
const NULL: i32 = -1;
const RANGE: i32 = -2;

#[test]
fn abi_constants_match_header() {
    assert_eq!(unsafe { whale_audio_abi_version() }, 1);
    assert_eq!(unsafe { whale_audio_max_voices() }, 16);
    assert_eq!(unsafe { whale_audio_max_block_frames() }, 128);
    assert!(unsafe { whale_audio_mixer_size() } > 0);
}

#[test]
fn ffi_roundtrip_create_configure_process_destroy() {
    let m = unsafe { whale_audio_mixer_create() };
    assert!(!m.is_null());

    let source = [1.0f32, -1.0, 0.5, -0.5];
    unsafe {
        assert_eq!(whale_audio_mixer_set_listener(m, 0.0, 0.0, 0.0), OK);
        assert_eq!(whale_audio_mixer_set_position(m, 0, 0.0, 0.0, 0.0), OK);
        assert_eq!(whale_audio_mixer_set_source(m, 0, source.as_ptr(), 4, 1), OK);
        assert_eq!(whale_audio_mixer_set_gain(m, 0, 1.0), OK);
        assert_eq!(whale_audio_mixer_set_active(m, 0, 1), OK);
    }

    let mut left = [0.0f32; 4];
    let mut right = [0.0f32; 4];
    assert_eq!(unsafe { whale_audio_mixer_process(m, left.as_mut_ptr(), right.as_mut_ptr(), 4) }, OK);
    assert!(left.iter().chain(right.iter()).all(|v| v.is_finite()));
    let expected = core::f32::consts::FRAC_1_SQRT_2;
    assert!((left[0] - expected).abs() < 1e-6, "left[0]={}", left[0]);
    assert!((right[0] - expected).abs() < 1e-6, "right[0]={}", right[0]);
    assert!((left[1] + expected).abs() < 1e-6);

    unsafe { whale_audio_mixer_destroy(m) };
}

#[test]
fn ffi_error_paths_and_crc() {
    let m = unsafe { whale_audio_mixer_create() };
    assert!(!m.is_null());
    assert_eq!(unsafe { whale_audio_mixer_set_gain(m, 99, 1.0) }, RANGE);
    assert_eq!(unsafe { whale_audio_mixer_set_gain(m, 0, f32::NAN) }, OK);

    // frames=999 is clamped to 128, so buffers must hold 128 f32s each.
    let mut left = [0.0f32; 128];
    let mut right = [0.0f32; 128];
    assert_eq!(
        unsafe { whale_audio_mixer_process(core::ptr::null_mut(), left.as_mut_ptr(), right.as_mut_ptr(), 8) },
        NULL
    );
    assert_eq!(unsafe { whale_audio_mixer_process(m, left.as_mut_ptr(), right.as_mut_ptr(), 999) }, OK);
    assert!(left.iter().all(|v| v.is_finite()));
    unsafe { whale_audio_mixer_destroy(m) };

    assert_eq!(unsafe { whale_audio_crc32(b"123456789".as_ptr(), 9) }, 0xCBF4_3926);
    assert_eq!(unsafe { whale_audio_crc32(core::ptr::null(), 4) }, 0);
}
