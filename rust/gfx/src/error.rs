//! Error type shared by the selection logic and the backend traits.
//!
//! Every error is plain data so callers can compare it in tests without a GPU.

use core::fmt;

use crate::{Backend, TextureFormat, TextureUsage};

/// Why a graphics request could not be satisfied.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum GfxError {
    /// No enumerated adapter passed the [`crate::AdapterPolicy`] filters.
    NoSuitableAdapter,
    /// No surface format was both advertised and usable as a render attachment.
    NoSupportedSurfaceFormat,
    /// No present mode was advertised by the surface.
    NoSupportedPresentMode,
    /// No alpha mode was advertised by the surface.
    NoSupportedAlphaMode,
    /// The capability matrix forbids this format/usage pair.
    UnsupportedFormatUsage {
        /// The format that was rejected.
        format: TextureFormat,
        /// The usage that was requested.
        usage: TextureUsage,
    },
    /// The requested extent is outside the surface capability bounds.
    InvalidExtent {
        /// Requested width in pixels.
        width: u32,
        /// Requested height in pixels.
        height: u32,
    },
    /// The chosen backend is disabled in this build.
    BackendUnavailable(Backend),
    /// The surface is no longer usable (resize/present failed at the backend).
    SurfaceLost,
}

impl fmt::Display for GfxError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::NoSuitableAdapter => f.write_str("no adapter satisfies the policy"),
            Self::NoSupportedSurfaceFormat => f.write_str("no supported renderable surface format"),
            Self::NoSupportedPresentMode => f.write_str("no supported present mode"),
            Self::NoSupportedAlphaMode => f.write_str("no supported alpha mode"),
            Self::UnsupportedFormatUsage { format, usage } => {
                write!(f, "format {format:?} does not support {usage:?}")
            }
            Self::InvalidExtent { width, height } => {
                write!(f, "invalid surface extent {width}x{height}")
            }
            Self::BackendUnavailable(backend) => write!(f, "backend {backend:?} is unavailable"),
            Self::SurfaceLost => f.write_str("surface was lost"),
        }
    }
}

impl std::error::Error for GfxError {}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn errors_are_comparable_plain_data() {
        assert_eq!(GfxError::NoSuitableAdapter, GfxError::NoSuitableAdapter);
        assert_ne!(GfxError::SurfaceLost, GfxError::NoSuitableAdapter);
        let e = GfxError::InvalidExtent {
            width: 0,
            height: 4,
        };
        assert!(e.to_string().contains("0x4"));
    }
}
