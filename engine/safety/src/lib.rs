//  The Rust safety leaf: a staticlib exposing the auditor's parsers behind a
//  versioned C ABI.
//
//  Two rules hold every line here:
//    * nothing crosses the boundary except plain data the caller owns;
//    * a panic never crosses the boundary (it becomes a status code).
//
//  This crate is opt-in (WHALE_BUILD_RUST_SAFETY). It depends on the same parser
//  modules as the standalone auditor, never on engine headers.

use std::panic::{AssertUnwindSafe, catch_unwind};
use std::slice;

use whale_asset_audit::audit::{self, AuditReport, FormatKind, Status};

/// ABI version. Bumped whenever the struct layout or the function set changes.
pub const WHALE_SAFETY_ABI_VERSION: u32 = 1;

/// The C-visible report. Every field is plain data, so the C++ side owns the
/// memory and the Rust side writes into it exactly once.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct WhaleSafetyReport {
    pub version: u32,
    pub size: u32,
    pub status: i32,
    pub strict: i32,
    pub format: u32,
    pub size_bytes: u64,
    pub fingerprint: u64,
    pub files: u32,
    pub ok: u32,
    pub invalid: u32,
    pub io_errors: u32,
    pub warnings: u32,
}

impl WhaleSafetyReport {
    fn new() -> Self {
        Self {
            version: WHALE_SAFETY_ABI_VERSION,
            size: core::mem::size_of::<Self>() as u32,
            status: 3, // panicked until proven otherwise
            strict: 0,
            format: 0,
            size_bytes: 0,
            fingerprint: 0,
            files: 0,
            ok: 0,
            invalid: 0,
            io_errors: 0,
            warnings: 0,
        }
    }
}

fn status_code(status: Status) -> i32 {
    match status {
        Status::Ok => 0,
        Status::Invalid => 1,
        Status::IoError => 2,
    }
}

fn fill(report: &mut WhaleSafetyReport, value: &AuditReport) {
    let summary = value.summary();
    report.strict = if value.strict { 1 } else { 0 };
    report.files = summary.files as u32;
    report.ok = summary.ok as u32;
    report.invalid = summary.invalid as u32;
    report.io_errors = summary.io_errors as u32;
    report.warnings = summary.warnings as u32;
}

fn audit(bytes: &[u8], format: u32, strict: bool) -> AuditReport {
    let kind = match format {
        0 => FormatKind::Mesh,
        1 => FormatKind::Texture,
        2 => FormatKind::Manifest,
        3 => FormatKind::Patch,
        4 => FormatKind::Pak,
        _ => FormatKind::Unknown,
    };
    // The label is only used in diagnostics; the bytes carry the container.
    let name = "buffer";
    AuditReport {
        strict,
        files: vec![audit::audit_bytes(name, kind, bytes, strict)],
    }
}

/// A small link-time probe used by the C++ smoke test.
#[unsafe(no_mangle)]
pub extern "C" fn whale_safety_hello() -> u32 {
    catch_unwind(|| 0x454c_4e52).unwrap_or(0)
}

/// ABI version this library was built from.
#[unsafe(no_mangle)]
pub extern "C" fn whale_safety_abi_version() -> u32 {
    catch_unwind(|| WHALE_SAFETY_ABI_VERSION).unwrap_or(0)
}

/// `sizeof(WhaleSafetyReport)` on the Rust side.
#[unsafe(no_mangle)]
pub extern "C" fn whale_safety_report_size() -> u32 {
    catch_unwind(|| core::mem::size_of::<WhaleSafetyReport>() as u32).unwrap_or(0)
}

fn audit_bytes_impl(
    bytes: *const u8,
    len: usize,
    format: u32,
    strict: i32,
    out: *mut WhaleSafetyReport,
) -> i32 {
    if out.is_null() || (out as usize) % core::mem::align_of::<WhaleSafetyReport>() != 0 {
        return -1; // caller error: no place to write
    }
    // SAFETY: the caller contract provides a writable, properly aligned report;
    // null and alignment are checked above.
    unsafe { out.write(WhaleSafetyReport::new()) };
    if len > isize::MAX as usize {
        // SAFETY: `out` was validated and initialized above.
        unsafe { (*out).status = -2 };
        return -2;
    }
    if bytes.is_null() && len != 0 {
        // SAFETY: `out` was validated and initialized above.
        unsafe { (*out).status = -2 };
        return -2;
    }
    // SAFETY: the caller contract provides `len` readable bytes at `bytes`;
    // non-empty null input is rejected and u8 has alignment 1.
    let slice = if len == 0 {
        &[][..]
    } else {
        unsafe { slice::from_raw_parts(bytes, len) }
    };
    let strict = strict != 0;
    let value = audit(slice, format, strict);
    let mut report = WhaleSafetyReport::new();
    fill(&mut report, &value);
    let status = value
        .files
        .first()
        .map(|file| status_code(file.status))
        .unwrap_or(0);
    if let Some(file) = value.files.first() {
        report.format = format;
        report.size_bytes = file.size;
        report.fingerprint = file.fingerprint;
    }
    report.status = status;
    // SAFETY: `out` was validated and the caller guarantees writable storage.
    unsafe { out.write(report) };
    status
}

/// Audits a caller-owned buffer into a caller-owned report.
///
/// # Safety
/// A non-null `bytes` with nonzero `len` must point to `len` readable bytes.
/// Null input with nonzero length, null output, and misaligned output pointers
/// are rejected.
/// A non-null, aligned `out` must point to writable storage for one report and
/// must not overlap the input byte range.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn whale_safety_audit_bytes(
    bytes: *const u8,
    len: usize,
    format: u32,
    strict: i32,
    out: *mut WhaleSafetyReport,
) -> i32 {
    if out.is_null() || (out as usize) % core::mem::align_of::<WhaleSafetyReport>() != 0 {
        return -1;
    }
    match catch_unwind(AssertUnwindSafe(|| {
        audit_bytes_impl(bytes, len, format, strict, out)
    })) {
        Ok(status) => status,
        Err(_) => {
            let mut report = WhaleSafetyReport::new();
            report.status = 3;
            // SAFETY: the pointer was checked for null and alignment above; the
            // caller contract guarantees it is writable for one report.
            unsafe { out.write(report) };
            3
        }
    }
}
#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn report_layout_is_plain_and_stable() {
        // The C++ side mirrors this struct; the layout test compares sizes.
        assert_eq!(WHALE_SAFETY_ABI_VERSION, 1);
        assert_eq!(
            core::mem::size_of::<WhaleSafetyReport>() as u32,
            whale_safety_report_size()
        );
        assert_eq!(core::mem::align_of::<WhaleSafetyReport>(), 8);
        assert_eq!(core::mem::size_of::<WhaleSafetyReport>(), 64);
    }

    #[test]
    fn an_entry_point_is_callable_and_reports_its_version() {
        assert_eq!(whale_safety_hello(), 0x454c_4e52);
        assert_eq!(whale_safety_abi_version(), WHALE_SAFETY_ABI_VERSION);
        assert_eq!(
            whale_safety_report_size(),
            core::mem::size_of::<WhaleSafetyReport>() as u32
        );
    }

    #[test]
    fn an_unknown_format_never_panics() {
        let mut report = WhaleSafetyReport::new();
        let bytes = [0u8; 32];
        // Format 9 is not a known container: the auditor answers "unknown",
        // which maps to a status, never a crash.
        // SAFETY: the input array and report are valid, aligned, caller-owned,
        // and non-overlapping for the duration of the call.
        let status =
            unsafe { whale_safety_audit_bytes(bytes.as_ptr(), bytes.len(), 9, 0, &mut report) };
        assert!(status == 0 || status == 1);
        assert_eq!(report.version, WHALE_SAFETY_ABI_VERSION);
        assert_eq!(
            report.size,
            core::mem::size_of::<WhaleSafetyReport>() as u32
        );
    }

    #[test]
    fn invalid_ffi_pointers_and_lengths_are_rejected() {
        let bytes = [0u8; 1];
        let mut report = WhaleSafetyReport::new();
        // SAFETY: the input is valid; the null output is intentionally rejected
        // before any dereference.
        let null_report = unsafe {
            whale_safety_audit_bytes(bytes.as_ptr(), bytes.len(), 9, 0, core::ptr::null_mut())
        };
        assert_eq!(null_report, -1);

        let misaligned_report = core::ptr::NonNull::<WhaleSafetyReport>::dangling()
            .as_ptr()
            .cast::<u8>()
            .wrapping_add(1)
            .cast::<WhaleSafetyReport>();
        // SAFETY: this deliberately misaligned dangling pointer is rejected
        // before dereference; the input buffer is valid.
        let misaligned = unsafe {
            whale_safety_audit_bytes(bytes.as_ptr(), bytes.len(), 9, 0, misaligned_report)
        };
        assert_eq!(misaligned, -1);

        // SAFETY: null input with nonzero length is explicitly rejected; the
        // output report is valid and does not overlap input.
        let null_input =
            unsafe { whale_safety_audit_bytes(core::ptr::null(), 1, 9, 0, &mut report) };
        assert_eq!(null_input, -2);
        assert_eq!(report.status, -2);

        if let Some(oversized_len) = (isize::MAX as usize).checked_add(1) {
            // SAFETY: lengths above isize::MAX are rejected before bytes is
            // dereferenced; the output report is valid.
            let oversized = unsafe {
                whale_safety_audit_bytes(core::ptr::null(), oversized_len, 9, 0, &mut report)
            };
            assert_eq!(oversized, -2);
            assert_eq!(report.status, -2);
        }
    }
}
