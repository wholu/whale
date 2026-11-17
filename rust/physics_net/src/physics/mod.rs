//! Minimal, Rapier-flavoured rigid-body API shared by both physics backends.
//!
//! The types here mirror the small subset of Rapier concepts the engine needs:
//! a [`RigidBody`] (dynamic or fixed), a [`Shape`] (circle or axis-aligned box),
//! gravity, and a `World` you `step()` with a fixed timestep. The deterministic
//! implementation lives in [`deterministic`]; the optional Rapier wrapper lives
//! in [`rapier_backend`] (feature `rapier`).

pub mod deterministic;
#[cfg(feature = "rapier")]
pub mod rapier_backend;

pub use deterministic::DeterministicWorld;

/// A 2D vector used for positions, velocities, gravity and impulses.
///
/// Laid out as two `f64`s so it is `Copy`, `Send`/`Sync`, and trivially
/// comparable bit-for-bit via [`Vec2::to_bits`].
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Vec2 {
    /// X component.
    pub x: f64,
    /// Y component.
    pub y: f64,
}

impl Vec2 {
    /// Construct a vector.
    pub const fn new(x: f64, y: f64) -> Self {
        Self { x, y }
    }

    /// The zero vector.
    pub const ZERO: Self = Self::new(0.0, 0.0);

    /// Componentwise sum.
    pub fn add(self, o: Self) -> Self {
        Self::new(self.x + o.x, self.y + o.y)
    }

    /// Componentwise difference.
    pub fn sub(self, o: Self) -> Self {
        Self::new(self.x - o.x, self.y - o.y)
    }

    /// Scale by a scalar.
    pub fn scale(self, s: f64) -> Self {
        Self::new(self.x * s, self.y * s)
    }

    /// Dot product.
    pub fn dot(self, o: Self) -> f64 {
        self.x * o.x + self.y * o.y
    }

    /// Squared Euclidean length.
    pub fn length_sq(self) -> f64 {
        self.dot(self)
    }

    /// Euclidean length.
    pub fn length(self) -> f64 {
        self.length_sq().sqrt()
    }

    /// Exact IEEE-754 bit representation, used for determinism assertions.
    pub fn to_bits(self) -> [u64; 2] {
        [self.x.to_bits(), self.y.to_bits()]
    }

    /// True when both components are finite (no NaN / infinity).
    pub fn is_finite(self) -> bool {
        self.x.is_finite() && self.y.is_finite()
    }
}

/// Whether a body is simulated or static.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BodyKind {
    /// Integrated by gravity and collision impulses.
    Dynamic,
    /// Immovable; still participates in collisions.
    Fixed,
}

/// Collision shape of a body (no rotation, point-mass-like dynamics).
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Shape {
    /// A circle with the given radius.
    Circle {
        /// Circle radius (must be > 0).
        radius: f64,
    },
    /// An axis-aligned box with the given half-extents.
    Box {
        /// Half-width on X (must be > 0).
        hx: f64,
        /// Half-height on Y (must be > 0).
        hy: f64,
    },
}

impl Shape {
    /// Radius of a bounding circle, used by the broadphase.
    pub fn bounding_radius(&self) -> f64 {
        match *self {
            Shape::Circle { radius } => radius,
            Shape::Box { hx, hy } => hx.hypot(hy),
        }
    }

    /// Whether the shape has finite, positive extents.
    pub fn is_valid(&self) -> bool {
        match *self {
            Shape::Circle { radius } => radius.is_finite() && radius > 0.0,
            Shape::Box { hx, hy } => hx.is_finite() && hy.is_finite() && hx > 0.0 && hy > 0.0,
        }
    }
}

impl Default for Shape {
    fn default() -> Self {
        Shape::Circle { radius: 0.5 }
    }
}

/// A single rigid body: pose, motion, mass and collision properties.
#[derive(Clone, Debug)]
pub struct RigidBody {
    /// Dynamic or fixed.
    pub kind: BodyKind,
    /// Collision shape.
    pub shape: Shape,
    /// World-space centre.
    pub position: Vec2,
    /// Linear velocity in units/second.
    pub velocity: Vec2,
    /// Inverse mass (0.0 for fixed bodies).
    pub inv_mass: f64,
    /// Coefficient of restitution in `[0, 1]`.
    pub restitution: f64,
}

impl RigidBody {
    /// Build a dynamic body with mass 1 and restitution 0.
    pub fn dynamic(shape: Shape, position: Vec2) -> Self {
        Self {
            kind: BodyKind::Dynamic,
            shape,
            position,
            velocity: Vec2::ZERO,
            inv_mass: 1.0,
            restitution: 0.0,
        }
    }

    /// Build a fixed (immovable) body.
    pub fn fixed(shape: Shape, position: Vec2) -> Self {
        Self {
            kind: BodyKind::Fixed,
            shape,
            position,
            velocity: Vec2::ZERO,
            inv_mass: 0.0,
            restitution: 0.0,
        }
    }

    /// Override the inverse mass (0 makes it fixed for resolution purposes).
    pub fn with_inv_mass(mut self, inv_mass: f64) -> Self {
        self.inv_mass = inv_mass.max(0.0);
        self
    }

    /// Override the restitution, clamped to `[0, 1]`.
    pub fn with_restitution(mut self, restitution: f64) -> Self {
        self.restitution = restitution.clamp(0.0, 1.0);
        self
    }

    /// Override the initial velocity.
    pub fn with_velocity(mut self, velocity: Vec2) -> Self {
        self.velocity = velocity;
        self
    }
}

/// A broadphase candidate that produced an actual contact this step.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Contact {
    /// Body index of the first participant.
    pub a: usize,
    /// Body index of the second participant.
    pub b: usize,
}

/// A compact, value-type view of a body used in network snapshots.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct BodyState {
    /// World-space centre.
    pub position: Vec2,
    /// Linear velocity.
    pub velocity: Vec2,
}
