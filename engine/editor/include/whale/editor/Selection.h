#pragma once

#include "whale/scene/Entity.h"

#include <atomic>
#include <vector>

namespace whale {
class Registry;
}

namespace whale::editor {

// Diagnostics for the reinstance reselection hooks. Both counters are resettable
// relaxed atomics; the ordinary select/clear/add/remove paths never touch them.
struct SelectionRemapStats {
    usize remaps = 0;   // old handle replaced by the freshly created one
    usize removals = 0; // selected handle dropped at the destroy site
};

namespace selection_remap_detail {
inline std::atomic<usize>& remap_counter() noexcept {
    static std::atomic<usize> value{0};
    return value;
}
inline std::atomic<usize>& removal_counter() noexcept {
    static std::atomic<usize> value{0};
    return value;
}
inline void note_remap() noexcept {
    remap_counter().fetch_add(1, std::memory_order_relaxed);
}
inline void note_removal() noexcept {
    removal_counter().fetch_add(1, std::memory_order_relaxed);
}
} // namespace selection_remap_detail

[[nodiscard]] inline SelectionRemapStats selection_remap_stats() noexcept {
    return SelectionRemapStats{
        selection_remap_detail::remap_counter().load(std::memory_order_relaxed),
        selection_remap_detail::removal_counter().load(std::memory_order_relaxed)};
}
inline void reset_selection_remap_stats() noexcept {
    selection_remap_detail::remap_counter().store(0, std::memory_order_relaxed);
    selection_remap_detail::removal_counter().store(0, std::memory_order_relaxed);
}

// Ordered selection set used by the hierarchy and inspector. Entity handles are values;
// stale handles are pruned after structural changes instead of dangling pointers.
class Selection {
public:
    [[nodiscard]] bool empty() const { return entities_.empty(); }
    [[nodiscard]] usize size() const { return entities_.size(); }
    [[nodiscard]] Entity active() const { return active_; }
    [[nodiscard]] const std::vector<Entity>& entities() const { return entities_; }

    void clear();
    void set(Entity entity);
    void add(Entity entity);
    void remove(Entity entity);
    void toggle(Entity entity);
    // Reinstance hooks (additive: direct select/clear behavior is unchanged).
    // replace() rewrites one entry in place, preserving order and active();
    // remove_destroyed() drops one entry immediately at a prefab destroy site.
    void replace(Entity from, Entity to);
    void remove_destroyed(Entity entity);
    [[nodiscard]] bool contains(Entity entity) const;
    void prune(const Registry& registry);

private:
    void ensure_active();

    std::vector<Entity> entities_;
    Entity active_ = kInvalidEntity;
};

} // namespace whale::editor
