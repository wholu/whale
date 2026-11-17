//! Determinism & thread-safety tests for the physics core.
//!
//! Measurement: all tests run with `cargo test --parallel 2` on the package.
//! They assert equality on the raw IEEE-754 bits of every simulated value.

use whale_physics_net::physics::deterministic::step_many;
use whale_physics_net::physics::{BodyState, RigidBody, Shape, Vec2, DeterministicWorld};

fn build_world() -> DeterministicWorld {
    let mut world = DeterministicWorld::new(1.0 / 60.0, Vec2::new(0.0, -9.81))
        .with_cell_size(1.5)
        .with_linear_damping(0.01);

    // A fixed ground and a small pile of dynamic bodies that will collide.
    world.add_body(RigidBody::fixed(
        Shape::Box { hx: 20.0, hy: 0.5 },
        Vec2::new(0.0, 0.0),
    ));
    for i in 0..12 {
        let x = (i as f64 - 6.0) * 0.9;
        let body = RigidBody::dynamic(
            if i % 2 == 0 {
                Shape::Circle { radius: 0.4 }
            } else {
                Shape::Box { hx: 0.35, hy: 0.35 }
            },
            Vec2::new(x, 2.0 + (i % 3) as f64 * 0.7),
        )
        .with_velocity(Vec2::new((i % 3) as f64 * 0.2 - 0.2, 0.0))
        .with_restitution(0.2);
        world.add_body(body);
    }
    world
}

fn snapshot_bits(snapshot: &[BodyState]) -> Vec<[u64; 4]> {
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
fn same_input_yields_bit_identical_output() {
    let mut a = build_world();
    let mut b = build_world();
    a.step_n(300);
    b.step_n(300);
    assert_eq!(a.tick(), 300);
    assert_eq!(snapshot_bits(&a.snapshot()), snapshot_bits(&b.snapshot()));
    // Contact ordering must also be deterministic.
    assert_eq!(a.contacts(), b.contacts());
}

#[test]
fn parallel_stepping_matches_sequential_bit_for_bit() {
    let mut worlds: Vec<DeterministicWorld> = (0..8).map(|_| build_world()).collect();
    let mut expected: Vec<DeterministicWorld> = (0..8).map(|_| build_world()).collect();

    for world in &mut expected {
        world.step_n(120);
    }
    for _ in 0..120 {
        step_many(&mut worlds);
    }

    for (parallel, seq) in worlds.iter().zip(expected.iter()) {
        assert_eq!(
            snapshot_bits(&parallel.snapshot()),
            snapshot_bits(&seq.snapshot())
        );
    }
}

#[test]
fn worlds_are_send_and_sync() {
    fn assert_send_sync<T: Send + Sync>() {}
    assert_send_sync::<DeterministicWorld>();
}

#[test]
fn different_gravity_produces_different_bits() {
    let mut a = build_world();
    let mut b = build_world();
    b.gravity = Vec2::new(0.0, -9.8);
    a.step_n(60);
    b.step_n(60);
    assert_ne!(snapshot_bits(&a.snapshot()), snapshot_bits(&b.snapshot()));
}
