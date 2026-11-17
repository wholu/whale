//! Dependency-free deterministic rigid-body core.
//!
//! Spec: semi-implicit (symplectic) Euler at a fixed timestep, a uniform-grid
//! broadphase and impulse-based collision resolution for circles and axis
//! aligned boxes. Every iteration order is sorted (body index / `BTreeMap` /
//! `BTreeSet`), so a given sequence of inputs yields bit-identical outputs.
//!
//! Provenance: written from scratch for this scaffold, modelling the small
//! subset of the Rapier API exposed in [`super`]; no third-party code used.

use std::collections::{BTreeMap, BTreeSet};

use super::{BodyState, Contact, RigidBody, Shape, Vec2};

/// Positional correction strength for penetration recovery.
const POSITION_CORRECTION: f64 = 0.8;
/// Allowed penetration left after correction (avoids jitter).
const PENETRATION_SLOP: f64 = 0.01;
/// Below this squared distance a centre is treated as coincident.
const EPS_SQ: f64 = 1e-18;

/// A deterministic 2D physics world. `Send + Sync` by construction.
#[derive(Clone, Debug)]
pub struct DeterministicWorld {
    /// Fixed simulation timestep in seconds.
    pub dt: f64,
    /// Constant acceleration applied to dynamic bodies.
    pub gravity: Vec2,
    /// Uniform-grid cell size used by the broadphase.
    pub cell_size: f64,
    /// Per-second linear velocity damping, in `[0, 1)`.
    pub linear_damping: f64,
    /// Velocity magnitude clamp used to keep the simulation bounded.
    pub max_speed: f64,

    bodies: Vec<RigidBody>,
    contacts: Vec<Contact>,
    tick: u64,
}

impl DeterministicWorld {
    /// Create a world. Panics on a non-positive/non-finite `dt` or a non-finite
    /// gravity vector — invalid configuration should fail loudly, not silently.
    pub fn new(dt: f64, gravity: Vec2) -> Self {
        assert!(dt.is_finite() && dt > 0.0, "dt must be finite and positive");
        assert!(gravity.is_finite(), "gravity must be finite");
        Self {
            dt,
            gravity,
            cell_size: 2.0,
            linear_damping: 0.0,
            max_speed: 1_000.0,
            bodies: Vec::new(),
            contacts: Vec::new(),
            tick: 0,
        }
    }

    /// Override the broadphase cell size (must be finite and positive).
    pub fn with_cell_size(mut self, cell_size: f64) -> Self {
        assert!(
            cell_size.is_finite() && cell_size > 0.0,
            "cell_size must be finite and positive"
        );
        self.cell_size = cell_size;
        self
    }

    /// Override linear damping (clamped to `[0, 1)`).
    pub fn with_linear_damping(mut self, damping: f64) -> Self {
        self.linear_damping = damping.clamp(0.0, 0.999_999);
        self
    }

    /// Add a body and return its stable index. Panics on invalid body data.
    pub fn add_body(&mut self, body: RigidBody) -> usize {
        assert!(body.shape.is_valid(), "body shape must be valid");
        assert!(body.position.is_finite(), "body position must be finite");
        assert!(body.velocity.is_finite(), "body velocity must be finite");
        assert!(
            body.inv_mass.is_finite() && body.inv_mass >= 0.0,
            "inv_mass must be finite and non-negative"
        );
        assert!(
            (0.0..=1.0).contains(&body.restitution),
            "restitution must be in [0, 1]"
        );
        let index = self.bodies.len();
        self.bodies.push(body);
        index
    }

    /// Number of bodies in the world.
    pub fn len(&self) -> usize {
        self.bodies.len()
    }

    /// Whether the world has no bodies.
    pub fn is_empty(&self) -> bool {
        self.bodies.is_empty()
    }

    /// Borrow a body by index.
    pub fn body(&self, index: usize) -> Option<&RigidBody> {
        self.bodies.get(index)
    }

    /// Borrow all bodies in insertion order.
    pub fn bodies(&self) -> &[RigidBody] {
        &self.bodies
    }

    /// Contacts produced by the most recent [`step`](Self::step).
    pub fn contacts(&self) -> &[Contact] {
        &self.contacts
    }

    /// Number of completed steps.
    pub fn tick(&self) -> u64 {
        self.tick
    }

    /// Advance the simulation by exactly one fixed timestep.
    pub fn step(&mut self) {
        self.tick += 1;
        self.integrate();
        let candidates = self.broadphase();
        let narrow = self.narrowphase(&candidates);
        self.resolve(&narrow);
    }

    /// Advance `n` steps.
    pub fn step_n(&mut self, n: u32) {
        for _ in 0..n {
            self.step();
        }
    }

    /// A value snapshot suitable for bit-level comparison or serialization.
    pub fn snapshot(&self) -> Vec<BodyState> {
        self.bodies
            .iter()
            .map(|b| BodyState {
                position: b.position,
                velocity: b.velocity,
            })
            .collect()
    }

    fn integrate(&mut self) {
        let dt = self.dt;
        let damp = (1.0 - self.linear_damping * dt).clamp(0.0, 1.0);
        for body in &mut self.bodies {
            if body.kind == super::BodyKind::Dynamic {
                let mut v = body.velocity.add(self.gravity.scale(dt)).scale(damp);
                v = clamp_speed(v, self.max_speed);
                body.velocity = v;
                body.position = body.position.add(v.scale(dt));
            }
        }
    }

    /// Uniform-grid broadphase. Bodies are inserted in index order into sorted
    /// cells; candidate pairs are deduplicated in a `BTreeSet`, giving a stable
    /// order independent of hash seeds or thread scheduling.
    fn broadphase(&self) -> Vec<(usize, usize)> {
        let mut cells: BTreeMap<(i64, i64), Vec<usize>> = BTreeMap::new();
        for (index, body) in self.bodies.iter().enumerate() {
            let r = body.shape.bounding_radius();
            let min_x = ((body.position.x - r) / self.cell_size).floor() as i64;
            let max_x = ((body.position.x + r) / self.cell_size).floor() as i64;
            let min_y = ((body.position.y - r) / self.cell_size).floor() as i64;
            let max_y = ((body.position.y + r) / self.cell_size).floor() as i64;
            for cx in min_x..=max_x {
                for cy in min_y..=max_y {
                    cells.entry((cx, cy)).or_default().push(index);
                }
            }
        }

        let mut pairs: BTreeSet<(usize, usize)> = BTreeSet::new();
        for indices in cells.values() {
            // `indices` is ascending because bodies were inserted in order.
            for (i, &a) in indices.iter().enumerate() {
                for &b in indices.iter().skip(i + 1) {
                    if a != b {
                        pairs.insert((a.min(b), a.max(b)));
                    }
                }
            }
        }
        pairs.into_iter().collect()
    }

    fn narrowphase(&self, candidates: &[(usize, usize)]) -> Vec<(usize, usize, Vec2, f64)> {
        let mut result = Vec::with_capacity(candidates.len());
        for &(a, b) in candidates {
            let ba = &self.bodies[a];
            let bb = &self.bodies[b];
            if ba.inv_mass == 0.0 && bb.inv_mass == 0.0 {
                continue;
            }
            if let Some((normal, penetration)) = collide(ba, bb) {
                result.push((a, b, normal, penetration));
            }
        }
        result
    }

    fn resolve(&mut self, narrow: &[(usize, usize, Vec2, f64)]) {
        self.contacts.clear();
        self.contacts.reserve(narrow.len());
        for &(a, b, normal, penetration) in narrow {
            let inv_a = self.bodies[a].inv_mass;
            let inv_b = self.bodies[b].inv_mass;
            let inv_sum = inv_a + inv_b;
            if inv_sum <= 0.0 {
                continue;
            }

            // Positional correction (split the penetration by inverse mass).
            let corr_len = (penetration - PENETRATION_SLOP).max(0.0) * POSITION_CORRECTION / inv_sum;
            let correction = normal.scale(corr_len);

            // Impulse along the contact normal, with restitution.
            let relative = self.bodies[b].velocity.sub(self.bodies[a].velocity);
            let vel_n = relative.dot(normal);
            let impulse = if vel_n < 0.0 {
                let e = self.bodies[a].restitution.min(self.bodies[b].restitution);
                normal.scale(-(1.0 + e) * vel_n / inv_sum)
            } else {
                Vec2::ZERO
            };

            // `a < b` is guaranteed by the BTreeSet in broadphase, so the two
            // mutable borrows can be split without any `unsafe`.
            let (left, right) = self.bodies.split_at_mut(b);
            let ba = &mut left[a];
            let bb = &mut right[0];
            ba.position = ba.position.sub(correction.scale(inv_a));
            bb.position = bb.position.add(correction.scale(inv_b));
            ba.velocity = clamp_speed(ba.velocity.sub(impulse.scale(inv_a)), self.max_speed);
            bb.velocity = clamp_speed(bb.velocity.add(impulse.scale(inv_b)), self.max_speed);

            self.contacts.push(Contact { a, b });
        }
    }
}

fn clamp_speed(v: Vec2, max_speed: f64) -> Vec2 {
    let speed = v.length();
    if speed > max_speed && speed > 0.0 {
        v.scale(max_speed / speed)
    } else {
        v
    }
}

/// Step several independent worlds concurrently using scoped standard threads.
///
/// Because each world is `Send` and they are mutably borrowed disjointly, there
/// is no shared mutable state; the result of each world is bit-identical to a
/// sequential `step()`. Panics in a worker are propagated to the caller.
pub fn step_many(worlds: &mut [DeterministicWorld]) {
    std::thread::scope(|scope| {
        let workers: Vec<_> = worlds.iter_mut().map(|w| scope.spawn(move || w.step())).collect();
        for worker in workers {
            worker.join().expect("parallel world step panicked");
        }
    });
}

/// Compute the contact normal (from `a` to `b`) and penetration depth.
fn collide(a: &RigidBody, b: &RigidBody) -> Option<(Vec2, f64)> {
    match (a.shape, b.shape) {
        (Shape::Circle { radius: ra }, Shape::Circle { radius: rb }) => {
            circle_circle(a.position, ra, b.position, rb)
        }
        (
            Shape::Box { hx: ahx, hy: ahy },
            Shape::Box { hx: bhx, hy: bhy },
        ) => aabb_aabb(a.position, ahx, ahy, b.position, bhx, bhy),
        (Shape::Circle { radius }, Shape::Box { hx, hy }) => {
            circle_aabb(a.position, radius, b.position, hx, hy)
        }
        (Shape::Box { hx, hy }, Shape::Circle { radius }) => {
            circle_aabb(b.position, radius, a.position, hx, hy)
                .map(|(normal, pen)| (normal.scale(-1.0), pen))
        }
    }
}

fn circle_circle(ca: Vec2, ra: f64, cb: Vec2, rb: f64) -> Option<(Vec2, f64)> {
    let delta = cb.sub(ca);
    let dist_sq = delta.length_sq();
    let r_sum = ra + rb;
    if dist_sq >= r_sum * r_sum {
        return None;
    }
    if dist_sq <= EPS_SQ {
        // Deterministic tie-break for exactly coincident centres.
        return Some((Vec2::new(1.0, 0.0), r_sum));
    }
    let dist = dist_sq.sqrt();
    Some((delta.scale(1.0 / dist), r_sum - dist))
}

fn aabb_aabb(ca: Vec2, ahx: f64, ahy: f64, cb: Vec2, bhx: f64, bhy: f64) -> Option<(Vec2, f64)> {
    let delta = cb.sub(ca);
    let overlap_x = (ahx + bhx) - delta.x.abs();
    let overlap_y = (ahy + bhy) - delta.y.abs();
    if overlap_x <= 0.0 || overlap_y <= 0.0 {
        return None;
    }
    if overlap_x <= overlap_y {
        let sx = if delta.x >= 0.0 { 1.0 } else { -1.0 };
        Some((Vec2::new(sx, 0.0), overlap_x))
    } else {
        let sy = if delta.y >= 0.0 { 1.0 } else { -1.0 };
        Some((Vec2::new(0.0, sy), overlap_y))
    }
}

/// Contact normal points from the circle toward the box.
fn circle_aabb(cc: Vec2, radius: f64, cb: Vec2, hx: f64, hy: f64) -> Option<(Vec2, f64)> {
    let min_x = cb.x - hx;
    let max_x = cb.x + hx;
    let min_y = cb.y - hy;
    let max_y = cb.y + hy;
    let closest = Vec2::new(
        cc.x.clamp(min_x, max_x),
        cc.y.clamp(min_y, max_y),
    );
    let from_box = cc.sub(closest);
    let dist_sq = from_box.length_sq();
    if dist_sq > radius * radius {
        return None;
    }
    if dist_sq > EPS_SQ {
        let dist = dist_sq.sqrt();
        // Normal from circle to box is opposite to (closest -> circle centre).
        Some((from_box.scale(-1.0 / dist), radius - dist))
    } else {
        // Circle centre inside the box: escape through the nearest face.
        let face_x = hx - (cc.x - cb.x).abs();
        let face_y = hy - (cc.y - cb.y).abs();
        if face_x <= face_y {
            let sx = if cc.x < cb.x { -1.0 } else { 1.0 };
            Some((Vec2::new(sx, 0.0), face_x + radius))
        } else {
            let sy = if cc.y < cb.y { -1.0 } else { 1.0 };
            Some((Vec2::new(0.0, sy), face_y + radius))
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_ball_resting_on_ground_does_not_sink() {
        let mut world = DeterministicWorld::new(1.0 / 60.0, Vec2::new(0.0, -9.81));
        world.add_body(RigidBody::fixed(Shape::Box { hx: 10.0, hy: 0.5 }, Vec2::new(0.0, 0.0)));
        world.add_body(RigidBody::dynamic(Shape::Circle { radius: 0.5 }, Vec2::new(0.0, 3.0)));
        world.step_n(240);
        // Ground top is at y=0.5; ball centre should settle near y=1.0.
        let y = world.body(1).unwrap().position.y;
        assert!(y > 0.8 && y < 1.2, "ball settled at y={y}");
        assert!(!world.contacts().is_empty(), "ground contact expected");
    }
}
