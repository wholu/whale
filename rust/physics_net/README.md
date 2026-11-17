# whale-physics-net

Standalone Rust scaffold for two engine subsystems. Own `Cargo.toml` + own
`[workspace]`; the repository root `Cargo.toml` is **not** modified. No
`resources/`, `samples/pbr/main.cpp`, or any other tracked file was touched.

## 1. Physics & simulation (`src/physics/`)

- **Spec** — Minimal Rapier-flavoured API: `RigidBody` (dynamic/fixed),
  `Shape` (circle/AABB), gravity, fixed-timestep `step()`. Default backend is a
  from-scratch deterministic core: semi-implicit Euler + uniform-grid
  broadphase (`BTreeMap`/`BTreeSet`, sorted order) + impulse collision
  resolution with positional correction. `Send + Sync`; `step_many()` steps
  independent worlds on scoped std threads with no shared mutable state.
- **Provenance** — Original code written for this scaffold; no third-party
  physics code. `rapier2d` 0.36.1 (with `nalgebra`/`parry2d`) is present in the
  offline registry cache, so an opt-in wrapper is provided in
  `rapier_backend.rs` behind `features = ["rapier"]`, using
  `enhanced-determinism` (forced `libm`) and no `parallel` feature. It is off by
  default so the default build stays zero-dependency and fast on weak machines.
- **Test** — `tests/determinism.rs`: identical input -> bit-identical output
  (`f64::to_bits()`), parallel stepping == sequential stepping bit-for-bit,
  `Send + Sync` assertion, different-gravity sanity. Rapier tests are in
  `src/physics/rapier_backend.rs` (`#[cfg(test)]`).
- **Measurement** — 300-step two-world comparison and 8-world x 120-step
  parallel comparison, all bit-exact; 1 ground-resting unit test.

## 2. Networking & game server (`src/net/`)

- **Spec** — Authoritative `Server` loop with bounded `Room`s, client
  join/leave (empty rooms pruned), deterministic `BTreeMap`-ordered snapshots,
  and anti-cheat validation (finite/bounded position, monotone sequence, gap
  limit, speed clamp; accepted moves are clamped server-side). Fixed-size
  packet codec with explicit length checks and fallible conversions.
- **Provenance** — Original code, no external dependencies. Crate-level
  `#![forbid(unsafe_code)]` guarantees no out-of-bounds writes or data races.
- **Test** — `tests/net_integration.rs`: join/leave and room cleanup, capacity
  bound, snapshot equality across two identically-driven servers,
  rejection-without-mutation for NaN/infinity/out-of-bounds/teleport/replay/gap,
  packet oversize/malformed rejection, and a 500-round x 8-client throughput
  smoke test asserting bounded membership and zero false rejections.
- **Measurement** — 6 integration tests; 4,000 valid inputs processed in the
  throughput smoke test with 0 rejections.

## Build / test (package only, offline, weak-machine friendly)

```powershell
# zero-dependency default (11 tests)
cargo test --manifest-path rust/physics_net/Cargo.toml -j 2 --offline -- --test-threads=2

# opt-in offline Rapier backend (13 tests total)
cargo test --manifest-path rust/physics_net/Cargo.toml --features rapier -j 2 --offline -- --test-threads=2
```

Note: `--parallel` is not a stable `cargo test` flag in toolchain 1.99.1;
`-j 2` plus `-- --test-threads=2` is the equivalent (2 build jobs, 2 test
threads). Never run `cargo build/test` from the repository root for this task.
