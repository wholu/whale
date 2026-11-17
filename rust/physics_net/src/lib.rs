//! `whale-physics-net` — two self-contained scaffolds for whale:
//!
//! * [`physics`]: a minimal Rapier-style rigid-body/collision/gravity API. The
//!   default backend ([`physics::DeterministicWorld`]) is a dependency-free,
//!   fixed-timestep integrator + uniform-grid broadphase whose stepping order is
//!   fully deterministic (same input -> bit-identical output). An opt-in,
//!   feature-gated wrapper around the offline-cached `rapier2d` 0.36 crate is
//!   provided in [`physics::rapier_backend`].
//! * [`net`]: an authoritative game-server loop with room management, snapshot
//!   generation and server-side input validation (anti-cheat).
//!
//! # Safety / determinism contract
//! * The entire crate is `#![forbid(unsafe_code)]`: no raw pointers, no out of
//!   bounds writes, no data races are expressible here.
//! * Every world type is `Send + Sync`. Parallel stepping is done with scoped
//!   standard threads over independent worlds — no shared mutable state, so the
//!   parallel result is bit-identical to the sequential result.
//! * Floats are only combined in a fixed, sorted order and compared via
//!   `f64::to_bits()` in tests. No wall-clock, no hashmap iteration order and no
//!   cross-thread scheduling influences simulation results.
//!
//! Run the local package only (never the whole workspace):
//! `cargo test --manifest-path rust/physics_net/Cargo.toml --parallel 2`

#![forbid(unsafe_code)]
#![deny(missing_docs)]

pub mod net;
pub mod physics;
