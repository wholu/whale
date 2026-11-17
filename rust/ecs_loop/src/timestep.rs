//! Behavior spec: fixed-timestep accumulator. Render deltas are converted into
//! a whole number of equal simulation steps; very long frames are clamped so a
//! stalled frame cannot trigger an unbounded catch-up loop ("spiral of death").
//! Provenance: original implementation based on the standard accumulator pattern.

/// Fixed-rate simulation clock.
#[derive(Debug, Clone)]
pub struct FixedTimestep {
    step: f64,
    accumulator: f64,
    max_steps_per_frame: u32,
    max_frame: f64,
}

impl FixedTimestep {
    /// `hz` = simulation steps per second (e.g. 60).
    pub fn new(hz: u32) -> Self {
        assert!(hz > 0, "fixed timestep frequency must be positive");
        let step = 1.0 / f64::from(hz);
        Self {
            step,
            accumulator: 0.0,
            max_steps_per_frame: 5,
            max_frame: step * 5.0,
        }
    }

    pub fn step_seconds(&self) -> f64 {
        self.step
    }

    /// Fraction (in `[0, 1)`) of a step left in the accumulator; use it to
    /// interpolate render state between the last two simulation states.
    pub fn alpha(&self) -> f64 {
        (self.accumulator / self.step).clamp(0.0, 0.999_999)
    }

    /// Consume `frame_delta` seconds, calling `update(dt)` once per fixed step.
    /// Returns the number of steps executed this frame.
    pub fn advance<F>(&mut self, frame_delta: f64, mut update: F) -> u32
    where
        F: FnMut(f64),
    {
        if !frame_delta.is_finite() || frame_delta <= 0.0 {
            return 0;
        }
        self.accumulator += frame_delta.min(self.max_frame);
        let mut steps = 0;
        while self.accumulator >= self.step && steps < self.max_steps_per_frame {
            update(self.step);
            self.accumulator -= self.step;
            steps += 1;
        }
        if steps == self.max_steps_per_frame {
            // Drop unrecoverable backlog rather than freezing the main thread.
            self.accumulator = 0.0;
        }
        steps
    }
}

#[cfg(test)]
mod tests {
    use super::FixedTimestep;

    #[test]
    fn accumulator_produces_deterministic_step_counts() {
        // 10 Hz => 0.1 s per step. Choose fractions that avoid fp ties.
        let mut clock = FixedTimestep::new(10);
        let mut seen = Vec::new();
        let counts: Vec<u32> = [0.05_f64, 0.05, 0.1, 0.25]
            .into_iter()
            .map(|frame| clock.advance(frame, |dt| seen.push(dt)))
            .collect();
        assert_eq!(counts, vec![0, 1, 1, 2]);
        assert_eq!(seen.len(), 4);
        assert!(seen.iter().all(|dt| (*dt - 0.1).abs() < 1e-12));
        assert!((0.0..1.0).contains(&clock.alpha()));
    }

    #[test]
    fn clamps_spiral_of_death() {
        let mut clock = FixedTimestep::new(60);
        let mut steps = 0;
        let ran = clock.advance(10.0, |_| steps += 1);
        assert_eq!(ran, clock.max_steps_per_frame);
        assert_eq!(steps, clock.max_steps_per_frame);
        assert_eq!(clock.alpha(), 0.0); // backlog dropped
    }

    #[test]
    fn ignores_invalid_deltas() {
        let mut clock = FixedTimestep::new(60);
        let mut called = false;
        assert_eq!(clock.advance(0.0, |_| called = true), 0);
        assert_eq!(clock.advance(-1.0, |_| called = true), 0);
        assert_eq!(clock.advance(f64::NAN, |_| called = true), 0);
        assert!(!called);
    }
}
