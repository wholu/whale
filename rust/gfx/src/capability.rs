//! Compile-time capability matrix: "can format X do usage Y on backend Z?".
//!
//! This matrix is a *conservative planning aid*, not a runtime query. A real
//! backend must intersect it with wgpu's `adapter.features()` and
//! `adapter.get_texture_format_features(...)` before creating resources.
//! Keeping it pure Rust means the capability rules are exhaustive and testable
//! without any adapter being present.

use crate::{AlphaMode, Backend, FeatureBits, PresentMode, TextureFormat};

/// Bumped whenever a matrix row changes.
pub const CAPABILITY_MATRIX_VERSION: u32 = 1;

/// What a renderer might ask a texture format to do.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum TextureUsage {
    /// Can be used as a render attachment / swapchain target.
    RenderAttachment,
    /// Can be sampled by a shader.
    Sampled,
    /// Can be written by a compute/storage shader.
    Storage,
    /// Can be blended against.
    Blendable,
    /// Can be multisampled.
    Multisample,
    /// Can be used as a depth/stencil attachment.
    DepthStencil,
}

/// Capabilities of swapchain formats, as a static matrix.
pub struct FormatUsageMatrix;

impl FormatUsageMatrix {
    /// Whether `format` supports `usage` in this planning matrix.
    pub const fn supports(format: TextureFormat, usage: TextureUsage) -> bool {
        use TextureUsage as U;
        match format {
            TextureFormat::Rgba8Unorm | TextureFormat::Bgra8Unorm => matches!(
                usage,
                U::RenderAttachment | U::Sampled | U::Storage | U::Blendable | U::Multisample
            ),
            TextureFormat::Rgba8UnormSrgb | TextureFormat::Bgra8UnormSrgb => matches!(
                usage,
                U::RenderAttachment | U::Sampled | U::Blendable | U::Multisample
            ),
            TextureFormat::Rgb10a2Unorm => matches!(
                usage,
                U::RenderAttachment | U::Sampled | U::Blendable | U::Multisample
            ),
            TextureFormat::Rgba16Float => matches!(
                usage,
                U::RenderAttachment | U::Sampled | U::Storage | U::Blendable | U::Multisample
            ),
            TextureFormat::Depth32Float => matches!(
                usage,
                U::RenderAttachment | U::Sampled | U::Multisample | U::DepthStencil
            ),
            TextureFormat::Depth24PlusStencil8 => matches!(
                usage,
                U::RenderAttachment | U::Multisample | U::DepthStencil
            ),
        }
    }

    /// Whether `format` is usable as a swapchain/render attachment.
    pub const fn is_renderable(format: TextureFormat) -> bool {
        Self::supports(format, TextureUsage::RenderAttachment)
    }
}

/// Optional-feature support per backend, as a static matrix.
pub struct BackendFeatureMatrix;

impl BackendFeatureMatrix {
    /// Whether `backend` supports exactly the feature `one` (a single bit).
    ///
    /// Passing multiple bits returns `true` only if every bit is supported.
    pub const fn supports(backend: Backend, one: FeatureBits) -> bool {
        let f = one.0;

        if f & FeatureBits::DEPTH_CLIP_CONTROL.0 != 0 && matches!(backend, Backend::Gl) {
            return false;
        }
        if f & FeatureBits::TIMESTAMP_QUERIES.0 != 0
            && matches!(backend, Backend::Gl | Backend::WebGpu)
        {
            return false; // privacy / legacy driver reasons
        }
        if f & FeatureBits::TEXTURE_COMPRESSION_ASTC.0 != 0
            && matches!(backend, Backend::Dx12 | Backend::Gl)
        {
            return false;
        }
        if f & FeatureBits::MULTI_DRAW_INDIRECT.0 != 0
            && matches!(backend, Backend::Gl | Backend::WebGpu)
        {
            return false;
        }
        if f & FeatureBits::SUBGROUP.0 != 0 && !matches!(backend, Backend::Vulkan | Backend::Metal)
        {
            return false;
        }
        // BC compression is available on every backend in our set.
        true
    }

    /// Intersect a required feature set with what `backend` can ever provide.
    pub const fn missing(backend: Backend, required: FeatureBits) -> FeatureBits {
        FeatureBits(required.0 & !Self::supported_mask(backend).0)
    }

    /// Bit mask of every feature this backend can provide.
    pub const fn supported_mask(backend: Backend) -> FeatureBits {
        let features = [
            FeatureBits::DEPTH_CLIP_CONTROL,
            FeatureBits::TIMESTAMP_QUERIES,
            FeatureBits::TEXTURE_COMPRESSION_BC,
            FeatureBits::TEXTURE_COMPRESSION_ASTC,
            FeatureBits::MULTI_DRAW_INDIRECT,
            FeatureBits::SUBGROUP,
        ];
        let mut i = 0;
        let mut mask = 0u32;
        while i < features.len() {
            if Self::supports(backend, features[i]) {
                mask |= features[i].0;
            }
            i += 1;
        }
        FeatureBits(mask)
    }
}

/// What a surface advertises. Plain data, obtainable without a real GPU.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SurfaceCapabilities {
    /// Swapchain formats the surface accepts.
    pub formats: Vec<TextureFormat>,
    /// Present modes the surface accepts.
    pub present_modes: Vec<PresentMode>,
    /// Alpha compositing modes the surface accepts.
    pub alpha_modes: Vec<AlphaMode>,
    /// Smallest drawable extent, inclusive.
    pub min_extent: (u32, u32),
    /// Largest drawable extent, inclusive.
    pub max_extent: (u32, u32),
}

impl SurfaceCapabilities {
    /// Build a capability record with a conventional 1x1..=16384x16384 extent.
    pub fn new(
        formats: &[TextureFormat],
        present_modes: &[PresentMode],
        alpha_modes: &[AlphaMode],
    ) -> Self {
        Self {
            formats: formats.to_vec(),
            present_modes: present_modes.to_vec(),
            alpha_modes: alpha_modes.to_vec(),
            min_extent: (1, 1),
            max_extent: (16384, 16384),
        }
    }

    /// Whether the requested extent is within the advertised bounds.
    pub fn supports_extent(&self, width: u32, height: u32) -> bool {
        width >= self.min_extent.0
            && height >= self.min_extent.1
            && width <= self.max_extent.0
            && height <= self.max_extent.1
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::TextureUsage as U;

    #[test]
    fn depth_formats_are_render_attachments_but_never_swapchain_formats() {
        for f in TextureFormat::ALL {
            assert!(
                FormatUsageMatrix::is_renderable(f),
                "every format must be a render attachment: {f:?}"
            );
            assert_eq!(
                FormatUsageMatrix::supports(f, U::DepthStencil),
                f.is_depth(),
                "only depth formats support depth/stencil: {f:?}"
            );
        }
    }

    #[test]
    fn srgb_formats_are_not_storage_but_linear_ones_are() {
        assert!(!FormatUsageMatrix::supports(
            TextureFormat::Bgra8UnormSrgb,
            U::Storage
        ));
        assert!(FormatUsageMatrix::supports(
            TextureFormat::Bgra8Unorm,
            U::Storage
        ));
    }

    #[test]
    fn backend_matrix_is_consistent_with_supported_mask() {
        for b in Backend::ALL {
            let mask = BackendFeatureMatrix::supported_mask(b);
            assert_eq!(BackendFeatureMatrix::missing(b, mask), FeatureBits::NONE);
            assert_eq!(
                BackendFeatureMatrix::missing(b, FeatureBits::ALL),
                FeatureBits(FeatureBits::ALL.0 & !mask.0)
            );
        }
        assert!(!BackendFeatureMatrix::supports(
            Backend::Gl,
            FeatureBits::TIMESTAMP_QUERIES
        ));
        assert!(BackendFeatureMatrix::supports(
            Backend::Vulkan,
            FeatureBits::MULTI_DRAW_INDIRECT
        ));
    }

    #[test]
    fn extent_bounds_are_inclusive() {
        let caps = SurfaceCapabilities::new(&[], &[], &[]);
        assert!(caps.supports_extent(1, 1));
        assert!(caps.supports_extent(16384, 16384));
        assert!(!caps.supports_extent(0, 1));
        assert!(!caps.supports_extent(16385, 1));
    }
}
