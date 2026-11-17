//! Behavior spec: concrete sample components/systems and a game-loop driver
//! that turns frame deltas into fixed simulation steps.
//! Provenance: original demo code; no code copied from `resources/`.

use crate::component::Component;
use crate::entity::Entity;
use crate::timestep::FixedTimestep;
use crate::world::World;

/// Sample transform component.
#[derive(Copy, Clone, Debug, Default, PartialEq)]
pub struct Position {
    pub x: f64,
    pub y: f64,
}
impl Component for Position {}

/// Sample velocity component.
#[derive(Copy, Clone, Debug, Default, PartialEq)]
pub struct Velocity {
    pub x: f64,
    pub y: f64,
}
impl Component for Velocity {}

/// Parallel system: integrate positions using velocities.
/// Uses the two-component parallel iterator, so all workers read `Velocity`
/// immutably and write disjoint `Position` elements.
pub fn integrate(world: &mut World, dt: f64) {
    world.par_for_each2::<Position, Velocity, _>(|p, v| {
        p.x += v.x * dt;
        p.y += v.y * dt;
    });
}

/// Parallel single-component system: wrap positions into `[-extent, extent)`.
pub fn wrap(world: &mut World, extent: f64) {
    world.par_for_each::<Position, _>(|p| {
        if p.x >= extent {
            p.x -= 2.0 * extent;
        } else if p.x < -extent {
            p.x += 2.0 * extent;
        }
    });
}

/// Example game loop: owns the world and the fixed-rate clock.
pub struct Simulation {
    pub world: World,
    pub clock: FixedTimestep,
    pub frames: u64,
    pub steps: u64,
}

impl Simulation {
    pub fn new(hz: u32) -> Self {
        Self {
            world: World::new(),
            clock: FixedTimestep::new(hz),
            frames: 0,
            steps: 0,
        }
    }

    pub fn spawn_particle(&mut self, x: f64, y: f64, vx: f64, vy: f64) -> Entity {
        let entity = self.world.spawn();
        self.world.insert(entity, Position { x, y });
        self.world.insert(entity, Velocity { x: vx, y: vy });
        entity
    }

    /// Advance one rendered frame by `frame_delta` seconds; returns step count.
    pub fn tick(&mut self, frame_delta: f64) -> u32 {
        self.frames += 1;
        let clock = &mut self.clock;
        let world = &mut self.world;
        let steps = clock.advance(frame_delta, |dt| integrate(world, dt));
        self.steps += u64::from(steps);
        steps
    }
}

#[cfg(test)]
mod tests {
    use super::{Position, Simulation, Velocity};

    #[test]
    fn simulation_advances_by_fixed_steps() {
        let mut sim = Simulation::new(60);
        let e = sim.spawn_particle(0.0, 0.0, 1.0, 2.0);
        // Two render frames of 1/60 s each => two integration steps.
        sim.tick(1.0 / 60.0);
        sim.tick(1.0 / 60.0);
        assert_eq!(sim.steps, 2);
        let p = sim.world.get::<Position>(e).unwrap();
        assert!((p.x - 2.0 / 60.0).abs() < 1e-9);
        assert!((p.y - 4.0 / 60.0).abs() < 1e-9);
        assert_eq!(
            sim.world.get::<Velocity>(e),
            Some(&Velocity { x: 1.0, y: 2.0 })
        );
    }
}
