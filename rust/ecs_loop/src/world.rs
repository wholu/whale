//! Behavior spec: own entity allocation and heterogeneous component columns;
//! provide serial `QueryMut` and safe parallel iteration that cannot alias.
//! Provenance: original implementation; no code copied from `resources/`.

use std::any::{TypeId, type_name};
use std::thread;

use crate::component::{Component, DynStorage, SparseSet};
use crate::entity::{Entity, EntityMeta};

struct Column {
    type_id: TypeId,
    #[allow(dead_code)] // retained for diagnostics / future tooling
    name: &'static str,
    storage: Box<dyn DynStorage>,
}

/// Minimal sparse-set ECS world. `World: Send + Sync` follows from the
/// `Component: Send + Sync` bound on every stored column.
pub struct World {
    metas: Vec<EntityMeta>,
    free: Vec<u32>,
    components: Vec<Column>,
}

impl Default for World {
    fn default() -> Self {
        Self::new()
    }
}

impl World {
    pub fn new() -> Self {
        Self {
            metas: Vec::new(),
            free: Vec::new(),
            components: Vec::new(),
        }
    }

    // ---------- entities ----------

    /// Allocate a fresh entity, reusing a freed slot with a fresh generation.
    pub fn spawn(&mut self) -> Entity {
        if let Some(index) = self.free.pop() {
            let meta = &mut self.metas[index as usize];
            meta.alive = true;
            Entity::new(index, meta.generation)
        } else {
            let index = self.metas.len() as u32;
            self.metas.push(EntityMeta {
                generation: 0,
                alive: true,
            });
            Entity::new(index, 0)
        }
    }

    /// Invalidate `entity` and strip it from every component column.
    /// Returns `false` for stale/already-despawned handles.
    pub fn despawn(&mut self, entity: Entity) -> bool {
        if !self.is_alive(entity) {
            return false;
        }
        let meta = &mut self.metas[entity.index() as usize];
        meta.alive = false;
        meta.generation = meta.generation.wrapping_add(1).max(1); // generation 0 reserved
        self.free.push(entity.index());
        for column in &mut self.components {
            column.storage.remove_entity(entity);
        }
        true
    }

    pub fn is_alive(&self, entity: Entity) -> bool {
        self.metas
            .get(entity.index() as usize)
            .is_some_and(|m| m.alive && m.generation == entity.generation())
    }

    pub fn entity_count(&self) -> usize {
        self.metas.iter().filter(|m| m.alive).count()
    }

    // ---------- components ----------

    /// Lazily create the column for `T` on first use.
    pub fn register<T: Component>(&mut self) {
        let id = TypeId::of::<T>();
        if self.components.iter().any(|c| c.type_id == id) {
            return;
        }
        self.components.push(Column {
            type_id: id,
            name: type_name::<T>(),
            storage: Box::new(SparseSet::<T>::new()),
        });
    }

    /// Insert/replace a component. Panics on a dead handle (programmer error).
    pub fn insert<T: Component>(&mut self, entity: Entity, value: T) -> Option<T> {
        assert!(
            self.is_alive(entity),
            "cannot insert a component on a despawned/stale entity"
        );
        self.register::<T>();
        self.column_mut::<T>()
            .expect("column registered above")
            .insert(entity, value)
    }

    pub fn get<T: Component>(&self, entity: Entity) -> Option<&T> {
        self.column::<T>()?.get(entity)
    }

    pub fn get_mut<T: Component>(&mut self, entity: Entity) -> Option<&mut T> {
        self.column_mut::<T>()?.get_mut(entity)
    }

    pub fn count<T: Component>(&self) -> usize {
        self.column::<T>().map_or(0, |c| c.len())
    }

    /// Serial query over entities that own both `A` and `B`.
    pub fn query_mut<A: Component, B: Component>(&mut self) -> Option<QueryMut<'_, A, B>> {
        let (a, b) = self.two_columns_mut::<A, B>()?;
        Some(QueryMut { a, b })
    }

    // ---------- safe parallel iteration ----------

    /// Apply `f` to every `A` component in parallel.
    ///
    /// The dense column is cut into **disjoint** `&mut [A]` chunks with
    /// `chunks_mut`, and each chunk is moved into a `std::thread::scope` worker.
    /// `Component: Send + Sync` and `F: Sync` are the compile-time guarantees
    /// that make the cross-thread transfer sound; `scope` guarantees all workers
    /// are joined before this function returns, so no chunk outlives the column.
    ///
    /// ```compile_fail
    /// use std::cell::Cell;
    /// use std::rc::Rc;
    /// use whale_ecs_loop::{Component, World};
    ///
    /// #[derive(Clone, Copy)] struct P { x: f64 }
    /// impl Component for P {}
    ///
    /// let mut world = World::new();
    /// let e = world.spawn();
    /// world.insert(e, P { x: 0.0 });
    /// let counter = Rc::new(Cell::new(0));
    /// world.par_for_each::<P, _>(|p| {
    ///     counter.set(counter.get() + 1); // Rc<Cell<_>> is !Sync => F: Sync fails
    /// });
    /// ```
    pub fn par_for_each<A: Component, F>(&mut self, f: F)
    where
        F: Fn(&mut A) + Sync,
    {
        let Some(column) = self.column_mut::<A>() else {
            return;
        };
        let len = column.dense.len();
        if len == 0 {
            return;
        }
        let chunk_size = Self::chunk_size(len);
        let dense = &mut column.dense;

        thread::scope(|scope| {
            for chunk in dense.chunks_mut(chunk_size) {
                let f = &f;
                let _ = scope.spawn(move || {
                    for value in chunk {
                        f(value);
                    }
                });
            }
        });
    }

    /// Apply `f` to every entity owning both `A` (mutable) and `B` (shared),
    /// in parallel, with no aliasing.
    ///
    /// Only `A`'s dense slice is split into `&mut` chunks. `B` is borrowed as a
    /// single shared `&SparseSet<B>` and read via generation-checked lookups, so
    /// two workers can never hold `&mut` to the same element. `SparseSet<B>: Sync`
    /// holds because `B: Component` is `Send + Sync`.
    pub fn par_for_each2<A, B, F>(&mut self, f: F)
    where
        A: Component,
        B: Component,
        F: Fn(&mut A, &B) + Sync,
    {
        let Some((a, b)) = self.two_columns_mut::<A, B>() else {
            return;
        };
        let len = a.dense.len();
        if len == 0 {
            return;
        }
        let chunk_size = Self::chunk_size(len);

        // Disjoint fields of `a`: mutable values + immutable entity handles.
        let a_values = &mut a.dense[..];
        let a_entities = &a.entities[..];
        let b: &SparseSet<B> = b; // shared reborrow: safe to copy into workers

        thread::scope(|scope| {
            for (chunk, entities) in a_values
                .chunks_mut(chunk_size)
                .zip(a_entities.chunks(chunk_size))
            {
                let f = &f;
                let b = &*b;
                let _ = scope.spawn(move || {
                    for (value, entity) in chunk.iter_mut().zip(entities.iter()) {
                        if let Some(other) = b.get(*entity) {
                            f(value, other);
                        }
                    }
                });
            }
        });
    }

    fn chunk_size(len: usize) -> usize {
        let threads = thread::available_parallelism().map_or(2, |n| n.get());
        // ~4 chunks per thread keeps the worker count bounded on weak machines.
        len.div_ceil(threads * 4).max(1)
    }

    // ---------- internal accessors ----------

    fn column<T: Component>(&self) -> Option<&SparseSet<T>> {
        let id = TypeId::of::<T>();
        let column = self.components.iter().find(|c| c.type_id == id)?;
        column.storage.as_any().downcast_ref::<SparseSet<T>>()
    }

    fn column_mut<T: Component>(&mut self) -> Option<&mut SparseSet<T>> {
        let id = TypeId::of::<T>();
        let column = self.components.iter_mut().find(|c| c.type_id == id)?;
        column.storage.as_any_mut().downcast_mut::<SparseSet<T>>()
    }

    /// Two distinct columns as simultaneous `&mut`, using `split_at_mut` so no
    /// unsafe aliasing tricks are needed. Returns `None` if a column is missing
    /// or if `A == B` (which would otherwise produce two `&mut` to one column).
    fn two_columns_mut<A: Component, B: Component>(
        &mut self,
    ) -> Option<(&mut SparseSet<A>, &mut SparseSet<B>)> {
        let id_a = TypeId::of::<A>();
        let id_b = TypeId::of::<B>();
        if id_a == id_b {
            return None;
        }
        let ia = self.components.iter().position(|c| c.type_id == id_a)?;
        let ib = self.components.iter().position(|c| c.type_id == id_b)?;

        let (left, right) = if ia < ib {
            self.components.split_at_mut(ib)
        } else {
            self.components.split_at_mut(ia)
        };
        let (col_a, col_b) = if ia < ib {
            (&mut left[ia], &mut right[0])
        } else {
            (&mut right[0], &mut left[ib])
        };

        Some((
            col_a.storage.as_any_mut().downcast_mut::<SparseSet<A>>()?,
            col_b.storage.as_any_mut().downcast_mut::<SparseSet<B>>()?,
        ))
    }
}

/// Serial two-component query. Iteration order follows `A`'s packed dense
/// array; entities lacking `B` are skipped.
pub struct QueryMut<'w, A: Component, B: Component> {
    a: &'w mut SparseSet<A>,
    b: &'w mut SparseSet<B>,
}

impl<A: Component, B: Component> QueryMut<'_, A, B> {
    pub fn for_each<F>(&mut self, mut f: F)
    where
        F: FnMut(Entity, &mut A, &mut B),
    {
        let a = &mut *self.a;
        let b = &mut *self.b;
        let len = a.dense.len();
        for slot in 0..len {
            let entity = a.entities[slot];
            let value_a = &mut a.dense[slot]; // disjoint field from `a.entities`
            if let Some(value_b) = b.get_mut(entity) {
                f(entity, value_a, value_b);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::World;
    use crate::component::Component;

    #[derive(Copy, Clone, PartialEq, Debug)]
    struct A(i32);
    impl Component for A {}
    #[derive(Copy, Clone, PartialEq, Debug)]
    struct B(i32);
    impl Component for B {}

    #[test]
    fn generational_reuse_does_not_alias() {
        let mut world = World::new();
        let e0 = world.spawn();
        let e1 = world.spawn();
        world.insert(e0, A(10));
        world.insert(e1, A(20));

        assert!(world.despawn(e0));
        assert!(!world.is_alive(e0));
        assert_eq!(world.get::<A>(e0), None);
        assert_eq!(world.count::<A>(), 1);

        let e2 = world.spawn();
        assert_eq!(e2.index(), e0.index());
        assert_ne!(e2.generation(), e0.generation());
        assert_eq!(world.get::<A>(e2), None); // no stale A inherited
        assert!(!world.despawn(e0)); // double despawn rejected

        world.insert(e2, A(99));
        assert_eq!(world.get::<A>(e2), Some(&A(99)));
        assert_eq!(world.get::<A>(e0), None);
        assert_eq!(world.entity_count(), 2);
    }

    #[test]
    fn serial_query_visits_only_matching_entities() {
        let mut world = World::new();
        let both = world.spawn();
        let only_a = world.spawn();
        world.insert(both, A(1));
        world.insert(both, B(2));
        world.insert(only_a, A(3));

        let mut visited = Vec::new();
        if let Some(mut query) = world.query_mut::<A, B>() {
            query.for_each(|entity, a, b| {
                a.0 += b.0;
                visited.push(entity);
            });
        }
        assert_eq!(visited, vec![both]);
        assert_eq!(world.get::<A>(both), Some(&A(3)));
        assert_eq!(world.get::<A>(only_a), Some(&A(3)));
    }

    #[test]
    fn world_is_send_and_sync() {
        fn assert_send_sync<T: Send + Sync>() {}
        assert_send_sync::<World>();
    }
}
