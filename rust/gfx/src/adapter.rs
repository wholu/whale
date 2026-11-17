//! Adapter/capability model and deterministic scoring.
//!
//! An [`Adapter`] here is plain data, not a live GPU handle. That is the key to
//! testing selection without hardware: enumerate real adapters in the scaffold,
//! convert the subset we care about into these values, then run the very same
//! [`crate::select::select_adapter`] used in production.

/// Graphics backends the planner knows about.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Backend {
    /// Vulkan (desktop Linux/Windows, some Android).
    Vulkan,
    /// Metal (macOS/iOS).
    Metal,
    /// Direct3D 12 (Windows).
    Dx12,
    /// WebGPU (browser / `wgpu` native WebGPU backend).
    WebGpu,
    /// OpenGL / OpenGL ES compatibility path.
    Gl,
}

impl Backend {
    /// All backends in stable declaration order.
    pub const ALL: [Self; 5] = [
        Self::Vulkan,
        Self::Metal,
        Self::Dx12,
        Self::WebGpu,
        Self::Gl,
    ];

    /// Absolute tie-break order, independent of any platform policy.
    pub const fn stable_rank(self) -> u8 {
        match self {
            Self::Vulkan => 0,
            Self::Metal => 1,
            Self::Dx12 => 2,
            Self::WebGpu => 3,
            Self::Gl => 4,
        }
    }

    /// Human-readable backend name for diagnostics.
    pub const fn label(self) -> &'static str {
        match self {
            Self::Vulkan => "vulkan",
            Self::Metal => "metal",
            Self::Dx12 => "dx12",
            Self::WebGpu => "webgpu",
            Self::Gl => "gl",
        }
    }
}

/// Adapter kind, ordered by expected performance.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum DeviceKind {
    /// Dedicated GPU.
    DiscreteGpu,
    /// Integrated GPU.
    IntegratedGpu,
    /// Virtualized GPU.
    VirtualGpu,
    /// Software / CPU adapter.
    Cpu,
}

impl DeviceKind {
    /// Higher means more expected performance.
    pub const fn performance_rank(self) -> u8 {
        match self {
            Self::DiscreteGpu => 3,
            Self::IntegratedGpu => 2,
            Self::VirtualGpu => 1,
            Self::Cpu => 0,
        }
    }
}

/// Platform a policy preset targets.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Target {
    /// Windows desktop.
    Windows,
    /// Linux desktop.
    Linux,
    /// macOS.
    Macos,
    /// Browser / WebGPU.
    Web,
}

/// Platform-appropriate backend preference lists.
///
/// These are *policy defaults*, not capability claims: a listed backend can
/// still be absent on the machine and simply will not have an adapter.
pub const BACKEND_ORDER_VULKAN_FIRST: &[Backend] = &[
    Backend::Vulkan,
    Backend::Metal,
    Backend::Dx12,
    Backend::WebGpu,
    Backend::Gl,
];
/// Windows preset: Vulkan, then D3D12, then WebGPU/GL.
pub const BACKEND_ORDER_WINDOWS: &[Backend] =
    &[Backend::Vulkan, Backend::Dx12, Backend::WebGpu, Backend::Gl];
/// Linux preset: Vulkan, then GL, then WebGPU.
pub const BACKEND_ORDER_LINUX: &[Backend] = &[Backend::Vulkan, Backend::Gl, Backend::WebGpu];
/// macOS preset: Metal first, then Vulkan/GL/WebGPU.
pub const BACKEND_ORDER_MACOS: &[Backend] = &[
    Backend::Metal,
    Backend::Vulkan,
    Backend::Gl,
    Backend::WebGpu,
];
/// Web preset: WebGPU first, GL as a compatibility fallback.
pub const BACKEND_ORDER_WEB: &[Backend] = &[Backend::WebGpu, Backend::Gl];

/// Position of `backend` in `order`.
///
/// Backends absent from the order are ranked *after* all listed ones, using
/// [`Backend::stable_rank`] as a secondary key. They are never hard-filtered,
/// so an exotic adapter cannot make selection fail unexpectedly.
pub fn backend_rank(order: &[Backend], backend: Backend) -> u8 {
    match order.iter().position(|b| *b == backend) {
        Some(index) => index as u8,
        None => (order.len() as u8).saturating_add(backend.stable_rank()),
    }
}

/// Bit set of optional GPU features the planner understands.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct FeatureBits(pub u32);

impl FeatureBits {
    /// No features required.
    pub const NONE: Self = Self(0);
    /// Arbitrary depth clip space (`wgpu::Features::DEPTH_CLIP_CONTROL`).
    pub const DEPTH_CLIP_CONTROL: Self = Self(1 << 0);
    /// GPU timestamp queries.
    pub const TIMESTAMP_QUERIES: Self = Self(1 << 1);
    /// BC1..BC7 texture compression.
    pub const TEXTURE_COMPRESSION_BC: Self = Self(1 << 2);
    /// ASTC texture compression.
    pub const TEXTURE_COMPRESSION_ASTC: Self = Self(1 << 3);
    /// `multi_draw_indirect` style batched draws.
    pub const MULTI_DRAW_INDIRECT: Self = Self(1 << 4);
    /// Subgroup operations.
    pub const SUBGROUP: Self = Self(1 << 5);
    /// Union of every feature known to the planner.
    pub const ALL: Self = Self(
        Self::DEPTH_CLIP_CONTROL.0
            | Self::TIMESTAMP_QUERIES.0
            | Self::TEXTURE_COMPRESSION_BC.0
            | Self::TEXTURE_COMPRESSION_ASTC.0
            | Self::MULTI_DRAW_INDIRECT.0
            | Self::SUBGROUP.0,
    );

    /// Whether every bit in `other` is also set in `self`.
    pub const fn contains(self, other: Self) -> bool {
        self.0 & other.0 == other.0
    }

    /// Union of two feature sets.
    pub const fn union(self, other: Self) -> Self {
        Self(self.0 | other.0)
    }

    /// Number of set bits.
    pub const fn count(self) -> u32 {
        self.0.count_ones()
    }
}

/// Limits the planner uses when comparing adapters.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct DeviceCapabilities {
    /// Maximum 2D texture dimension.
    pub max_texture_dimension_2d: u32,
    /// Maximum number of bind groups in a pipeline layout.
    pub max_bind_groups: u8,
    /// Optional features supported by the adapter.
    pub features: FeatureBits,
}

impl Default for DeviceCapabilities {
    fn default() -> Self {
        Self {
            max_texture_dimension_2d: 8192,
            max_bind_groups: 4,
            features: FeatureBits::NONE,
        }
    }
}

/// A GPU candidate as plain data (no live handle, no GPU required).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Adapter {
    /// Stable identifier used as the final tie-break. Must be unique per candidate.
    pub id: u64,
    /// Driver/adapter name for diagnostics.
    pub name: String,
    /// Backend this adapter belongs to.
    pub backend: Backend,
    /// Adapter kind.
    pub kind: DeviceKind,
    /// Limits and optional features.
    pub capabilities: DeviceCapabilities,
}

impl Adapter {
    /// Build a comparable score. Lower tuples are strictly better.
    ///
    /// Order of keys: device kind, texture-size headroom, backend policy rank,
    /// then stable id. Because the last key is unique per candidate, the order
    /// is total and independent of enumeration order.
    pub fn score(&self, policy: &AdapterPolicy) -> AdapterScore {
        let kind_rank = if policy.prefer_discrete {
            DeviceKind::DiscreteGpu.performance_rank() - self.kind.performance_rank()
        } else {
            0
        };
        let clamp = policy.min_texture_dimension_2d.max(8192);
        AdapterScore {
            kind_rank,
            dimension_gap: clamp - self.capabilities.max_texture_dimension_2d.min(clamp),
            backend_rank: backend_rank(policy.backend_priority, self.backend),
            stable_id: self.id,
        }
    }

    /// Whether this adapter satisfies the policy's hard filters.
    pub fn passes(&self, policy: &AdapterPolicy) -> bool {
        self.capabilities
            .features
            .contains(policy.required_features)
            && self.capabilities.max_texture_dimension_2d >= policy.min_texture_dimension_2d
    }
}

/// Comparable, deterministic adapter score (lower is better).
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub struct AdapterScore {
    /// Penalty for a slower device kind (0 for the preferred kind).
    pub kind_rank: u8,
    /// How far below the target texture dimension this adapter is.
    pub dimension_gap: u32,
    /// Position of the backend in the policy list.
    pub backend_rank: u8,
    /// Final unique tie-break.
    pub stable_id: u64,
}

/// Filters and priorities used by [`crate::select::select_adapter`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct AdapterPolicy {
    /// Features an adapter must have to be considered at all.
    pub required_features: FeatureBits,
    /// Minimum 2D texture dimension an adapter must support.
    pub min_texture_dimension_2d: u32,
    /// If true, discrete GPUs outrank integrated/CPU ones.
    pub prefer_discrete: bool,
    /// Backend preference list, most preferred first.
    pub backend_priority: &'static [Backend],
}

impl Default for AdapterPolicy {
    fn default() -> Self {
        Self {
            required_features: FeatureBits::NONE,
            min_texture_dimension_2d: 2048,
            prefer_discrete: true,
            backend_priority: BACKEND_ORDER_VULKAN_FIRST,
        }
    }
}

impl AdapterPolicy {
    /// Platform preset for `target`.
    pub fn for_target(target: Target) -> Self {
        let backend_priority = match target {
            Target::Windows => BACKEND_ORDER_WINDOWS,
            Target::Linux => BACKEND_ORDER_LINUX,
            Target::Macos => BACKEND_ORDER_MACOS,
            Target::Web => BACKEND_ORDER_WEB,
        };
        Self {
            backend_priority,
            ..Self::default()
        }
    }
}

/// Test helper: build an adapter with sensible defaults.
pub fn test_adapter(id: u64, backend: Backend, kind: DeviceKind) -> Adapter {
    Adapter {
        id,
        name: format!("adapter-{id}"),
        backend,
        kind,
        capabilities: DeviceCapabilities::default(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn score_is_total_and_independent_of_input_order() {
        let policy = AdapterPolicy::default();
        let a = test_adapter(7, Backend::Vulkan, DeviceKind::DiscreteGpu);
        let b = test_adapter(3, Backend::Vulkan, DeviceKind::DiscreteGpu);
        let c = test_adapter(1, Backend::Metal, DeviceKind::IntegratedGpu);
        assert!(b.score(&policy) < a.score(&policy)); // id tie-break
        assert!(a.score(&policy) < c.score(&policy)); // kind before backend
        assert_ne!(a.score(&policy), b.score(&policy));
    }

    #[test]
    fn hard_filters_reject_missing_features_and_small_textures() {
        let policy = AdapterPolicy {
            required_features: FeatureBits::TIMESTAMP_QUERIES,
            min_texture_dimension_2d: 16384,
            ..AdapterPolicy::default()
        };
        let mut adapter = test_adapter(1, Backend::Vulkan, DeviceKind::DiscreteGpu);
        assert!(!adapter.passes(&policy)); // missing feature AND too small
        adapter.capabilities.features = FeatureBits::TIMESTAMP_QUERIES;
        assert!(!adapter.passes(&policy)); // feature ok, texture still too small
        adapter.capabilities.max_texture_dimension_2d = 16384;
        assert!(adapter.passes(&policy));
    }

    #[test]
    fn unknown_backends_rank_after_listed_ones() {
        let order: &[Backend] = &[Backend::Vulkan];
        assert_eq!(backend_rank(order, Backend::Vulkan), 0);
        assert_eq!(backend_rank(order, Backend::Gl), 5); // len 1 + Gl rank 4
    }

    #[test]
    fn feature_bits_are_a_lattice() {
        let a = FeatureBits::DEPTH_CLIP_CONTROL;
        let ab = a.union(FeatureBits::SUBGROUP);
        assert!(ab.contains(a));
        assert!(!a.contains(ab));
        assert_eq!(ab.count(), 2);
        assert_eq!(FeatureBits::ALL.count(), 6);
    }

    #[test]
    fn target_presets_are_ordered() {
        assert_eq!(
            AdapterPolicy::for_target(Target::Web).backend_priority[0],
            Backend::WebGpu
        );
        assert_eq!(
            AdapterPolicy::for_target(Target::Macos).backend_priority[0],
            Backend::Metal
        );
    }
}
