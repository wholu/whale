//! Structured diagnostics shared by every parser.
//!
//! Parsers never panic on untrusted bytes. Structural failures return a
//! `ParseError`; the top-level audit converts it into an `error` diagnostic and
//! keeps any warnings collected before the failure.

use std::fmt;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Severity {
    Error,
    Warning,
    /// Context that is useful but cannot be checked in isolation (for example
    /// a patch manifest's parent-chain link). `--strict` does not promote it.
    Info,
}

impl Severity {
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Error => "error",
            Self::Warning => "warning",
            Self::Info => "info",
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Diagnostic {
    pub severity: Severity,
    pub code: &'static str,
    pub message: String,
}

impl Diagnostic {
    pub fn new(severity: Severity, code: &'static str, message: impl Into<String>) -> Self {
        Self {
            severity,
            code,
            message: message.into(),
        }
    }

    pub fn error(code: &'static str, message: impl Into<String>) -> Self {
        Self::new(Severity::Error, code, message)
    }

    pub fn warning(code: &'static str, message: impl Into<String>) -> Self {
        Self::new(Severity::Warning, code, message)
    }

    pub fn info(code: &'static str, message: impl Into<String>) -> Self {
        Self::new(Severity::Info, code, message)
    }
}

impl fmt::Display for Diagnostic {
    fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(
            formatter,
            "{} [{}]: {}",
            self.severity.as_str(),
            self.code,
            self.message
        )
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ParseError {
    pub code: &'static str,
    pub message: String,
}

impl ParseError {
    pub fn new(code: &'static str, message: impl Into<String>) -> Self {
        Self {
            code,
            message: message.into(),
        }
    }
}

impl fmt::Display for ParseError {
    fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(formatter, "{}: {}", self.code, self.message)
    }
}

impl std::error::Error for ParseError {}

pub type ParseResult<T> = Result<T, ParseError>;

/// A completed parse attempt: a summary when valid, plus every diagnostic.
#[derive(Debug, Clone)]
pub struct Parsed<T> {
    pub summary: Option<T>,
    pub diagnostics: Vec<Diagnostic>,
}

impl<T> Parsed<T> {
    pub fn valid(summary: T, diagnostics: Vec<Diagnostic>) -> Self {
        Self {
            summary: Some(summary),
            diagnostics,
        }
    }

    pub fn invalid(diagnostics: Vec<Diagnostic>) -> Self {
        Self {
            summary: None,
            diagnostics,
        }
    }

    pub fn has_errors(&self) -> bool {
        self.diagnostics
            .iter()
            .any(|diagnostic| diagnostic.severity == Severity::Error)
    }

    pub fn has_warnings(&self) -> bool {
        self.diagnostics
            .iter()
            .any(|diagnostic| diagnostic.severity == Severity::Warning)
    }
}

/// Warning sink used by the fallible inner parsers.
#[derive(Debug, Default)]
pub struct Ctx {
    pub diagnostics: Vec<Diagnostic>,
}

impl Ctx {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn warn(&mut self, code: &'static str, message: impl Into<String>) {
        self.diagnostics.push(Diagnostic::warning(code, message));
    }

    pub fn info(&mut self, code: &'static str, message: impl Into<String>) {
        self.diagnostics.push(Diagnostic::info(code, message));
    }

    pub fn finish<T>(mut self, result: ParseResult<T>) -> Parsed<T> {
        match result {
            Ok(summary) => Parsed::valid(summary, self.diagnostics),
            Err(error) => {
                self.diagnostics
                    .push(Diagnostic::error(error.code, error.message));
                Parsed::invalid(self.diagnostics)
            }
        }
    }
}

pub fn error<T>(code: &'static str, message: impl Into<String>) -> ParseResult<T> {
    Err(ParseError::new(code, message))
}
