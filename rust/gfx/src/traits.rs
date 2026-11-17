//! Minimal, backend-agnostic `Device` / `Surface` / `Pipeline` abstraction.
//!
//! These traits describe *what* a renderer needs, not *how* Vulkan/DX12/Metal/
//! WebGPU do it. They contain only types from this crate, so a mock device can
//! implement them in a unit test and a wgpu device can implement them in the
//! scaffold without changing call sites.

use crate::{Backend, DeviceCapabilities, GfxError, RenderConfig, TextureFormat};

/// Description of a graphics pipeline to create.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PipelineDesc {
    /// Diagnostic label.
    pub label: String,
    /// Color target format the pipeline is compiled for.
    pub format: TextureFormat,
    /// Vertex shader entry point.
    pub vertex_entry: &'static str,
    /// Fragment shader entry point.
    pub fragment_entry: &'static str,
}

/// A logical graphics device, implemented by a backend.
pub trait Device: Sized {
    /// Surface type produced by this device.
    type Surface: Surface;
    /// Pipeline type produced by this device.
    type Pipeline: Pipeline;

    /// Human-readable device label.
    fn label(&self) -> &str;
    /// Backend this device runs on.
    fn backend(&self) -> Backend;
    /// Limits/features of the underlying adapter.
    fn capabilities(&self) -> &DeviceCapabilities;
    /// The resolved configuration this device was created for.
    fn config(&self) -> &RenderConfig;

    /// Create a surface for the resolved configuration.
    fn create_surface(&self) -> Result<Self::Surface, GfxError>;
    /// Compile a pipeline for `desc`.
    fn create_pipeline(&self, desc: &PipelineDesc) -> Result<Self::Pipeline, GfxError>;
}

/// A drawable surface bound to a window/canvas.
pub trait Surface {
    /// Configuration the surface was created with.
    fn config(&self) -> &RenderConfig;
    /// Resize the surface's drawable area.
    fn resize(&mut self, width: u32, height: u32) -> Result<(), GfxError>;
    /// Present the next queued frame.
    fn present(&mut self) -> Result<(), GfxError>;
}

/// A compiled graphics pipeline.
pub trait Pipeline {
    /// Diagnostic label.
    fn label(&self) -> &str;
    /// Color target format this pipeline was compiled for.
    fn format(&self) -> TextureFormat;
}

/// Backend-agnostic one-line device description for logs/tests.
pub fn describe<D: Device>(device: &D) -> String {
    format!(
        "{} ({:?}, {:?})",
        device.label(),
        device.backend(),
        device.config().format
    )
}
