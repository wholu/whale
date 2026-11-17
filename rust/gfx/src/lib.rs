//! `whale-gfx` — backend-agnostic graphics plumbing for whale.
//!
//! What is implemented and tested here:
//!   * deterministic, GPU-free selection of adapter, swapchain format and
//!     present mode ([`select`]);
//!   * compile-time capability matrices for formats and backends
//!     ([`capability`]);
//!   * minimal [`Device`] / [`Surface`] / [`Pipeline`] traits a backend can
//!     implement ([`traits`]).
//!
//! What is *not* here: any live Vulkan/DX12/Metal/WebGPU call. The wgpu
//! translator lives in `scaffold/wgpu_backend.rs` and is uncompiled scaffolding
//! by design. See `DESIGN.md` for the tested/scaffold boundary.
//!
//! # Provenance
//! Original code written for this worktree. No file under `resources/` was
//! read, copied, or adapted. Enum names deliberately mirror the public wgpu
//! API so the scaffold is a mechanical mapping, not a copied implementation.

#![forbid(unsafe_code)]
#![deny(missing_docs)]

pub mod adapter;
pub mod capability;
pub mod error;
pub mod format;
pub mod present;
pub mod select;
pub mod traits;

pub use adapter::{
    Adapter, AdapterPolicy, AdapterScore, BACKEND_ORDER_VULKAN_FIRST, Backend, DeviceCapabilities,
    DeviceKind, FeatureBits, Target, backend_rank, test_adapter,
};
pub use capability::{
    BackendFeatureMatrix, CAPABILITY_MATRIX_VERSION, FormatUsageMatrix, SurfaceCapabilities,
    TextureUsage,
};
pub use error::GfxError;
pub use format::{FormatPreference, TextureFormat};
pub use present::{ALPHA_PREFERENCE, AlphaMode, PresentMode, PresentPreference};
pub use select::{
    RenderConfig, SelectionPolicy, choose_alpha_mode, choose_present_mode, choose_surface_format,
    require_format_usage, resolve, select_adapter,
};
pub use traits::{Device, Pipeline, PipelineDesc, Surface, describe};
