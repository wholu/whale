//! Integration tests: pure selection plus a GPU-free mock backend.
//!
//! Everything here runs with zero dependencies, zero wgpu, and zero hardware.

use whale_gfx::{
    Adapter, AdapterPolicy, AlphaMode, Backend, Device, DeviceCapabilities, DeviceKind,
    FormatUsageMatrix, GfxError, Pipeline, PipelineDesc, PresentMode, PresentPreference,
    RenderConfig, SelectionPolicy, Surface, SurfaceCapabilities, TextureFormat, TextureUsage,
    describe, require_format_usage, resolve, test_adapter,
};

fn adapters() -> Vec<Adapter> {
    vec![
        test_adapter(11, Backend::Metal, DeviceKind::DiscreteGpu),
        test_adapter(5, Backend::Vulkan, DeviceKind::DiscreteGpu),
        test_adapter(9, Backend::Vulkan, DeviceKind::IntegratedGpu),
        test_adapter(2, Backend::Gl, DeviceKind::Cpu),
    ]
}

fn surface_caps() -> SurfaceCapabilities {
    SurfaceCapabilities::new(
        &[
            TextureFormat::Bgra8Unorm,
            TextureFormat::Rgba8Unorm,
            TextureFormat::Bgra8UnormSrgb,
            TextureFormat::Rgba8UnormSrgb,
        ],
        &[
            PresentMode::Fifo,
            PresentMode::FifoRelaxed,
            PresentMode::Mailbox,
        ],
        &[AlphaMode::Opaque, AlphaMode::PreMultiplied],
    )
}

#[test]
fn resolve_is_invariant_under_input_permutations() {
    let policy = SelectionPolicy {
        present: PresentPreference::LowLatency,
        ..SelectionPolicy::default()
    };
    let expected = resolve(&adapters(), &surface_caps(), &policy).unwrap();

    for shift in 0..4 {
        let mut a = adapters();
        a.rotate_left(shift);
        let mut caps = surface_caps();
        let (nf, np, na) = (
            caps.formats.len(),
            caps.present_modes.len(),
            caps.alpha_modes.len(),
        );
        caps.formats.rotate_left(shift % nf);
        caps.present_modes.rotate_left(shift % np);
        caps.alpha_modes.rotate_left(shift % na);
        assert_eq!(resolve(&a, &caps, &policy).unwrap(), expected);
    }

    let mut reversed = adapters();
    reversed.reverse();
    assert_eq!(
        resolve(&reversed, &surface_caps(), &policy).unwrap(),
        expected
    );
}

#[test]
fn backend_policy_changes_the_winner_deterministically() {
    let policy = SelectionPolicy {
        adapter: AdapterPolicy::for_target(whale_gfx::Target::Macos),
        ..SelectionPolicy::default()
    };
    let picked = resolve(&adapters(), &surface_caps(), &policy).unwrap();
    assert_eq!(picked.backend, Backend::Metal);

    let policy = SelectionPolicy {
        adapter: AdapterPolicy::for_target(whale_gfx::Target::Windows),
        ..SelectionPolicy::default()
    };
    let picked = resolve(&adapters(), &surface_caps(), &policy).unwrap();
    assert_eq!(picked.backend, Backend::Vulkan);
    assert_eq!(picked.adapter_id, 5);
}

#[test]
fn all_matrix_rows_are_covered_by_exhaustive_scan() {
    let mut renderable = 0;
    for format in TextureFormat::ALL {
        for usage in [
            TextureUsage::RenderAttachment,
            TextureUsage::Sampled,
            TextureUsage::Storage,
            TextureUsage::Blendable,
            TextureUsage::Multisample,
            TextureUsage::DepthStencil,
        ] {
            let _ = FormatUsageMatrix::supports(format, usage);
        }
        if FormatUsageMatrix::is_renderable(format) {
            renderable += 1;
        }
    }
    assert_eq!(renderable, 8); // every format is a render attachment
    assert_eq!(
        TextureFormat::ALL.iter().filter(|f| f.is_depth()).count(),
        2
    ); // but depth formats are excluded from swapchain preference lists
    assert!(require_format_usage(TextureFormat::Rgba16Float, TextureUsage::Storage).is_ok());
}

// ---------------------------------------------------------------------------
// GPU-free mock implementation of the Device/Surface/Pipeline traits.
// ---------------------------------------------------------------------------

#[derive(Debug)]
struct MockDevice {
    config: RenderConfig,
    caps: DeviceCapabilities,
}

#[derive(Debug)]
struct MockSurface {
    config: RenderConfig,
    caps: SurfaceCapabilities,
    size: (u32, u32),
}

#[derive(Debug)]
struct MockPipeline {
    label: String,
    format: TextureFormat,
}

impl Device for MockDevice {
    type Surface = MockSurface;
    type Pipeline = MockPipeline;

    fn label(&self) -> &str {
        "mock-device"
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
        require_format_usage(self.config.format, TextureUsage::RenderAttachment)?;
        Ok(MockSurface {
            config: self.config.clone(),
            caps: surface_caps(),
            size: (1, 1),
        })
    }

    fn create_pipeline(&self, desc: &PipelineDesc) -> Result<Self::Pipeline, GfxError> {
        if desc.format.is_depth() {
            return Err(GfxError::NoSupportedSurfaceFormat);
        }
        require_format_usage(desc.format, TextureUsage::RenderAttachment)?;
        Ok(MockPipeline {
            label: desc.label.clone(),
            format: desc.format,
        })
    }
}

impl Surface for MockSurface {
    fn config(&self) -> &RenderConfig {
        &self.config
    }

    fn resize(&mut self, width: u32, height: u32) -> Result<(), GfxError> {
        if !self.caps.supports_extent(width, height) {
            return Err(GfxError::InvalidExtent { width, height });
        }
        self.size = (width, height);
        Ok(())
    }

    fn present(&mut self) -> Result<(), GfxError> {
        if self.size.0 == 0 || self.size.1 == 0 {
            return Err(GfxError::SurfaceLost);
        }
        Ok(())
    }
}

impl Pipeline for MockPipeline {
    fn label(&self) -> &str {
        &self.label
    }
    fn format(&self) -> TextureFormat {
        self.format
    }
}

#[test]
fn traits_are_usable_without_a_gpu() {
    let config = resolve(&adapters(), &surface_caps(), &SelectionPolicy::default()).unwrap();
    let device = MockDevice {
        config: config.clone(),
        caps: DeviceCapabilities::default(),
    };

    assert_eq!(describe(&device), "mock-device (Vulkan, Bgra8UnormSrgb)");

    let mut surface = device.create_surface().unwrap();
    assert_eq!(surface.config(), &config);
    surface.resize(1920, 1080).unwrap();
    surface.present().unwrap();
    assert_eq!(
        surface.resize(0, 1080),
        Err(GfxError::InvalidExtent {
            width: 0,
            height: 1080
        })
    );

    let desc = PipelineDesc {
        label: "forward".to_string(),
        format: config.format,
        vertex_entry: "vs_main",
        fragment_entry: "fs_main",
    };
    let pipeline = device.create_pipeline(&desc).unwrap();
    assert_eq!(pipeline.label(), "forward");
    assert_eq!(pipeline.format(), config.format);

    let bad = PipelineDesc {
        format: TextureFormat::Depth32Float,
        ..desc
    };
    assert_eq!(
        device.create_pipeline(&bad).err(),
        Some(GfxError::NoSupportedSurfaceFormat)
    );
}
