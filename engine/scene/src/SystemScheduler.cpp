#include "whale/scene/SystemScheduler.h"

#include "whale/core/Log.h"
#include "whale/math/Math.h"
#include "whale/scene/CommandBuffer.h"
#include "whale/scene/Scene.h"

#include <algorithm>
#include <vector>

namespace whale {

u32 SystemScheduler::add_system(SystemDesc desc) {
    WHALE_ASSERT(!desc.name.empty(), "a system needs a name");
    WHALE_ASSERT(desc.run != nullptr, "a system needs a body");
    WHALE_ASSERT(find_system(desc.name) == kEntityNoIndex, "duplicate system name");
    const u32 index = static_cast<u32>(systems_.size());
    systems_.push_back(std::move(desc));
    built_ = false;
    return index;
}

void SystemScheduler::clear() {
    systems_.clear();
    for (Array<Array<u32>>& stage : batches_) {
        stage.clear();
    }
    built_ = false;
}

u32 SystemScheduler::find_system(std::string_view name) const {
    for (usize index = 0; index < systems_.size(); ++index) {
        if (systems_[index].name == name) {
            return static_cast<u32>(index);
        }
    }
    return kEntityNoIndex;
}

void SystemScheduler::build() {
    if (built_) {
        return;
    }
    built_ = true;
    for (Array<Array<u32>>& stage : batches_) {
        stage.clear();
    }

    for (usize stage_value = 0; stage_value < kSystemStageCount; ++stage_value) {
        const SystemStage stage = static_cast<SystemStage>(stage_value);

        std::vector<u32> group;
        for (usize index = 0; index < systems_.size(); ++index) {
            if (systems_[index].stage == stage) {
                group.push_back(static_cast<u32>(index));
            }
        }

        const usize count = group.size();
        if (count == 0) {
            continue;
        }

        std::vector<std::vector<u8>> edges(count, std::vector<u8>(count, 0));
        std::vector<u32> indegree(count, 0);
        const auto add_edge = [&](usize from, usize to) {
            if (from != to && edges[from][to] == 0u) {
                edges[from][to] = 1u;
                ++indegree[to];
            }
        };
        const auto local_index = [&](std::string_view name) -> usize {
            for (usize local = 0; local < count; ++local) {
                if (systems_[group[local]].name == name) {
                    return local;
                }
            }
            return static_cast<usize>(-1);
        };

        for (usize local = 0; local < count; ++local) {
            const SystemDesc& desc = systems_[group[local]];
            for (const std::string& before : desc.before) {
                const usize target = local_index(before);
                if (target == static_cast<usize>(-1)) {
                    WHALE_LOG_WARN("scene.scheduler", "system '{}' names unknown before-system '{}'", desc.name,
                                 before);
                    continue;
                }
                add_edge(local, target);
            }
            for (const std::string& after : desc.after) {
                const usize source = local_index(after);
                if (source == static_cast<usize>(-1)) {
                    WHALE_LOG_WARN("scene.scheduler", "system '{}' names unknown after-system '{}'", desc.name,
                                 after);
                    continue;
                }
                add_edge(source, local);
            }
        }

        // Registration order provides deterministic conflict edges.
        for (usize earlier = 0; earlier < count; ++earlier) {
            for (usize later = earlier + 1; later < count; ++later) {
                if (systems_[group[earlier]].access.conflicts_with(systems_[group[later]].access)) {
                    add_edge(earlier, later);
                }
            }
        }

        std::vector<u8> done(count, 0);
        std::vector<u32> batch_of(count, 0);
        u32 max_batch = 0;

        for (usize step = 0; step < count; ++step) {
            usize pick = static_cast<usize>(-1);
            for (usize local = 0; local < count; ++local) {
                if (done[local] != 0u || indegree[local] != 0u) {
                    continue;
                }
                if (pick == static_cast<usize>(-1)) {
                    pick = local;
                    continue;
                }
                const bool pick_exclusive = systems_[group[pick]].access.is_exclusive();
                const bool candidate_exclusive = systems_[group[local]].access.is_exclusive();
                if (pick_exclusive != candidate_exclusive) {
                    if (!candidate_exclusive) {
                        pick = local;
                    }
                } else if (group[local] < group[pick]) {
                    pick = local;
                }
            }

            if (pick == static_cast<usize>(-1)) {
                // Explicit edges or conflicts formed a cycle. Break it at the
                // earliest remaining registration instead of hanging.
                for (usize local = 0; local < count; ++local) {
                    if (done[local] == 0u) {
                        pick = local;
                        break;
                    }
                }
                WHALE_LOG_ERROR("scene.scheduler", "stage {} has a system cycle; breaking at '{}'",
                              stage_name(stage), systems_[group[pick]].name);
                indegree[pick] = 0;
            }

            u32 batch = 0;
            for (usize predecessor = 0; predecessor < count; ++predecessor) {
                if (edges[predecessor][pick] != 0u) {
                    batch = max_value(batch, batch_of[predecessor] + 1u);
                }
            }
            batch_of[pick] = batch;
            max_batch = max_value(max_batch, batch);
            done[pick] = 1u;
            for (usize successor = 0; successor < count; ++successor) {
                if (edges[pick][successor] != 0u) {
                    if (indegree[successor] > 0u) {
                        --indegree[successor];
                    }
                }
            }
        }

        Array<Array<u32>> staged;
        staged.resize(max_batch + 1u);
        for (usize local = 0; local < count; ++local) {
            staged[batch_of[local]].push_back(group[local]);
        }
        batches_[stage_value] = std::move(staged);
    }
}

void SystemScheduler::run(Scene& scene) {
    build();

    for (Array<Array<u32>>& stage : batches_) {
        for (Array<u32>& batch : stage) {
            CommandBuffer commands(scene.registry());
            for (u32 index : batch) {
                SystemDesc& desc = systems_[index];
                if (desc.has_work && !desc.has_work()) {
                    continue;
                }
                SystemContext context{scene, commands};
                desc.run(context);
            }
            commands.flush();
        }
    }
}

} // namespace whale
