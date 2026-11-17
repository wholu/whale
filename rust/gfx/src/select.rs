//! Deterministic selection: adapter -> surface format -> present mode -> config.
//!
//! Every function in this module is pure: it takes plain-data capabilities and
//! returns a decision. Reordering the input slices never changes the answer,
//! because choices come from fixed preference sequences and scores end in a
//! unique stable id. No GPU (and no wgpu) is needed to exercise any of it.

use crate::{
    ALPHA_PREFERENCE, Adapter, AdapterPolicy, AdapterScore, AlphaMode, Backend, DeviceKind,
    FormatPreference, FormatUsageMatrix, GfxError, PresentMode, PresentPreference,
    SurfaceCapabilities, TextureFormat, TextureUsage,
};

/// Top-level policy bundle for [`resolve`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct SelectionPolicy {
    /// Adapter filters and priorities.
    pub adapter: AdapterPolicy,
    /// Swapchain format preference.
    pub format: FormatPreference,
    /// Present mode preference.
    pub present: PresentPreference,
}

impl Default for SelectionPolicy {
    fn default() -> Self {
        Self {
            adapter: AdapterPolicy::default(),
            format: FormatPreference::SdrSrgbFirst,
            present: PresentPreference::Balanced,
        }
    }
}

/// The complete, GPU-free decision a backend should implement.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RenderConfig {
    /// Id of the winning adapter.
    pub adapter_id: u64,
    /// Backend of the winning adapter.
    pub backend: Backend,
    /// Kind of the winning adapter.
    pub kind: DeviceKind,
    /// Chosen swapchain format.
    pub format: TextureFormat,
    /// Chosen present mode.
    pub present_mode: PresentMode,
    /// Chosen alpha compositing mode.
    pub alpha_mode: AlphaMode,
    /// Maximum 2D texture dimension promised by the adapter.
    pub max_texture_dimension_2d: u32,
}

/// Pick the best adapter passing the policy's hard filters.
///
/// Returns `NoSuitableAdapter` for an empty list or when every adapter fails a
/// filter. Equal scores are impossible when ids are unique; if callers reuse an
/// id, the first equal-scoring candidate in slice order wins.
pub fn select_adapter<'a>(
    adapters: &'a [Adapter],
    policy: &AdapterPolicy,
) -> Result<&'a Adapter, GfxError> {
    let mut best: Option<(&Adapter, AdapterScore)> = None;
    for adapter in adapters.iter().filter(|a| a.passes(policy)) {
        let score = adapter.score(policy);
        if best
            .as_ref()
            .is_none_or(|(_, best_score)| score < *best_score)
        {
            best = Some((adapter, score));
        }
    }
    best.map(|(adapter, _)| adapter)
        .ok_or(GfxError::NoSuitableAdapter)
}

/// Pick the first preferred format that the surface advertises *and* the
/// capability matrix allows as a render attachment.
///
/// Depth formats can never win even if a (broken) capability list advertises
/// them, because they are absent from every preference sequence.
pub fn choose_surface_format(
    caps: &SurfaceCapabilities,
    preference: FormatPreference,
) -> Result<TextureFormat, GfxError> {
    for format in preference.sequence() {
        if caps.formats.contains(format) && FormatUsageMatrix::is_renderable(*format) {
            return Ok(*format);
        }
    }
    Err(GfxError::NoSupportedSurfaceFormat)
}

/// Pick the first preferred present mode advertised by the surface.
///
/// If none of the preferred modes is advertised, fall back to the advertised
/// mode with the lowest [`PresentMode::fallback_rank`] (Fifo first). This keeps
/// the result deterministic even for malformed capability lists.
pub fn choose_present_mode(
    caps: &SurfaceCapabilities,
    preference: PresentPreference,
) -> Result<PresentMode, GfxError> {
    for mode in preference.sequence() {
        if caps.present_modes.contains(mode) {
            return Ok(*mode);
        }
    }
    caps.present_modes
        .iter()
        .copied()
        .min_by_key(|m| m.fallback_rank())
        .ok_or(GfxError::NoSupportedPresentMode)
}

/// Pick a stable alpha mode using [`ALPHA_PREFERENCE`].
pub fn choose_alpha_mode(caps: &SurfaceCapabilities) -> Result<AlphaMode, GfxError> {
    for mode in ALPHA_PREFERENCE {
        if caps.alpha_modes.contains(&mode) {
            return Ok(mode);
        }
    }
    // Deterministic fallback for a capability list that advertises only modes
    // outside our preference order.
    caps.alpha_modes
        .iter()
        .copied()
        .min()
        .ok_or(GfxError::NoSupportedAlphaMode)
}

/// Resolve all three decisions into one render configuration.
pub fn resolve(
    adapters: &[Adapter],
    caps: &SurfaceCapabilities,
    policy: &SelectionPolicy,
) -> Result<RenderConfig, GfxError> {
    let adapter = select_adapter(adapters, &policy.adapter)?;
    let format = choose_surface_format(caps, policy.format)?;
    let present_mode = choose_present_mode(caps, policy.present)?;
    let alpha_mode = choose_alpha_mode(caps)?;

    if !caps.supports_extent(1, 1) {
        return Err(GfxError::InvalidExtent {
            width: 1,
            height: 1,
        });
    }

    Ok(RenderConfig {
        adapter_id: adapter.id,
        backend: adapter.backend,
        kind: adapter.kind,
        format,
        present_mode,
        alpha_mode,
        max_texture_dimension_2d: adapter.capabilities.max_texture_dimension_2d,
    })
}

/// Assert that a requested format/usage pair is permitted by the matrix.
pub fn require_format_usage(format: TextureFormat, usage: TextureUsage) -> Result<(), GfxError> {
    if FormatUsageMatrix::supports(format, usage) {
        Ok(())
    } else {
        Err(GfxError::UnsupportedFormatUsage { format, usage })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{Backend, DeviceCapabilities, DeviceKind, FeatureBits, PresentMode, TextureFormat};

    fn surface() -> SurfaceCapabilities {
        SurfaceCapabilities::new(
            &[
                TextureFormat::Rgba8Unorm,
                TextureFormat::Bgra8UnormSrgb,
                TextureFormat::Bgra8Unorm,
                TextureFormat::Depth32Float,
            ],
            &[PresentMode::Fifo, PresentMode::Mailbox],
            &[AlphaMode::Inherit, AlphaMode::Opaque],
        )
    }

    #[test]
    fn format_choice_follows_preference_not_input_order() {
        let caps = surface();
        assert_eq!(
            choose_surface_format(&caps, FormatPreference::SdrSrgbFirst).unwrap(),
            TextureFormat::Bgra8UnormSrgb
        );
        assert_eq!(
            choose_surface_format(&caps, FormatPreference::SdrLinearFirst).unwrap(),
            TextureFormat::Bgra8Unorm
        );
        let rotated = SurfaceCapabilities {
            formats: caps.formats.iter().rev().copied().collect(),
            ..caps.clone()
        };
        assert_eq!(
            choose_surface_format(&rotated, FormatPreference::SdrSrgbFirst).unwrap(),
            choose_surface_format(&caps, FormatPreference::SdrSrgbFirst).unwrap()
        );
    }

    #[test]
    fn surface_format_never_selects_depth() {
        let caps = SurfaceCapabilities::new(
            &[TextureFormat::Depth24PlusStencil8],
            &[PresentMode::Fifo],
            &[AlphaMode::Opaque],
        );
        assert_eq!(
            choose_surface_format(&caps, FormatPreference::SdrSrgbFirst),
            Err(GfxError::NoSupportedSurfaceFormat)
        );
    }

    #[test]
    fn present_choice_and_fallback_are_stable() {
        let caps = surface();
        assert_eq!(
            choose_present_mode(&caps, PresentPreference::TearFree).unwrap(),
            PresentMode::Fifo
        );
        assert_eq!(
            choose_present_mode(&caps, PresentPreference::LowLatency).unwrap(),
            PresentMode::Mailbox
        );
        let odd = SurfaceCapabilities::new(
            &[],
            &[PresentMode::Immediate, PresentMode::FifoRelaxed],
            &[AlphaMode::Opaque],
        );
        assert_eq!(
            choose_present_mode(&odd, PresentPreference::TearFree).unwrap(),
            PresentMode::FifoRelaxed
        );
        assert_eq!(
            choose_present_mode(&odd, PresentPreference::Balanced).unwrap(),
            PresentMode::FifoRelaxed
        );
    }

    #[test]
    fn resolve_reports_the_first_missing_capability() {
        let adapters = vec![crate::test_adapter(
            1,
            Backend::Vulkan,
            DeviceKind::DiscreteGpu,
        )];
        let empty = SurfaceCapabilities::new(&[], &[], &[]);
        assert_eq!(
            resolve(&adapters, &empty, &SelectionPolicy::default()),
            Err(GfxError::NoSupportedSurfaceFormat)
        );
        assert_eq!(
            resolve(&[], &surface(), &SelectionPolicy::default()),
            Err(GfxError::NoSuitableAdapter)
        );
    }

    #[test]
    fn feature_requirement_is_a_hard_filter() {
        let mut adapters = vec![crate::test_adapter(
            1,
            Backend::Vulkan,
            DeviceKind::DiscreteGpu,
        )];
        adapters[0].capabilities = DeviceCapabilities {
            features: FeatureBits::NONE,
            ..DeviceCapabilities::default()
        };
        let policy = SelectionPolicy {
            adapter: AdapterPolicy {
                required_features: FeatureBits::TIMESTAMP_QUERIES,
                ..AdapterPolicy::default()
            },
            ..SelectionPolicy::default()
        };
        assert_eq!(
            resolve(&adapters, &surface(), &policy),
            Err(GfxError::NoSuitableAdapter)
        );
    }

    #[test]
    fn require_format_usage_rejects_srgb_storage() {
        assert_eq!(
            require_format_usage(TextureFormat::Rgba8UnormSrgb, TextureUsage::Storage),
            Err(GfxError::UnsupportedFormatUsage {
                format: TextureFormat::Rgba8UnormSrgb,
                usage: TextureUsage::Storage,
            })
        );
        assert!(require_format_usage(TextureFormat::Rgba16Float, TextureUsage::Storage).is_ok());
    }
}
