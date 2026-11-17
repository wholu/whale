//! Present modes, alpha modes, and their deterministic preference orders.
//!
//! Names mirror `wgpu::PresentMode` / `wgpu::CompositeAlphaMode` so the scaffold
//! translator stays a mechanical mapping. No GPU is involved here.

/// How a presented frame is synchronized to the display.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum PresentMode {
    /// Tear-free, no vsync: replace the pending frame (lowest latency).
    Mailbox,
    /// Tear-free when possible, but may tear if the queue runs dry.
    FifoRelaxed,
    /// Vsync, tear-free. Guaranteed to be supported by conformant backends.
    Fifo,
    /// Present immediately; tearing allowed.
    Immediate,
}

impl PresentMode {
    /// Compatibility rank: lower means safer/more universally supported.
    ///
    /// Used only as a deterministic fallback when a capability list contains
    /// modes none of which appear in the requested preference sequence.
    pub const fn fallback_rank(self) -> u8 {
        match self {
            Self::Fifo => 0,
            Self::FifoRelaxed => 1,
            Self::Mailbox => 2,
            Self::Immediate => 3,
        }
    }

    /// Every present mode in declaration order (used by exhaustive tests).
    pub const ALL: [Self; 4] = [
        Self::Mailbox,
        Self::FifoRelaxed,
        Self::Fifo,
        Self::Immediate,
    ];
}

/// What the renderer optimizes for when picking a present mode.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PresentPreference {
    /// Prefer the newest frame; tearing is acceptable.
    LowLatency,
    /// Balanced latency and smoothness.
    Balanced,
    /// Prefer vsync and no tearing.
    TearFree,
}

impl PresentPreference {
    /// Candidate present modes in strict priority order.
    /// Every sequence contains `Fifo`, the conformant fallback; it is *last*
    /// unless it is also the preferred mode (TearFree puts it first).
    pub const fn sequence(self) -> &'static [PresentMode] {
        match self {
            Self::LowLatency => &[
                PresentMode::Mailbox,
                PresentMode::Immediate,
                PresentMode::FifoRelaxed,
                PresentMode::Fifo,
            ],
            Self::Balanced => &[
                PresentMode::FifoRelaxed,
                PresentMode::Mailbox,
                PresentMode::Immediate,
                PresentMode::Fifo,
            ],
            Self::TearFree => &[
                PresentMode::Fifo,
                PresentMode::FifoRelaxed,
                PresentMode::Mailbox,
                PresentMode::Immediate,
            ],
        }
    }
}

/// How the swapchain alpha channel is composited with the desktop.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum AlphaMode {
    /// Framebuffer alpha is ignored (opaque window).
    Opaque,
    /// Color values are premultiplied by alpha.
    PreMultiplied,
    /// Color values are not premultiplied by alpha.
    PostMultiplied,
    /// Platform decides; not deterministic across drivers.
    Inherit,
}

/// Stable alpha preference: `Inherit` is last because it is driver-dependent.
pub const ALPHA_PREFERENCE: [AlphaMode; 4] = [
    AlphaMode::Opaque,
    AlphaMode::PreMultiplied,
    AlphaMode::PostMultiplied,
    AlphaMode::Inherit,
];

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_preference_contains_the_conformant_fifo_fallback() {
        for pref in [
            PresentPreference::LowLatency,
            PresentPreference::Balanced,
            PresentPreference::TearFree,
        ] {
            let seq = pref.sequence();
            assert!(seq.contains(&PresentMode::Fifo));
            assert_eq!(seq.len(), 4);
        }
        assert_eq!(
            PresentPreference::LowLatency.sequence().last(),
            Some(&PresentMode::Fifo)
        );
        assert_eq!(
            PresentPreference::TearFree.sequence().first(),
            Some(&PresentMode::Fifo)
        );
    }

    #[test]
    fn fallback_rank_prefers_fifo() {
        assert_eq!(PresentMode::Fifo.fallback_rank(), 0);
        assert!(PresentMode::Fifo.fallback_rank() < PresentMode::Mailbox.fallback_rank());
        assert!(ALPHA_PREFERENCE.first() == Some(&AlphaMode::Opaque));
    }
}
