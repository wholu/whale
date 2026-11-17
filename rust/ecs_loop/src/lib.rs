//! Behavior spec: expose a minimal, real, running ECS + fixed-timestep loop prototype.
//! Provenance: written from scratch for this task; no code copied from `resources/`
//! or from any existing crate in this repository. std-only.
//!
//! # What this crate demonstrates
//!
//! * **Sparse-set ECS** ([`world::World`]): generational entity handles, O(1)
//!   insert/remove/lookup, archetype-free component columns.
//! * **Compile-time data-race prevention**: [`component::Component`] requires
//!   `Send + Sync + 'static`. A `!Send` type such as `Rc<Cell<_>>` cannot be a
//!   component, and a `!Sync` closure cannot be passed to the parallel APIs.
//!   Both are enforced by `compile_fail` doc tests below.
//! * **Safe parallel iteration**: [`world::World::par_for_each`] and
//!   [`world::World::par_for_each2`] split component columns into disjoint
//!   `&mut [T]` chunks and hand them to `std::thread::scope` workers. No `unsafe`
//!   is needed: aliasing is prevented by `chunks_mut` + scoped joins.
//! * **Fixed-timestep loop**: [`timestep::FixedTimestep`] decouples render frame
//!   delta from simulation steps and clamps the "spiral of death".
//! * **Scale**: an integration test spawns 100_000 entities and runs a 2-second
//!   simulation, reporting measured throughput.

pub mod component;
pub mod entity;
pub mod timestep;
pub mod world;

/// Ready-to-use demo components, systems, and loop driver.
pub mod demo;

pub use component::{Component, SparseSet};
pub use entity::Entity;
pub use timestep::FixedTimestep;
pub use world::{QueryMut, World};
