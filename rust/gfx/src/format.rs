//! Surface/attachment formats and deterministic format preferences.
//!
//! Variant names intentionally mirror the public `wgpu::TextureFormat` names so
//! the scaffold translator is a one-to-one mapping, but this module has no
//! dependency on wgpu and needs no GPU to run.

/// The small, closed format set whale's planner reasons about.
///
/// Derived `Ord` follows declaration order and is used only as a last-resort
/// deterministic tie-break; preference lists drive real choices.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum TextureFormat {
    /// 8-bit linear RGBA, 4 bytes per pixel.
    Rgba8Unorm,
    /// 8-bit linear BGRA, 4 bytes per pixel.
    Bgra8Unorm,
    /// 8-bit sRGB RGBA, 4 bytes per pixel.
    Rgba8UnormSrgb,
    /// 8-bit sRGB BGRA, 4 bytes per pixel.
    Bgra8UnormSrgb,
    /// 10-bit HDR + 2-bit alpha, packed into 4 bytes.
    Rgb10a2Unorm,
    /// 16-bit-per-channel RGBA float, 8 bytes per pixel.
    Rgba16Float,
    /// 32-bit depth.
    Depth32Float,
    /// Packed 24-bit depth + 8-bit stencil.
    Depth24PlusStencil8,
}

impl TextureFormat {
    /// All formats in declaration order (used by exhaustive tests).
    pub const ALL: [Self; 8] = [
        Self::Rgba8Unorm,
        Self::Bgra8Unorm,
        Self::Rgba8UnormSrgb,
        Self::Bgra8UnormSrgb,
        Self::Rgb10a2Unorm,
        Self::Rgba16Float,
        Self::Depth32Float,
        Self::Depth24PlusStencil8,
    ];

    /// Bytes per pixel for this format.
    pub const fn bytes_per_pixel(self) -> u8 {
        match self {
            Self::Rgba8Unorm
            | Self::Bgra8Unorm
            | Self::Rgba8UnormSrgb
            | Self::Bgra8UnormSrgb
            | Self::Rgb10a2Unorm
            | Self::Depth32Float
            | Self::Depth24PlusStencil8 => 4,
            Self::Rgba16Float => 8,
        }
    }

    /// Whether the format applies the sRGB transfer function.
    pub const fn is_srgb(self) -> bool {
        matches!(self, Self::Rgba8UnormSrgb | Self::Bgra8UnormSrgb)
    }

    /// Whether the format is treated as high dynamic range by the planner.
    pub const fn is_hdr(self) -> bool {
        matches!(self, Self::Rgb10a2Unorm | Self::Rgba16Float)
    }

    /// Whether this is a depth/stencil format (never a swapchain format).
    pub const fn is_depth(self) -> bool {
        matches!(self, Self::Depth32Float | Self::Depth24PlusStencil8)
    }

    /// The sRGB sibling of a linear 8-bit format, if one exists.
    pub const fn srgb_counterpart(self) -> Option<Self> {
        match self {
            Self::Rgba8Unorm => Some(Self::Rgba8UnormSrgb),
            Self::Bgra8Unorm => Some(Self::Bgra8UnormSrgb),
            _ => None,
        }
    }

    /// The linear sibling of an sRGB 8-bit format, if one exists.
    pub const fn linear_counterpart(self) -> Option<Self> {
        match self {
            Self::Rgba8UnormSrgb => Some(Self::Rgba8Unorm),
            Self::Bgra8UnormSrgb => Some(Self::Bgra8Unorm),
            _ => None,
        }
    }
}

/// Which family of swapchain formats to prefer.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FormatPreference {
    /// Correct color first: sRGB 8-bit, then linear 8-bit, then HDR.
    SdrSrgbFirst,
    /// Raw shader values first: linear 8-bit, then sRGB 8-bit, then HDR.
    SdrLinearFirst,
    /// Wide gamut/HDR first, falling back to sRGB 8-bit.
    HdrFirst,
}

impl FormatPreference {
    /// Candidate formats in strict priority order. Depth formats are excluded:
    /// they are never valid swapchain formats.
    pub const fn sequence(self) -> &'static [TextureFormat] {
        match self {
            Self::SdrSrgbFirst => &[
                TextureFormat::Bgra8UnormSrgb,
                TextureFormat::Rgba8UnormSrgb,
                TextureFormat::Bgra8Unorm,
                TextureFormat::Rgba8Unorm,
                TextureFormat::Rgb10a2Unorm,
                TextureFormat::Rgba16Float,
            ],
            Self::SdrLinearFirst => &[
                TextureFormat::Bgra8Unorm,
                TextureFormat::Rgba8Unorm,
                TextureFormat::Bgra8UnormSrgb,
                TextureFormat::Rgba8UnormSrgb,
                TextureFormat::Rgb10a2Unorm,
                TextureFormat::Rgba16Float,
            ],
            Self::HdrFirst => &[
                TextureFormat::Rgba16Float,
                TextureFormat::Rgb10a2Unorm,
                TextureFormat::Bgra8UnormSrgb,
                TextureFormat::Rgba8UnormSrgb,
                TextureFormat::Bgra8Unorm,
                TextureFormat::Rgba8Unorm,
            ],
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn preference_sequences_are_deterministic_and_swapchain_safe() {
        for pref in [
            FormatPreference::SdrSrgbFirst,
            FormatPreference::SdrLinearFirst,
            FormatPreference::HdrFirst,
        ] {
            let seq = pref.sequence();
            assert_eq!(seq.len(), 6);
            assert!(seq.iter().all(|f| !f.is_depth()));
            let mut seen = [false; 8];
            for f in seq {
                let i = TextureFormat::ALL.iter().position(|x| x == f).unwrap();
                assert!(!seen[i], "duplicate format in {pref:?} sequence");
                seen[i] = true;
            }
        }
        assert!(FormatPreference::SdrSrgbFirst.sequence()[0].is_srgb());
        assert!(FormatPreference::HdrFirst.sequence()[0].is_hdr());
    }

    #[test]
    fn format_metadata_is_stable() {
        assert_eq!(TextureFormat::Rgba16Float.bytes_per_pixel(), 8);
        assert_eq!(TextureFormat::Bgra8UnormSrgb.bytes_per_pixel(), 4);
        assert_eq!(
            TextureFormat::Bgra8Unorm.srgb_counterpart(),
            Some(TextureFormat::Bgra8UnormSrgb)
        );
        assert_eq!(
            TextureFormat::Rgba8UnormSrgb.linear_counterpart(),
            Some(TextureFormat::Rgba8Unorm)
        );
        assert_eq!(TextureFormat::Depth32Float.srgb_counterpart(), None);
    }
}
