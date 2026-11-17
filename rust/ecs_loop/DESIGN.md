# whale-ecs-loop — design note

Package: `whale-ecs-loop` (standalone Cargo package under `rust/ecs_loop/`).

## Purpose

A small but genuinely running prototype of the first two Rust items:

1. an ECS inspired by Bevy's data-oriented style (here a **sparse-set** ECS
   rather than a full archetype engine), and
2. a **fixed-timestep** main game loop.

The point is not feature parity with Bevy; it is to demonstrate, with running
code and green tests, the properties the user asked for:

- Rust rejects data races at compile time (`Send`/`Sync` bounds),
- ~100k entities are handled comfortably,
- parallel iteration is safe by construction (no `unsafe`, no aliasing).

## Change log: behavior spec / provenance / test / measurement

| Change | Behavior spec | Provenance | Unit / integration test | Measurement |
|---|---|---|---|---|
| `src/entity.rs` | Generational handles: despawning bumps generation so a recycled index never aliases a stale handle. | Original; standard generational-index concept, code written here. | `entity::tests::handles_are_value_types`, `world::tests::generational_reuse_does_not_alias`. | 3 entities, deterministic; 0.0x ms (unit). |
| `src/component.rs` | `Component: Send + Sync + 'static`; sparse set gives O(1) insert/get/remove with packed dense storage and swap-remove back-reference repair. `compile_fail` doc test rejects `Rc<Cell<_>>` as a component. | Original implementation; no source copied from `resources/` or any crate in the repo. | `component::tests::insert_get_replace_remove_and_generation_check`, doc test `Component`. | 2 entities unit test; full 100k run below. |
| `src/world.rs` | Owns entity allocator + heterogeneous columns; `spawn`/`despawn`, `insert`/`get`, serial `query_mut`, and safe parallel `par_for_each` / `par_for_each2`. | Original; `split_at_mut` + `chunks_mut` + `thread::scope` used specifically to avoid unsafe aliasing. | 3 `world.rs` unit tests + 4 integration tests. | `benchmark_100k_entities_fixed_loop` (see below). |
| `src/timestep.rs` | Fixed-step accumulator: converts frame deltas into equal steps, exposes `alpha` for interpolation, clamps backlog to 5 steps. | Original; standard fixed-timestep accumulator pattern. | 3 `timestep.rs` unit tests (determinism, clamp, invalid input). | 10 Hz synthetic frames, exact step-count assertions. |
| `src/demo.rs` | Sample `Position`/`Velocity`, parallel `integrate`/`wrap` systems, `Simulation` game-loop driver. | Original demo code. | `demo::tests::simulation_advances_by_fixed_steps`. | 1 entity / 2 steps unit; 100k below. |
| `tests/integration.rs` | Serial vs parallel equivalence, despawn safety, 100k-entity 2-second benchmark. | Original tests. | 5 integration tests. | See result section. |

## Architecture

- **Entity** = `(index: u32, generation: u32)`, `Copy`, cheap to hand around.
- **World** holds a per-index generation/alive table, a free-index stack, and a
  `Vec` of type-erased columns (`TypeId` -> `SparseSet<T>`). A `Vec` is used
  instead of a `HashMap` specifically so two distinct columns can be borrowed
  mutably at once via `split_at_mut` — no raw pointers, no `unsafe`.
- **SparseSet<T>**: `sparse[index] -> dense slot`, `dense` values, `entities`
  back-map. Insert/get/remove are O(1); iteration walks the packed `dense`
  array (cache-friendly). Swap-remove repairs the moved entity's sparse entry.
- **QueryMut<A, B>** walks `A`'s dense array and looks up `B` by entity handle;
  entities lacking `B` are skipped.
- **Parallel iteration** cuts `A`'s dense slice into disjoint `&mut [A]` chunks
  with `chunks_mut` and runs them in `std::thread::scope`. For two components,
  `A` is chunked mutably while `B` is shared read-only via generation-checked
  lookups, so two workers can never write the same element. `scope` joins every
  worker before returning, so chunk borrows cannot escape. Worker count is
  bounded to ~4 per available CPU to stay gentle on weak machines.
- **Game loop**: `FixedTimestep::advance(frame_delta, update)` accumulates time
  and calls `update(fixed_dt)` only on whole steps; `alpha()` gives the render
  interpolation fraction. Backlog beyond 5 steps is dropped to avoid the spiral
  of death. `Simulation::tick` wires this to the ECS systems.

## Why Rust here

- **Borrow checker**: you cannot hold two `&mut` into the same component column
  from ordinary safe code; `split_at_mut` / `chunks_mut` make disjointness a
  type-level fact. The ECS never needs an internal "runtime race detector".
- **`Send`/`Sync`**: `Component` requires both. A `!Send` type (`Rc<Cell<_>>`)
  fails to compile as a component, and a `!Sync` system closure fails to compile
  at `par_for_each`. These are enforced by `compile_fail` doc tests, so the
  claim is executable, not just prose.
- **Safely parallel**: scoped threads give real multi-core execution with
  borrows checked at compile time, no `unsafe`, no data races, no external
  parallel crate. This is the same core value proposition Bevy gets from Rust.
- **Performance**: packed dense arrays give good locality; 100k entities with
  two `f64` components is only a few MB and runs in a fraction of a second.

## Build & test (no root workspace changes)

This package declares its own empty `[workspace]` table so `cargo` can build it
standalone without touching the root `Cargo.toml`:

```powershell
cargo test --manifest-path rust/ecs_loop/Cargo.toml --jobs 2
```

Note: `cargo test` has no `--parallel` flag; the 2-job limit is `--jobs 2`
(a.k.a. `-j 2`), which is the equivalent of the requested "parallel 2".

For the parent session: to merge it into the root workspace, add
`"rust/ecs_loop"` to `members` (and optionally `default-members`) in the root
`Cargo.toml`, then **remove** the standalone `[workspace]` table from
`rust/ecs_loop/Cargo.toml`. No source files need to change.

## Measurement result

Measured in this worktree (debug profile, unoptimized, 2 cargo jobs):

```
ecs_loop bench: entities=100000 frames=120 steps=120 updates=12000000 elapsed=678.8158ms updates/s=17677844
```

`benchmark_100k_entities_fixed_loop` spawns 100,000 entities, runs 120 fixed
steps at 60 Hz (12,000,000 component updates), verifies every entity's position
after the run, and prints elapsed wall time and updates/s. Full suite:
**15 tests passed** (9 unit + 4 integration + 2 `compile_fail` doc tests),
0 failed. `cargo clippy --all-targets -- -D warnings` and `cargo fmt --check`
are clean.
