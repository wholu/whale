//! Optional thin wrapper around the offline-cached `rapier2d` 0.36 crate.
//!
//! Spec: expose the same small [`super`] API (gravity, rigid bodies, fixed
//! timestep stepping, snapshots) over Rapier's high-level `PhysicsWorld`.
//! Determinism is requested via the `enhanced-determinism` crate feature, which
//! forces a software `libm` for transcendentals. The `parallel` feature is
//! intentionally off: stepping stays single-threaded and reproducible; callers
//! can still step independent `RapierWorld`s concurrently with scoped threads
//! (the wrapper is `Send + Sync`).
//!
//! Provenance: written against `rapier2d` 0.36.1 `PhysicsWorld` API, which is
//! present in the offline registry cache. Feature-gated because a weak build
//! machine should not pay for nalgebra/parry unless this backend is requested.

use rapier2d::prelude::{
    ColliderBuilder, PhysicsWorld, RigidBodyBuilder, RigidBodyHandle, Vector,
};

use super::{BodyState, RigidBody, Shape, Vec2};

/// A Rapier-backed world with a deterministic, fixed-timestep façade.
pub struct RapierWorld {
    world: PhysicsWorld,
    handles: Vec<RigidBodyHandle>,
    dt: f64,
}

impl std::fmt::Debug for RapierWorld {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("RapierWorld")
            .field("dt", &self.dt)
            .field("bodies", &self.handles.len())
            .finish()
    }
}

impl RapierWorld {
    /// Create a Rapier world with the given fixed timestep and gravity.
    pub fn new(dt: f64, gravity: Vec2) -> Self {
        assert!(dt.is_finite() && dt > 0.0, "dt must be finite and positive");
        assert!(gravity.is_finite(), "gravity must be finite");
        let mut world = PhysicsWorld::new();
        world.integration_parameters.dt = dt as f32;
        world.gravity = Vector::new(gravity.x as f32, gravity.y as f32);
        Self {
            world,
            handles: Vec::new(),
            dt,
        }
    }

    /// The configured fixed timestep.
    pub fn dt(&self) -> f64 {
        self.dt
    }

    /// Add a body (and its collider) and return its stable index.
    pub fn add_body(&mut self, body: RigidBody) -> usize {
        assert!(body.shape.is_valid(), "body shape must be valid");
        let builder = match body.kind {
            super::BodyKind::Dynamic => RigidBodyBuilder::dynamic(),
            super::BodyKind::Fixed => RigidBodyBuilder::fixed(),
        }
        .translation(Vector::new(body.position.x as f32, body.position.y as f32))
        .linvel(Vector::new(body.velocity.x as f32, body.velocity.y as f32));

        let collider = match body.shape {
            Shape::Circle { radius } => ColliderBuilder::ball(radius as f32),
            Shape::Box { hx, hy } => ColliderBuilder::cuboid(hx as f32, hy as f32),
        };

        let (handle, _) = self.world.insert(builder, collider);
        let index = self.handles.len();
        self.handles.push(handle);
        index
    }

    /// Number of bodies.
    pub fn len(&self) -> usize {
        self.handles.len()
    }

    /// Whether the world is empty.
    pub fn is_empty(&self) -> bool {
        self.handles.is_empty()
    }

    /// Advance one fixed timestep.
    pub fn step(&mut self) {
        self.world.step();
    }

    /// Advance `n` steps.
    pub fn step_n(&mut self, n: u32) {
        for _ in 0..n {
            self.step();
        }
    }

    /// Snapshot of body poses/velocities in insertion order.
    pub fn snapshot(&self) -> Vec<BodyState> {
        self.handles
            .iter()
            .map(|&h| {
                let body = &self.world.bodies[h];
                let p = body.translation();
                let v = body.linvel();
                BodyState {
                    position: Vec2::new(p.x as f64, p.y as f64),
                    velocity: Vec2::new(v.x as f64, v.y as f64),
                }
            })
            .collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::physics::BodyKind;

    fn sample() -> RapierWorld {
        let mut world = RapierWorld::new(1.0 / 60.0, Vec2::new(0.0, -9.81));
        world.add_body(RigidBody {
            kind: BodyKind::Fixed,
            shape: Shape::Box { hx: 10.0, hy: 0.5 },
            position: Vec2::new(0.0, 0.0),
            velocity: Vec2::ZERO,
            inv_mass: 0.0,
            restitution: 0.0,
        });
        world.add_body(RigidBody::dynamic(
            Shape::Circle { radius: 0.5 },
            Vec2::new(0.0, 3.0),
        ));
        world
    }

    fn bits(snapshot: &[BodyState]) -> Vec<[u64; 4]> {
        snapshot
            .iter()
            .map(|s| {
                let p = s.position.to_bits();
                let v = s.velocity.to_bits();
                [p[0], p[1], v[0], v[1]]
            })
            .collect()
    }

    #[test]
    fn rapier_same_input_bit_identical() {
        let mut a = sample();
        let mut b = sample();
        a.step_n(180);
        b.step_n(180);
        assert_eq!(bits(&a.snapshot()), bits(&b.snapshot()));
    }

    #[test]
    fn rapier_gravity_falls_then_rests_on_ground() {
        let mut world = sample();
        world.step_n(180);
        let y = world.snapshot()[1].position.y;
        assert!(y > 0.7 && y < 1.3, "ball settled at y={y}");
    }
}
