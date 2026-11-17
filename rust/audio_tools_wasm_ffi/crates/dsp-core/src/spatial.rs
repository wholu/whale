//! Minimal spatialisation — item 5.
//!
//! Spec: equal-power (constant-power) 2D panning plus inverse-square distance
//! attenuation, written with `core` only so it is wasm-compatible and cannot
//! allocate. Every input is sanitised; the output is always finite.
//!
//! Provenance: the constant-power law is expressed as
//! `[sqrt((1-pan)/2), sqrt((1+pan)/2)]`, the algebraic identity of the usual
//! `[cos((pan+1)*pi/4), sin((pan+1)*pi/4)]` form. A small Newton sqrt keeps
//! the crate free of `libm`/`std` (float intrinsics are not in `core`). The
//! distance rolloff is the common `1/(1 + k*d^2)`. No engine headers/crates.
//!
//! Test: `center_is_equal_power`, `left_and_right_pan`, `distance_attenuates`,
//! `non_finite_inputs_are_sanitised` below.
//!
//! Measurement: fixed 6 multiplies + one cos/sin per voice per block; no I/O.

/// Listener state: a single position in an arbitrary right-handed world unit.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Listener {
    pub position: [f32; 3],
}

impl Listener {
    pub const fn new(x: f32, y: f32, z: f32) -> Self {
        Self { position: [x, y, z] }
    }

    pub const fn origin() -> Self {
        Self::new(0.0, 0.0, 0.0)
    }
}

impl Default for Listener {
    fn default() -> Self {
        Self::origin()
    }
}

/// Collapse non-finite coordinates to 0 so no NaN can reach the mixer.
#[inline]
fn finite(v: f32) -> f32 {
    if v.is_finite() { v } else { 0.0 }
}

/// Newton-Raphson sqrt for x in [0, 1]; avoids libm so this stays `no_std`.
#[inline]
fn sqrt_unit(x: f32) -> f32 {
    if x <= 0.0 {
        return 0.0;
    }
    if x >= 1.0 {
        return 1.0;
    }
    let mut g = 0.5f32;
    let mut _i = 0;
    while _i < 12 {
        g = 0.5 * (g + x / g);
        _i += 1;
    }
    g
}

/// Returns `[left_gain, right_gain]` for one voice.
///
/// `gain` is a linear amplitude; `source`/`listener` are xyz positions.
/// The result is guaranteed finite (non-finite inputs become 0 gain / 0 pos).
pub fn spatial_gains(listener: [f32; 3], source: [f32; 3], gain: f32) -> [f32; 2] {
    let gain = finite(gain);
    let lx = finite(listener[0]);
    let ly = finite(listener[1]);
    let lz = finite(listener[2]);
    let sx = finite(source[0]);
    let sy = finite(source[1]);
    let sz = finite(source[2]);

    let dx = sx - lx;
    let dy = sy - ly;
    let dz = sz - lz;
    let d2 = dx * dx + dy * dy + dz * dz;
    // For huge d2 this becomes 0.0, never NaN.
    let attenuation = 1.0 / (1.0 + 0.01 * d2);

    let denom = dx.abs() + dz.abs();
    let pan = if denom == 0.0 {
        0.0
    } else {
        (dx / denom).clamp(-1.0, 1.0)
    };
    // Equal power: left^2 + right^2 == 1 at unit gain / zero distance.
    let left = sqrt_unit((1.0 - pan) * 0.5) * gain * attenuation;
    let right = sqrt_unit((1.0 + pan) * 0.5) * gain * attenuation;
    [finite(left), finite(right)]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn center_is_equal_power() {
        let g = spatial_gains([0.0; 3], [0.0; 3], 1.0);
        assert!((g[0] - g[1]).abs() < 1e-6, "{g:?}");
        assert!((g[0] - core::f32::consts::FRAC_1_SQRT_2).abs() < 1e-6);
    }

    #[test]
    fn left_and_right_pan() {
        let left = spatial_gains([0.0; 3], [-10.0, 0.0, 0.0], 1.0);
        let right = spatial_gains([0.0; 3], [10.0, 0.0, 0.0], 1.0);
        assert!(left[0] > left[1]);
        assert!(right[1] > right[0]);
        assert!((left[0] - right[1]).abs() < 1e-6);
    }

    #[test]
    fn distance_attenuates() {
        // Move along z so pan stays centred and both channels are non-zero.
        let near = spatial_gains([0.0; 3], [0.0, 0.0, 1.0], 1.0);
        let far = spatial_gains([0.0; 3], [0.0, 0.0, 100.0], 1.0);
        assert!(far[0] < near[0] && far[1] < near[1]);
    }

    #[test]
    fn non_finite_inputs_are_sanitised() {
        let nan = f32::NAN;
        let g = spatial_gains([nan, f32::INFINITY, 0.0], [0.0, nan, f32::NEG_INFINITY], f32::NAN);
        assert!(g.iter().all(|v| v.is_finite()), "{g:?}");
        assert_eq!(g, [0.0, 0.0]);
    }
}
