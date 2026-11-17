//! Fixed-capacity realtime mixer — item 5.
//!
//! Spec: `process()` mixes at most MAX_VOICES voices into at most
//! MAX_BLOCK_FRAMES frames per call. The process path is allocation-free by
//! construction: only fixed arrays, caller-owned slices and scalar maths are
//! touched (no `Vec`/`Box`/`String`/formatting/lazy statics). Create/configure
//! may allocate at a higher level; the audio callback itself never does.
//!
//! Provenance: the fixed-capacity, status-code-at-the-edge design mirrors
//! `engine/safety/src/lib.rs` in this repository; panning/attenuation comes
//! from `crate::spatial`; NaN/Inf are treated as silence at the voice and
//! output stages so the downstream f32 pipeline is always finite.
//!
//! Test: unit tests below (finite mixing, determinism, block caps, end of
//! stream) plus a counting-global-allocator integration test in the FFI crate.
//!
//! Measurement: per process call the work is bounded by
//! MAX_VOICES * MAX_BLOCK_FRAMES = 16 * 128 = 2048 sample steps; see README.md.

use crate::spatial::{self, Listener};

pub const MAX_VOICES: usize = 16;
pub const MAX_BLOCK_FRAMES: usize = 128;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MixerError {
    VoiceOutOfRange,
}

#[derive(Clone, Copy)]
struct Voice {
    active: bool,
    gain: f32,
    position: [f32; 3],
    /// Borrowed caller memory. The caller must keep it alive and unmoved
    /// while the voice is active; no copy is made (realtime-friendly).
    src: *const f32,
    src_len: usize,
    phase: usize,
    looping: bool,
}

impl Voice {
    const fn new() -> Self {
        Self {
            active: false,
            gain: 0.0,
            position: [0.0; 3],
            src: core::ptr::null(),
            src_len: 0,
            phase: 0,
            looping: false,
        }
    }
}

#[inline]
fn finite_or_zero(v: f32) -> f32 {
    if v.is_finite() { v } else { 0.0 }
}

/// Realtime mixer. Fixed size; safe to place on the stack or in engine memory.
pub struct Mixer {
    voices: [Voice; MAX_VOICES],
    listener: Listener,
}

impl Mixer {
    /// Construct an empty mixer. This is the only place an array of voices is
    /// created; it is a stack copy, not a heap allocation.
    pub fn new() -> Self {
        Self {
            voices: [Voice::new(); MAX_VOICES],
            listener: Listener::origin(),
        }
    }

    fn voice_mut(&mut self, index: usize) -> Result<&mut Voice, MixerError> {
        self.voices.get_mut(index).ok_or(MixerError::VoiceOutOfRange)
    }

    pub fn set_listener(&mut self, x: f32, y: f32, z: f32) {
        self.listener = Listener::new(finite_or_zero(x), finite_or_zero(y), finite_or_zero(z));
    }

    /// Set a linear gain, clamped to [0, 4]; non-finite becomes 0 (silence).
    pub fn set_gain(&mut self, index: usize, gain: f32) -> Result<(), MixerError> {
        let g = if gain.is_finite() { gain.clamp(0.0, 4.0) } else { 0.0 };
        self.voice_mut(index)?.gain = g;
        Ok(())
    }

    pub fn set_position(&mut self, index: usize, x: f32, y: f32, z: f32) -> Result<(), MixerError> {
        let v = self.voice_mut(index)?;
        v.position = [finite_or_zero(x), finite_or_zero(y), finite_or_zero(z)];
        Ok(())
    }

    /// Borrow a caller-owned mono sample buffer. Empty slices are accepted as
    /// silence. Caller must not move/free `src` while the voice is active.
    pub fn set_source(&mut self, index: usize, src: &[f32], looping: bool) -> Result<(), MixerError> {
        let v = self.voice_mut(index)?;
        v.src = src.as_ptr();
        v.src_len = src.len();
        v.phase = 0;
        v.looping = looping;
        Ok(())
    }

    pub fn set_active(&mut self, index: usize, active: bool) -> Result<(), MixerError> {
        self.voice_mut(index)?.active = active;
        Ok(())
    }

    pub fn is_active(&self, index: usize) -> bool {
        self.voices.get(index).map(|v| v.active).unwrap_or(false)
    }

    pub fn active_count(&self) -> usize {
        self.voices.iter().filter(|v| v.active).count()
    }

    /// Mix into `left`/`right`. Returns the number of frames written.
    /// Longer inputs are capped at MAX_BLOCK_FRAMES; shorter inputs are
    /// truncated to the common length. Outputs are always finite.
    pub fn process(&mut self, left: &mut [f32], right: &mut [f32]) -> usize {
        let frames = left.len().min(right.len()).min(MAX_BLOCK_FRAMES);
        left[..frames].fill(0.0);
        right[..frames].fill(0.0);

        for voice in self.voices.iter_mut() {
            if !voice.active || voice.src.is_null() || voice.src_len == 0 {
                continue;
            }
            let gains = spatial::spatial_gains(self.listener.position, voice.position, voice.gain);
            // SAFETY: set_source is given a slice whose storage outlives the
            // active voice (documented caller contract). src_len is its len.
            let source = unsafe { core::slice::from_raw_parts(voice.src, voice.src_len) };
            for i in 0..frames {
                let raw = if voice.phase < voice.src_len {
                    source[voice.phase]
                } else {
                    0.0
                };
                let sample = finite_or_zero(raw);
                if voice.phase < voice.src_len {
                    voice.phase = if voice.looping {
                        (voice.phase + 1) % voice.src_len
                    } else {
                        voice.phase + 1
                    };
                } else if voice.looping {
                    voice.phase = 0;
                }
                left[i] += sample * gains[0];
                right[i] += sample * gains[1];
            }
            if !voice.looping && voice.phase >= voice.src_len {
                voice.active = false;
            }
        }

        // Belt-and-braces: even a pathological accumulation cannot leak NaN/Inf.
        for i in 0..frames {
            if !left[i].is_finite() {
                left[i] = 0.0;
            }
            if !right[i].is_finite() {
                right[i] = 0.0;
            }
        }
        frames
    }
}

impl Default for Mixer {
    fn default() -> Self {
        Self::new()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const EPS: f32 = 1e-6;

    #[test]
    fn known_signal_is_deterministic() {
        let src = [1.0f32, -1.0, 0.5, -0.5];
        let mut m = Mixer::new();
        m.set_source(0, &src, true).unwrap();
        m.set_position(0, 0.0, 0.0, 0.0).unwrap();
        m.set_gain(0, 1.0).unwrap();
        m.set_active(0, true).unwrap();
        let mut l = [0.0f32; 4];
        let mut r = [0.0f32; 4];
        assert_eq!(m.process(&mut l, &mut r), 4);
        let expected = core::f32::consts::FRAC_1_SQRT_2;
        assert!((l[0] - expected).abs() < EPS && (r[0] - expected).abs() < EPS);
        assert!((l[1] + expected).abs() < EPS && (r[1] + expected).abs() < EPS);
        assert!((l[2] - expected * 0.5).abs() < EPS);
    }

    #[test]
    fn mixing_is_finite_with_hostile_inputs() {
        let nan_src = [f32::NAN, f32::INFINITY, 1.0, f32::NEG_INFINITY];
        let mut m = Mixer::new();
        m.set_source(0, &nan_src, true).unwrap();
        m.set_gain(0, f32::NAN).unwrap(); // -> 0
        m.set_position(0, f32::INFINITY, f32::NAN, 0.0).unwrap();
        m.set_active(0, true).unwrap();

        let ok_src = [0.25f32; 4];
        m.set_source(1, &ok_src, true).unwrap();
        m.set_gain(1, f32::INFINITY).unwrap();
        m.set_active(1, true).unwrap();

        let mut l = [0.0f32; 4];
        let mut r = [0.0f32; 4];
        m.process(&mut l, &mut r);
        assert!(l.iter().chain(r.iter()).all(|v| v.is_finite()));
    }

    #[test]
    fn block_cap_and_length_mismatch() {
        let src = [1.0f32; 4];
        let mut m = Mixer::new();
        m.set_source(0, &src, true).unwrap();
        m.set_gain(0, 1.0).unwrap();
        m.set_active(0, true).unwrap();

        let mut l = [9.0f32; 300];
        let mut r = [9.0f32; 300];
        assert_eq!(m.process(&mut l, &mut r), MAX_BLOCK_FRAMES);
        assert!(l[MAX_BLOCK_FRAMES..].iter().all(|v| *v == 9.0));

        let mut short = [0.0f32; 2];
        let mut long = [0.0f32; 64];
        assert_eq!(m.process(&mut short, &mut long), 2);
    }

    #[test]
    fn non_looping_voice_stops_at_end() {
        let src = [1.0f32, 2.0];
        let mut m = Mixer::new();
        m.set_source(0, &src, false).unwrap();
        m.set_gain(0, 1.0).unwrap();
        m.set_active(0, true).unwrap();
        assert_eq!(m.active_count(), 1);
        let mut l = [0.0f32; 8];
        let mut r = [0.0f32; 8];
        m.process(&mut l, &mut r);
        assert_eq!(m.active_count(), 0);
        assert_eq!(l[0], r[0]);
        assert!(l[2..].iter().all(|v| *v == 0.0));
    }

    #[test]
    fn out_of_range_voice_is_rejected() {
        let mut m = Mixer::new();
        assert_eq!(m.set_gain(MAX_VOICES, 1.0), Err(MixerError::VoiceOutOfRange));
        assert!(!m.is_active(MAX_VOICES));
    }
}
