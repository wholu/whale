//! Memory-safe auditor for whale cooked asset containers.
//!
//! The crate is deliberately standalone: no engine headers, no C++ ABI, no
//! renderer. It parses the same bytes the runtime parses and reports structural
//! and integrity problems without ever trusting a length, count, offset, or
//! path from the input.
//!
//! The parsers are pure functions over `&[u8]`, which makes them suitable for
//! fuzzing in-process and later behind a C ABI safety leaf.

#![forbid(unsafe_code)]

pub mod audit;
pub mod common;
pub mod diag;
pub mod hash;
pub mod manifest;
pub mod mesh;
pub mod pak;
pub mod patch;
pub mod reader;
pub mod texture;

pub use audit::{
    AuditReport, AuditSummary, Details, FileReport, FormatKind, Status, audit_bytes,
    audit_bytes_with_layers, audit_path, audit_path_with_layers, render_json, render_text,
};
pub use diag::{Diagnostic, Parsed, Severity};
pub use hash::Hash128;
pub use pak::PakLayer;
