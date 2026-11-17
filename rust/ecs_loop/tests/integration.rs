//! Behavior spec: end-to-end checks for the ECS + fixed loop, including a
//! measured 100k-entity simulation and serial-vs-parallel equivalence.
//! Provenance: original tests; no fixtures or code copied from `resources/`.

use std::time::{Duration, Instant};

use whale_ecs_loop::demo::{Position, Simulation, Velocity, integrate};
use whale_ecs_loop::{Component, Entity, World};

fn build_world(n: usize) -> (World, Vec<Entity>) {
    let mut world = World::new();
    let mut handles = Vec::with_capacity(n);
    for i in 0..n {
        let entity = world.spawn();
        world.insert(
            entity,
            Position {
                x: i as f64 * 0.001,
                y: 0.0,
            },
        );
        world.insert(entity, Velocity { x: 1.0, y: 2.0 });
        handles.push(entity);
    }
    (world, handles)
}

#[derive(Copy, Clone, PartialEq, Debug)]
struct Counter(u64);
impl Component for Counter {}

#[test]
fn serial_and_parallel_single_component_agree() {
    const N: usize = 20_000;
    let mut serial = World::new();
    let mut parallel = World::new();
    let mut handles = Vec::with_capacity(N);
    for i in 0..N {
        let a = serial.spawn();
        let b = parallel.spawn();
        assert_eq!(a, b); // identical allocation sequence
        serial.insert(a, Counter(i as u64));
        parallel.insert(b, Counter(i as u64));
        handles.push(a);
    }
    for entity in &handles {
        serial.get_mut::<Counter>(*entity).unwrap().0 += 1;
    }
    parallel.par_for_each::<Counter, _>(|c| c.0 += 1);
    for entity in handles {
        assert_eq!(
            serial.get::<Counter>(entity),
            parallel.get::<Counter>(entity),
            "divergence for {entity:?}"
        );
    }
}

#[test]
fn serial_and_parallel_two_component_systems_agree() {
    const N: usize = 20_000;
    let dt = 1.0 / 60.0;
    let (mut serial, handles) = build_world(N);
    let (mut parallel, _) = build_world(N);

    if let Some(mut query) = serial.query_mut::<Position, Velocity>() {
        query.for_each(|_, p, v| {
            p.x += v.x * dt;
            p.y += v.y * dt;
        });
    }
    integrate(&mut parallel, dt);

    for entity in handles {
        assert_eq!(
            serial.get::<Position>(entity),
            parallel.get::<Position>(entity),
            "divergence for {entity:?}"
        );
    }
}

#[test]
fn parallel_iteration_respects_despawned_entities() {
    let mut world = World::new();
    let alive = world.spawn();
    let doomed = world.spawn();
    for e in [alive, doomed] {
        world.insert(e, Position { x: 1.0, y: 1.0 });
        world.insert(e, Velocity { x: 1.0, y: 1.0 });
    }
    assert!(world.despawn(doomed));
    integrate(&mut world, 1.0);
    assert_eq!(
        world.get::<Position>(alive),
        Some(&Position { x: 2.0, y: 2.0 })
    );
    assert_eq!(world.get::<Position>(doomed), None);
}

/// Measurement case: 100k particles, 2 simulated seconds at 60 Hz.
/// Prints throughput; assertions verify every entity was updated exactly once
/// per step (no lost parallel writes) without a flaky wall-clock threshold.
#[test]
fn benchmark_100k_entities_fixed_loop() {
    const N: usize = 100_000;
    const FRAMES: u32 = 120;

    let mut sim = Simulation::new(60);
    for _ in 0..N {
        sim.spawn_particle(0.0, 0.0, 1.0, 2.0);
    }
    assert_eq!(sim.world.entity_count(), N);
    assert_eq!(sim.world.count::<Position>(), N);
    assert_eq!(sim.world.count::<Velocity>(), N);

    let start = Instant::now();
    for _ in 0..FRAMES {
        assert_eq!(sim.tick(1.0 / 60.0), 1);
    }
    let elapsed = start.elapsed();
    assert_eq!(sim.steps, u64::from(FRAMES));

    let expected_x = f64::from(FRAMES) / 60.0;
    let expected_y = 2.0 * expected_x;
    if let Some(mut query) = sim.world.query_mut::<Position, Velocity>() {
        query.for_each(|_, p, v| {
            assert!(
                (p.x - expected_x).abs() < 1e-6,
                "x={} expected {}",
                p.x,
                expected_x
            );
            assert!(
                (p.y - expected_y).abs() < 1e-6,
                "y={} expected {}",
                p.y,
                expected_y
            );
            assert_eq!(*v, Velocity { x: 1.0, y: 2.0 });
        });
    }

    let updates = (N as u64) * sim.steps;
    eprintln!(
        "ecs_loop bench: entities={N} frames={FRAMES} steps={} updates={updates} elapsed={:?} updates/s={:.0}",
        sim.steps,
        elapsed,
        updates as f64 / elapsed.as_secs_f64().max(1e-9)
    );
    assert!(
        elapsed < Duration::from_secs(60),
        "100k simulation took too long"
    );
}
