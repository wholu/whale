//! wasm32-safe C exports — item 7.
//!
//! Spec: flat raw-pointer functions over wasm linear memory. No allocator, no
//! `wasm-bindgen`, no std, no OS calls — only `core` and the fixed-size DSP
//! helpers. The same symbols also link natively, so item 7 is testable on the
//! host even though `wasm32-unknown-unknown` is not installed here.
//!
//! Provenance: `#[unsafe(no_mangle)] extern "C"` is the house style from
//! `engine/safety/src/lib.rs`; the linear-memory pointer/length convention is
//! the standard C-ABI wasm pattern (pointers are `i32` offsets in wasm32).
//!
//! Test: native unit tests below call the exports directly via FFI. Target
//! configuration and the optional `cargo wasm-check`/`wasm-build` aliases are
//! in `../../.cargo/config.toml` and `../../README.md`.
//!
//! Measurement: each export is a thin validation wrapper around O(n) CRC /
//! O(n) gzip-copy / O(1) pan maths; no allocation is possible on these paths.

use crate::{crc, gzip};

/// Negative ABI error codes returned by the `wa_*` functions.
pub mod status {
    pub const OK: i32 = 0;
    pub const NULL_POINTER: i32 = -8;
    pub const INVALID_LENGTH: i32 = -9;
    pub const OUTPUT_TOO_SMALL: i32 = -1;
    pub const BAD_HEADER: i32 = -2;
    pub const UNSUPPORTED_BLOCK: i32 = -3;
    pub const CORRUPT_BLOCK: i32 = -4;
    pub const BAD_CHECKSUM: i32 = -5;
}

#[inline]
fn gzip_status(e: gzip::GzipError) -> i32 {
    match e {
        gzip::GzipError::OutputTooSmall => status::OUTPUT_TOO_SMALL,
        gzip::GzipError::BadHeader => status::BAD_HEADER,
        gzip::GzipError::UnsupportedBlock => status::UNSUPPORTED_BLOCK,
        gzip::GzipError::CorruptBlock => status::CORRUPT_BLOCK,
        gzip::GzipError::BadChecksum => status::BAD_CHECKSUM,
    }
}

/// Validate a borrowed `(ptr, len)` pair against wasm32 linear-memory limits.
///
/// # Safety
/// `ptr` must point to `len` readable `T`s for the returned slice's lifetime.
unsafe fn borrow<'a, T>(ptr: *const T, len: u32) -> Option<&'a [T]> {
    if len == 0 {
        return Some(&[]);
    }
    let elem = core::mem::size_of::<T>().max(1) as u32;
    if ptr.is_null() || len > (isize::MAX as u32) / elem {
        return None;
    }
    Some(unsafe { core::slice::from_raw_parts(ptr, len as usize) })
}

/// Validate a writable `(ptr, len)` pair.
///
/// # Safety
/// `ptr` must point to `len` writable `T`s for the returned slice's lifetime.
unsafe fn borrow_mut<'a, T>(ptr: *mut T, len: u32) -> Option<&'a mut [T]> {
    if len == 0 {
        // Zero-length slices still require a non-null, aligned pointer.
        let dangling = core::ptr::NonNull::<T>::dangling().as_ptr();
        let p = if ptr.is_null() { dangling } else { ptr };
        return Some(unsafe { core::slice::from_raw_parts_mut(p, 0) });
    }
    let elem = core::mem::size_of::<T>().max(1) as u32;
    if ptr.is_null() || len > (isize::MAX as u32) / elem {
        return None;
    }
    Some(unsafe { core::slice::from_raw_parts_mut(ptr, len as usize) })
}

/// ABI version of the `wa_*` surface.
#[unsafe(no_mangle)]
pub extern "C" fn wa_version() -> u32 {
    crate::CORE_VERSION
}

/// CRC-32 over `len` bytes; returns 0 for a null/invalid empty input.
///
/// # Safety
/// `ptr` must be valid for `len` readable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wa_crc32(ptr: *const u8, len: u32) -> u32 {
    match unsafe { borrow(ptr, len) } {
        Some(bytes) => crc::crc32(bytes),
        None => 0,
    }
}

/// Destination capacity needed to gzip `len` bytes, or 0 on overflow.
#[unsafe(no_mangle)]
pub extern "C" fn wa_gzip_bound(len: u32) -> u32 {
    let n = len as usize;
    let blocks = n.div_ceil(gzip::MAX_STORED_BLOCK).max(1);
    gzip::GZIP_HEADER_LEN
        .checked_add(n)
        .and_then(|v| v.checked_add(blocks.checked_mul(gzip::STORED_BLOCK_OVERHEAD)?))
        .and_then(|v| v.checked_add(gzip::GZIP_TRAILER_LEN))
        .and_then(|v| u32::try_from(v).ok())
        .unwrap_or(0)
}

/// Gzip `src` into `dst`. Returns bytes written (>=0) or a negative status.
///
/// # Safety
/// Both pointers must be valid for their respective lengths; regions must not
/// overlap.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wa_gzip(src: *const u8, src_len: u32, dst: *mut u8, dst_len: u32) -> i32 {
    let input = match unsafe { borrow(src, src_len) } {
        Some(v) => v,
        None => return status::NULL_POINTER,
    };
    let output = match unsafe { borrow_mut(dst, dst_len) } {
        Some(v) => v,
        None => return status::NULL_POINTER,
    };
    match gzip::gzip_compress(input, output) {
        Ok(n) => n as i32,
        Err(e) => gzip_status(e),
    }
}

/// Compute `[left, right]` spatial gains into `out` (two f32s).
/// Returns 0 on success, negative status on invalid pointers.
///
/// # Safety
/// `listener`, `source` must point to 3 f32s each and `out` to 2 writable f32s.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wa_spatial_gains(
    listener: *const f32,
    source: *const f32,
    gain: f32,
    out: *mut f32,
) -> i32 {
    let l = match unsafe { borrow(listener, 3) } {
        Some(v) => v,
        None => return status::NULL_POINTER,
    };
    let s = match unsafe { borrow(source, 3) } {
        Some(v) => v,
        None => return status::NULL_POINTER,
    };
    let dst = match unsafe { borrow_mut(out, 2) } {
        Some(v) => v,
        None => return status::NULL_POINTER,
    };
    let [lx, ly, lz] = [l[0], l[1], l[2]];
    let [sx, sy, sz] = [s[0], s[1], s[2]];
    let gains = crate::spatial::spatial_gains([lx, ly, lz], [sx, sy, sz], gain);
    dst.copy_from_slice(&gains);
    status::OK
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{vec, vec::Vec};

    #[test]
    fn wa_crc32_matches_standard_vector() {
        let data = b"123456789";
        assert_eq!(unsafe { wa_crc32(data.as_ptr(), data.len() as u32) }, 0xCBF4_3926);
        assert_eq!(unsafe { wa_crc32(core::ptr::null(), 4) }, 0);
        assert_eq!(wa_version(), crate::CORE_VERSION);
    }

    #[test]
    fn wa_gzip_roundtrip_through_exports() {
        let payload: Vec<u8> = (0..4096u32).map(|i| (i % 97) as u8).collect();
        let bound = wa_gzip_bound(payload.len() as u32);
        assert!(bound > 0);
        let mut packed = vec![0u8; bound as usize];
        let n = unsafe { wa_gzip(payload.as_ptr(), payload.len() as u32, packed.as_mut_ptr(), bound) };
        assert!(n > 0, "gzip export failed with {n}");

        let mut unpacked = vec![0u8; payload.len()];
        let m = gzip::gzip_decompress(&packed[..n as usize], &mut unpacked).unwrap();
        assert_eq!(&unpacked[..m], payload.as_slice());

        let too_small = unsafe { wa_gzip(payload.as_ptr(), payload.len() as u32, packed.as_mut_ptr(), 4) };
        assert_eq!(too_small, status::OUTPUT_TOO_SMALL);
        assert_eq!(unsafe { wa_gzip(core::ptr::null(), 4, packed.as_mut_ptr(), bound) }, status::NULL_POINTER);
    }

    #[test]
    fn wa_spatial_gains_center_is_balanced() {
        let listener = [0.0f32; 3];
        let source = [0.0f32; 3];
        let mut out = [0.0f32; 2];
        assert_eq!(
            unsafe { wa_spatial_gains(listener.as_ptr(), source.as_ptr(), 1.0, out.as_mut_ptr()) },
            status::OK
        );
        assert!((out[0] - out[1]).abs() < 1e-6 && out[0] > 0.0);
        assert_eq!(
            unsafe { wa_spatial_gains(core::ptr::null(), source.as_ptr(), 1.0, out.as_mut_ptr()) },
            status::NULL_POINTER
        );
    }
}
