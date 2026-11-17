//! Behavior spec: component contract (`Send + Sync + 'static`) and a sparse-set
//! column store with O(1) insert/remove/get and stable entity->dense mapping.
//! Provenance: original sparse-set implementation; no external code copied.

use std::any::Any;

use crate::entity::Entity;

/// Marker trait for data that may live in a [`crate::world::World`].
///
/// The `Send + Sync + 'static` supertraits are the compile-time data-race
/// barrier: a component that is not movable between threads or not shareable
/// between threads simply cannot be stored in the ECS, so the parallel APIs
/// never have to reason about non-thread-safe payloads.
///
/// ```compile_fail
/// use std::cell::Cell;
/// use std::rc::Rc;
/// use whale_ecs_loop::Component;
///
/// struct NotThreadSafe(Rc<Cell<i32>>); // Rc<Cell<_>> is !Send and !Sync
/// impl Component for NotThreadSafe {} // ERROR: trait bound not satisfied
/// ```
pub trait Component: Send + Sync + 'static {}

/// Type-erased view used by `World` to store heterogeneous columns in one Vec.
pub(crate) trait DynStorage: Any + Send + Sync {
    fn as_any(&self) -> &dyn Any;
    fn as_any_mut(&mut self) -> &mut dyn Any;
    fn remove_entity(&mut self, entity: Entity);
}

/// Sparse-set storage for one component type.
///
/// `sparse[entity.index]` gives a dense slot; `dense` holds the values;
/// `entities` maps a dense slot back to its (generation-checked) handle.
pub struct SparseSet<T: Component> {
    pub(crate) sparse: Vec<Option<u32>>,
    pub(crate) dense: Vec<T>,
    pub(crate) entities: Vec<Entity>,
}

impl<T: Component> SparseSet<T> {
    pub fn new() -> Self {
        Self {
            sparse: Vec::new(),
            dense: Vec::new(),
            entities: Vec::new(),
        }
    }

    /// Insert or replace a component. Returns the previous value if present.
    pub fn insert(&mut self, entity: Entity, value: T) -> Option<T> {
        let index = entity.index() as usize;
        if self.sparse.len() <= index {
            self.sparse.resize(index + 1, None);
        }
        match self.sparse[index] {
            Some(slot) => {
                let slot = slot as usize;
                let previous = std::mem::replace(&mut self.dense[slot], value);
                self.entities[slot] = entity; // refresh generation on re-insert
                Some(previous)
            }
            None => {
                let slot = self.dense.len() as u32;
                self.sparse[index] = Some(slot);
                self.dense.push(value);
                self.entities.push(entity);
                None
            }
        }
    }

    /// Generation-checked read.
    pub fn get(&self, entity: Entity) -> Option<&T> {
        let slot = self.slot_for(entity)?;
        self.dense.get(slot)
    }

    /// Generation-checked mutable read.
    pub fn get_mut(&mut self, entity: Entity) -> Option<&mut T> {
        let slot = self.slot_for(entity)?;
        self.dense.get_mut(slot)
    }

    pub fn contains(&self, entity: Entity) -> bool {
        self.slot_for(entity).is_some()
    }

    pub fn len(&self) -> usize {
        self.dense.len()
    }

    pub fn is_empty(&self) -> bool {
        self.dense.is_empty()
    }

    /// Entity handle at a dense slot (used by parallel chunk iteration).
    pub fn entity_at(&self, slot: usize) -> Option<Entity> {
        self.entities.get(slot).copied()
    }

    fn slot_for(&self, entity: Entity) -> Option<usize> {
        let slot = *self.sparse.get(entity.index() as usize)?.as_ref()? as usize;
        if self.entities.get(slot)?.generation() == entity.generation() {
            Some(slot)
        } else {
            None
        }
    }

    /// Swap-remove keeps the dense array packed without holes.
    fn remove(&mut self, entity: Entity) -> Option<T> {
        let slot = self.slot_for(entity)?;
        // `swap_remove` returns the element at `slot`, so capture the last
        // element first: it is the one that gets moved into the freed slot.
        let last_entity = *self.entities.last().expect("non-empty dense column");
        let removed = self.dense.swap_remove(slot);
        self.entities.swap_remove(slot);
        if slot < self.entities.len() {
            self.sparse[last_entity.index() as usize] = Some(slot as u32);
        }
        self.sparse[entity.index() as usize] = None;
        Some(removed)
    }
}

impl<T: Component> Default for SparseSet<T> {
    fn default() -> Self {
        Self::new()
    }
}

impl<T: Component> DynStorage for SparseSet<T> {
    fn as_any(&self) -> &dyn Any {
        self
    }

    fn as_any_mut(&mut self) -> &mut dyn Any {
        self
    }

    fn remove_entity(&mut self, entity: Entity) {
        let _ = SparseSet::remove(self, entity);
    }
}

#[cfg(test)]
mod tests {
    use super::SparseSet;
    use crate::entity::Entity;

    #[derive(Copy, Clone, PartialEq, Debug)]
    struct Tagged(u32);
    impl crate::Component for Tagged {}

    #[test]
    fn insert_get_replace_remove_and_generation_check() {
        let mut set = SparseSet::new();
        let e0 = Entity::new(0, 0);
        let e1 = Entity::new(1, 0);
        assert_eq!(set.insert(e0, Tagged(10)), None);
        assert_eq!(set.insert(e1, Tagged(20)), None);
        assert_eq!(set.get(e0), Some(&Tagged(10)));
        assert_eq!(set.insert(e0, Tagged(11)), Some(Tagged(10)));
        assert_eq!(set.len(), 2);

        // Stale generation must not observe the live value at the same slot.
        let stale = Entity::new(0, 9);
        assert!(!set.contains(stale));
        assert_eq!(set.get_mut(stale), None);

        // Swap-remove of the first element must repair the moved element's slot.
        assert_eq!(set.remove(e0), Some(Tagged(11)));
        assert_eq!(set.get(e1), Some(&Tagged(20)));
        assert_eq!(set.entity_at(0), Some(e1));
        assert_eq!(set.len(), 1);
    }
}
