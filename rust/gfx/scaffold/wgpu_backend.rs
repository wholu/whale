//! UNCOMPILED SCAFFOLD — do not add to `src/` or `examples/`.
//!
//! Illustrative translation from the tested, GPU-free `whale_gfx` model to the
//! public wgpu 30 API. This file is documentation with code shape; it is NOT
//! built by `cargo test` and has NOT been compiled in this task. See
//! `scaffold/README.md` and `DESIGN.md` for why.
//!
//! Provenance: original mapping written for whale. Names mirror the *public*
//! wgpu API (a published interface), not any copied source or `resources/`.

use whale_gfx::{
    Adapter, AdapterPolicy, AlphaMode, Backend, Device, DeviceCapabilities, DeviceKind, FeatureBits,
    GfxError, Pipeline, PipelineDesc, PresentMode, RenderConfig, Surface, TextureFormat,
};

/// Core format -> wgpu format. Returns `None` for formats this scaffold does
/// not wire up yet.
pub fn to_wgpu_format(format: TextureFormat) -> Option<wgpu::TextureFormat> {
    Some(match format {
        TextureFormat::Rgba8Unorm => wgpu::TextureFormat::Rgba8Unorm,
        TextureFormat::Bgra8Unorm => wgpu::TextureFormat::Bgra8Unorm,
        TextureFormat::Rgba8UnormSrgb => wgpu::TextureFormat::Rgba8UnormSrgb,
        TextureFormat::Bgra8UnormSrgb => wgpu::TextureFormat::Bgra8UnormSrgb,
        TextureFormat::Rgb10a2Unorm => wgpu::TextureFormat::Rgb10a2Unorm,
        TextureFormat::Rgba16Float => wgpu::TextureFormat::Rgba16Float,
        TextureFormat::Depth32Float => wgpu::TextureFormat::Depth32Float,
        TextureFormat::Depth24PlusStencil8 => wgpu::TextureFormat::Depth24PlusStencil8,
    })
}

/// Present mode mapping (total function).
pub fn to_wgpu_present_mode(mode: PresentMode) -> wgpu::PresentMode {
    match mode {
        PresentMode::Mailbox => wgpu::PresentMode::Mailbox,
        PresentMode::FifoRelaxed => wgpu::PresentMode::FifoRelaxed,
        PresentMode::Fifo => wgpu::PresentMode::Fifo,
        PresentMode::Immediate => wgpu::PresentMode::Immediate,
    }
}

/// Alpha mode mapping (total function).
pub fn to_wgpu_alpha_mode(mode: AlphaMode) -> wgpu::CompositeAlphaMode {
    match mode {
        AlphaMode::Opaque => wgpu::CompositeAlphaMode::Opaque,
        AlphaMode::PreMultiplied => wgpu::CompositeAlphaMode::PreMultiplied,
        AlphaMode::PostMultiplied => wgpu::CompositeAlphaMode::PostMultiplied,
        AlphaMode::Inherit => wgpu::CompositeAlphaMode::Auto,
    }
}

/// Turn the policy's backend list into a wgpu backend bit set.
pub fn to_wgpu_backends(order: &[Backend]) -> wgpu::Backends {
    let mut bits = wgpu::Backends::empty();
    for backend in order {
        bits |= match backend {
            Backend::Vulkan => wgpu::Backends::VULKAN,
            Backend::Metal => wgpu::Backends::METAL,
            Backend::Dx12 => wgpu::Backends::DX12,
            Backend::WebGpu => wgpu::Backends::BROWSER_WEBGPU,
            Backend::Gl => wgpu::Backends::GL,
        };
    }
    bits
}

/// Map planner feature bits to wgpu features. The runtime must still intersect
/// with what the concrete adapter reports.
pub fn to_wgpu_features(features: FeatureBits) -> wgpu::Features {
    let mut out = wgpu::Features::empty();
    if features.contains(FeatureBits::DEPTH_CLIP_CONTROL) {
        out |= wgpu::Features::DEPTH_CLIP_CONTROL;
    }
    if features.contains(FeatureBits::TIMESTAMP_QUERIES) {
        out |= wgpu::Features::TIMESTAMP_QUERY;
    }
    if features.contains(FeatureBits::TEXTURE_COMPRESSION_BC) {
        out |= wgpu::Features::TEXTURE_COMPRESSION_BC;
    }
    if features.contains(FeatureBits::TEXTURE_COMPRESSION_ASTC) {
        out |= wgpu::Features::TEXTURE_COMPRESSION_ASTC;
    }
    if features.contains(FeatureBits::MULTI_DRAW_INDIRECT) {
        out |= wgpu::Features::MULTI_DRAW_INDIRECT;
    }
    if features.contains(FeatureBits::SUBGROUP) {
        out |= wgpu::Features::SUBGROUP;
    }
    out
}

/// Convert a live wgpu adapter into the plain-data model the selector needs.
/// `backend` and `id` come from the enumeration layer so ties stay stable.
pub fn from_wgpu_adapter(
    adapter: &wgpu::Adapter,
    id: u64,
    backend: Backend,
) -> Adapter {
    let info = adapter.info();
    let kind = match info.device_type {
        wgpu::DeviceType::DiscreteGpu => DeviceKind::DiscreteGpu,
        wgpu::DeviceType::IntegratedGpu => DeviceKind::IntegratedGpu,
        wgpu::DeviceType::VirtualGpu => DeviceKind::VirtualGpu,
        wgpu::DeviceType::Cpu | wgpu::DeviceType::Other => DeviceKind::Cpu,
    };
    let limits = adapter.limits();
    let features = adapter.features();
    let mut bits = FeatureBits::NONE;
    if features.contains(wgpu::Features::DEPTH_CLIP_CONTROL) {
        bits = bits.union(FeatureBits::DEPTH_CLIP_CONTROL);
    }
    if features.contains(wgpu::Features::TIMESTAMP_QUERY) {
        bits = bits.union(FeatureBits::TIMESTAMP_QUERIES);
    }
    if features.contains(wgpu::Features::TEXTURE_COMPRESSION_BC) {
        bits = bits.union(FeatureBits::TEXTURE_COMPRESSION_BC);
    }
    if features.contains(wgpu::Features::TEXTURE_COMPRESSION_ASTC) {
        bits = bits.union(FeatureBits::TEXTURE_COMPRESSION_ASTC);
    }
    if features.contains(wgpu::Features::MULTI_DRAW_INDIRECT) {
        bits = bits.union(FeatureBits::MULTI_DRAW_INDIRECT);
    }
    if features.contains(wgpu::Features::SUBGROUP) {
        bits = bits.union(FeatureBits::SUBGROUP);
    }
    Adapter {
        id,
        name: info.name.to_string(),
        backend,
        kind,
        capabilities: DeviceCapabilities {
            max_texture_dimension_2d: limits.max_texture_dimension_2d,
            max_bind_groups: limits.max_bind_groups,
            features: bits,
        },
    }
}

/// Sketch of a wgpu-backed implementation of the core traits.
pub struct WgpuDevice {
    device: wgpu::Device,
    queue: wgpu::Queue,
    config: RenderConfig,
    caps: DeviceCapabilities,
}

pub struct WgpuSurface {
    surface: wgpu::Surface<'static>,
    config: RenderConfig,
}

pub struct WgpuPipeline {
    pipeline: wgpu::RenderPipeline,
    label: String,
    format: TextureFormat,
}

impl Device for WgpuDevice {
    type Surface = WgpuSurface;
    type Pipeline = WgpuPipeline;

    fn label(&self) -> &str {
        "wgpu"
    }
    fn backend(&self) -> Backend {
        self.config.backend
    }
    fn capabilities(&self) -> &DeviceCapabilities {
        &self.caps
    }
    fn config(&self) -> &RenderConfig {
        &self.config
    }

    fn create_surface(&self) -> Result<Self::Surface, GfxError> {
        // TODO(scaffold): needs the platform raw window handle and the
        // `wgpu::Instance` that created `self.device`; call
        // `instance.create_surface(window)` then `surface.configure(...)` with
        // `to_wgpu_format` / `to_wgpu_present_mode` / `to_wgpu_alpha_mode`.
        // Until then this backend is deliberately unavailable.
        Err(GfxError::BackendUnavailable(self.config.backend))
    }

    fn create_pipeline(&self, desc: &PipelineDesc) -> Result<Self::Pipeline, GfxError> {
        let format = to_wgpu_format(desc.format)
            .ok_or(GfxError::NoSupportedSurfaceFormat)?;
        let module = self.device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some(&desc.label),
            source: wgpu::ShaderSource::Wgsl(
                // TODO(scaffold): load WGSL from the asset layer instead.
                "".into(),
            ),
        });
        let layout = self.device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some(&desc.label),
            bind_group_layouts: &[],
            push_constant_ranges: &[],
        });
        let pipeline = self.device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some(&desc.label),
            layout: Some(&layout),
            vertex: wgpu::VertexState {
                module: &module,
                entry_point: Some(desc.vertex_entry),
                buffers: &[],
                compilation_options: Default::default(),
            },
            fragment: Some(wgpu::FragmentState {
                module: &module,
                entry_point: Some(desc.fragment_entry),
                targets: &[Some(wgpu::ColorTargetState {
                    format,
                    blend: None,
                    write_mask: wgpu::ColorWrites::ALL,
                })],
                compilation_options: Default::default(),
            }),
            primitive: Default::default(),
            depth_stencil: None,
            multisample: Default::default(),
            multiview: None,
            cache: None,
        });
        Ok(WgpuPipeline {
            pipeline,
            label: desc.label.clone(),
            format: desc.format,
        })
    }
}

impl Surface for WgpuSurface {
    fn config(&self) -> &RenderConfig {
        &self.config
    }
    fn resize(&mut self, width: u32, height: u32) -> Result<(), GfxError> {
        // TODO(scaffold): reconfigure with the new extent.
        let _ = (width, height);
        Ok(())
    }
    fn present(&mut self) -> Result<(), GfxError> {
        // TODO(scaffold): wgpu surfaces present when the frame texture is
        // dropped / queue.submit completes; wire this to the swapchain loop.
        Ok(())
    }
}

impl Pipeline for WgpuPipeline {
    fn label(&self) -> &str {
        &self.label
    }
    fn format(&self) -> TextureFormat {
        self.format
    }
}

/// Example of the intended runtime wiring (illustrative, async).
pub async fn enumerate_and_resolve(
    instance: &wgpu::Instance,
    policy: &AdapterPolicy,
) -> Option<Adapter> {
    let backends = to_wgpu_backends(policy.backend_priority);
    let handle = instance.request_adapter(&wgpu::RequestAdapterOptions {
        power_preference: wgpu::PowerPreference::HighPerformance,
        compatible_surface: None,
        force_fallback_adapter: false,
    });
    // TODO(scaffold): enumerate ALL adapters (enumerate_adapters_sync /
    // request_adapter loop), map each with `from_wgpu_adapter`, then call
    // `whale_gfx::resolve(&adapters, &surface_caps, &policy)` here.
    let _ = (backends, handle);
    None
}
