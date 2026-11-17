//! Behavior spec: generational entity handles. An old handle must never alias a
//! reused slot even after the entity is despawned and its index recycled.
//! Provenance: original implementation; generational-index idea is standard ECS
//! knowledge, code written from scratch here.

/// A cheap, `Copy` handle to an entity: a slot `index` plus a `generation`.
///
/// Despawning bumps the slot's generation, so a stale handle fails every
/// `World::is_alive` / `SparseSet::get` check instead of silently addressing a
/// different entity (ABA problem).
#[derive(Copy, Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Entity {
    index: u32,
    generation: u32,
}

impl Entity {
    pub(crate) const fn new(index: u32, generation: u32) -> Self {
        Self { index, generation }
    }

    /// Slot index in the entity table.
    pub const fn index(&self) -> u32 {
        self.index
    }

    /// Generation that was current when this handle was issued.
    pub const fn generation(&self) -> u32 {
        self.generation
    }
}

/// Per-slot allocator metadata (kept private to `World`).
#[derive(Copy, Clone, Debug)]
pub(crate) struct EntityMeta {
    pub generation: u32,
    pub alive: bool,
}

#[cfg(test)]
mod tests {
    use super::Entity;

    #[test]
    fn handles_are_value_types() {
        let a = Entity::new(7, 2);
        let b = a;
        assert_eq!(a, b);
        assert_eq!(a.index(), 7);
        assert_eq!(a.generation(), 2);
        assert_ne!(a, Entity::new(7, 3));
    }
}
