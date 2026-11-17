// ScreenSpaceNoise.cpp - The SSAO sample kernel and the blue-noise texture.
//
// Split out of engine/renderer/src/ScreenSpace.cpp by the module-layout split lane.
// The definitions moved verbatim; the shared helpers live in ScreenSpaceSupport.h.

// The screen-space render implementations. The three passes, the SSR temporal helpers
// and the shared helper namespaces moved, verbatim and unchanged, into the units beside
// it:
//   ScreenSpaceSsao.cpp (The SSAO pass)
//   ScreenSpaceSsr.cpp (The SSR pass plus its temporal helpers)
//   ScreenSpaceComposite.cpp (The composite pass)
//   ScreenSpaceSupport.h (the helper namespaces)
//
// The remaining free functions (depth linearization, tile classification, the
// linear and Hi-Z cone tracers) stay here; they are the next extraction.

#include "ScreenSpaceSupport.h"
#include "whale/renderer/ScreenSpace.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <span>
#include <vector>


#include "ScreenSpaceSupport.h"

namespace whale::renderer {

std::array<Vec3, kSsaoSampleCount> ssao_sample_kernel() {
    // Cosine-weighted hemisphere using a golden-angle spiral. Length increases with the sample
    // index so an early-out (fewer taps) still covers the whole disk.
    static const std::array<Vec3, kSsaoSampleCount> kernel = [] {
        std::array<Vec3, kSsaoSampleCount> samples{};
        for (u32 index = 0; index < kSsaoSampleCount; ++index) {
            const f32 fraction = (static_cast<f32>(index) + 0.5f) / static_cast<f32>(kSsaoSampleCount);
            const f32 radius = std::sqrt(fraction);
            const f32 angle = static_cast<f32>(index) * 2.39996322972865332f;
            const f32 z = std::sqrt(std::max(0.0f, 1.0f - fraction));
            const f32 length_scale = 0.1f + 0.9f * fraction;
            samples[index] = Vec3{std::cos(angle) * radius * length_scale,
                                  std::sin(angle) * radius * length_scale, z * length_scale};
        }
        return samples;
    }();
    return kernel;
}

std::vector<u8> generate_blue_noise(u32 size) {
    WHALE_ASSERT(size >= 8 && (size & (size - 1u)) == 0, "Blue noise size must be a power of two");
    const u32 count = size * size;
    const BlueNoiseFilter filter;
    constexpr u32 diameter = BlueNoiseFilter::diameter();

    std::vector<u8> pattern(count, 0);
    std::vector<f32> energy(count, 0.0f);
    const auto index_of = [size](u32 x, u32 y) { return (y % size) * size + (x % size); };

    const auto toggle = [&](u32 index, bool enabled) {
        const i32 signed_value = enabled ? 1 : -1;
        pattern[index] = enabled ? static_cast<u8>(1) : static_cast<u8>(0);
        const i32 center_x = static_cast<i32>(index % size);
        const i32 center_y = static_cast<i32>(index / size);
        for (u32 dy = 0; dy < diameter; ++dy) {
            for (u32 dx = 0; dx < diameter; ++dx) {
                const u32 wrapped_x = static_cast<u32>((center_x + static_cast<i32>(dx) - static_cast<i32>(kBlueNoiseRadius) +
                                                       static_cast<i32>(size)) % static_cast<i32>(size));
                const u32 wrapped_y = static_cast<u32>((center_y + static_cast<i32>(dy) - static_cast<i32>(kBlueNoiseRadius) +
                                                       static_cast<i32>(size)) % static_cast<i32>(size));
                energy[index_of(wrapped_x, wrapped_y)] +=
                    filter.weights[dy * diameter + dx] * static_cast<f32>(signed_value);
            }
        }
    };

    u64 random_state = 0x243f6a8885a308d3ull;
    const u32 initial = std::max(1u, count / 10u);
    u32 placed = 0;
    u32 guard = 0;
    while (placed < initial && guard < count * 32u) {
        ++guard;
        const u32 index = next_random(random_state) % count;
        if (pattern[index] != 0) {
            continue;
        }
        toggle(index, true);
        ++placed;
    }

    // Stabilise the binary pattern: repeatedly move the tightest cluster into the largest void.
    for (u32 iteration = 0; iteration < count; ++iteration) {
        u32 cluster = count;
        f32 cluster_energy = -std::numeric_limits<f32>::max();
        for (u32 index = 0; index < count; ++index) {
            if (pattern[index] != 0 && energy[index] > cluster_energy) {
                cluster_energy = energy[index];
                cluster = index;
            }
        }
        if (cluster == count) {
            break;
        }
        toggle(cluster, false);
        u32 empty = count;
        f32 empty_energy = -std::numeric_limits<f32>::max();
        for (u32 index = 0; index < count; ++index) {
            if (pattern[index] == 0 && energy[index] > empty_energy) {
                empty_energy = energy[index];
                empty = index;
            }
        }
        if (empty == count) {
            toggle(cluster, true);
            break;
        }
        toggle(empty, true);
        if (empty == cluster) {
            break;
        }
    }

    // Rank assignment: remove the tightest clusters from `initial-1` down to 0, then fill the
    // largest voids from `initial` up to count-1. Ranks start unassigned (-1) so any early exit
    // can be repaired below; the repair keeps the result a permutation of 0..count-1, which the
    // blue-noise histogram contract requires.
    std::vector<i32> ranks(count, -1);
    for (i32 rank = static_cast<i32>(initial) - 1; rank >= 0; --rank) {
        u32 cluster = count;
        f32 cluster_energy = -std::numeric_limits<f32>::max();
        for (u32 index = 0; index < count; ++index) {
            if (pattern[index] != 0 && energy[index] > cluster_energy) {
                cluster_energy = energy[index];
                cluster = index;
            }
        }
        if (cluster == count) {
            break;
        }
        ranks[cluster] = rank;
        toggle(cluster, false);
    }
    for (u32 rank = initial; rank < count; ++rank) {
        u32 empty = count;
        f32 empty_energy = -std::numeric_limits<f32>::max();
        for (u32 index = 0; index < count; ++index) {
            if (pattern[index] == 0 && energy[index] > empty_energy) {
                empty_energy = energy[index];
                empty = index;
            }
        }
        if (empty == count) {
            break;
        }
        ranks[empty] = static_cast<i32>(rank);
        toggle(empty, true);
    }

    // Repair any ranks the loops could not assign (for example when the stabiliser removed the
    // last cluster early) by handing the remaining ranks to the remaining pixels in scan order.
    std::vector<u8> rank_used(count, 0);
    for (const i32 rank : ranks) {
        if (rank >= 0) {
            rank_used[static_cast<u32>(rank)] = 1;
        }
    }
    u32 next_free_rank = 0;
    for (u32 index = 0; index < count; ++index) {
        if (ranks[index] >= 0) {
            continue;
        }
        while (next_free_rank < count && rank_used[next_free_rank] != 0) {
            ++next_free_rank;
        }
        if (next_free_rank >= count) {
            break;
        }
        ranks[index] = static_cast<i32>(next_free_rank);
        rank_used[next_free_rank] = 1;
    }

    std::vector<u8> result(count, 0);
    for (u32 index = 0; index < count; ++index) {
        const i32 rank = clamp(ranks[index], 0, static_cast<i32>(count) - 1);
        result[index] = static_cast<u8>((static_cast<u32>(rank) * 256u) / count);
    }
    return result;
}

} // namespace whale::renderer
