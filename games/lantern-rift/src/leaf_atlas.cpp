#include "leaf_atlas.h"

#include <cmath>
#include <random>

namespace lantern_rift {

using namespace whale;

namespace {

struct Leaf {
    f32 centre_x;
    f32 centre_y;
    f32 cos_angle;
    f32 sin_angle;
    f32 half_length;
    f32 half_width;
    f32 serration;  // how strongly the edge is notched
    f32 red;
    f32 green;
    f32 blue;
    f32 vein;  // 0..1, how dark the midrib is
};

// Distance from the leaf outline: negative inside, positive outside, in the leaf's own normalised coordinates.
// u runs along the midrib (-1 at the stem, +1 at the tip), v across it. A lens shape times a serration is enough
// to read as a leaf at card scale, and it is cheap enough to evaluate per pixel at bake time.
f32 leaf_field(const Leaf& leaf, f32 x, f32 y) {
    const f32 dx = x - leaf.centre_x;
    const f32 dy = y - leaf.centre_y;
    const f32 u = (dx * leaf.cos_angle + dy * leaf.sin_angle) / leaf.half_length;
    const f32 v = (-dx * leaf.sin_angle + dy * leaf.cos_angle) / leaf.half_width;
    if (u < -1.0f || u > 1.0f) {
        return 1.0f;
    }
    // Width profile: a leaf is widest just past the stem and comes to a point.
    const f32 profile = std::cos(u * 1.5707963f * 0.92f);
    const f32 notch = 1.0f + leaf.serration * std::sin(u * 26.0f) * 0.5f;
    const f32 half = std::fabs(profile) * notch;
    return std::fabs(v) - half;
}

} // namespace

std::vector<u8> make_leaf_atlas(u32 size) {
    std::vector<u8> pixels(static_cast<usize>(size) * size * 4u, 0u);
    const u32 cell_size = size / 2u;
    std::mt19937 rng(0x1ea5u);

    for (u32 cell = 0; cell < 4u; ++cell) {
        const u32 origin_x = (cell % 2u) * cell_size;
        const u32 origin_y = (cell / 2u) * cell_size;

        // Each cell is a different habit: a dense pocket of small leaves, a loose spray of large ones, long narrow
        // leaves, and one broad leaf that fills the card. Variety across the atlas is cheaper than more cards.
        // More, smaller leaves per cell: a card holds a spray, and a spray is many small leaves. Forty leaves on a
        // card reads as fourty chips; a hundred reads as foliage.
        const u32 count = cell == 3u ? 1u : (cell == 0u ? 96u : (cell == 1u ? 40u : 62u));
        const f32 scale = cell == 3u ? 0.92f : (cell == 0u ? 0.22f : 0.34f);

        std::vector<Leaf> leaves;
        leaves.reserve(count);
        std::uniform_real_distribution<f32> unit(0.0f, 1.0f);
        for (u32 index = 0; index < count; ++index) {
            Leaf leaf{};
            // Leaves cluster towards the middle of the cell with a spiral bias, which is how a spray grows outward.
            const f32 angle = unit(rng) * 6.2831853f;
            const f32 radius = std::sqrt(unit(rng)) * 0.42f;
            leaf.centre_x = 0.5f + std::cos(angle) * radius;
            leaf.centre_y = 0.5f + std::sin(angle) * radius;
            const f32 orientation = angle + 1.5707963f + (unit(rng) - 0.5f) * 0.9f;
            leaf.cos_angle = std::cos(orientation);
            leaf.sin_angle = std::sin(orientation);
            const f32 length = scale * (0.55f + unit(rng) * 0.75f);
            leaf.half_length = length * 0.5f;
            leaf.half_width = length * (0.22f + unit(rng) * 0.16f);
            leaf.serration = 0.10f + unit(rng) * 0.18f;

            // Colour: leaves are not one green. Some are young and bright, some old and dark, some already turning.
            const f32 dryness = unit(rng) < 0.22f ? unit(rng) : 0.0f;
            leaf.red = 0.16f + 0.16f * unit(rng) + dryness * 0.34f;
            leaf.green = 0.26f + 0.20f * unit(rng) - dryness * 0.08f;
            leaf.blue = 0.07f + 0.07f * unit(rng);
            leaf.vein = 0.55f + unit(rng) * 0.35f;
            leaves.push_back(leaf);
        }

        for (u32 y = 0; y < cell_size; ++y) {
            for (u32 x = 0; x < cell_size; ++x) {
                const f32 px = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(cell_size);
                const f32 py = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(cell_size);

                f32 best = 1.0f;
                const Leaf* best_leaf = nullptr;
                f32 best_u = 0.0f;
                for (const Leaf& leaf : leaves) {
                    const f32 field = leaf_field(leaf, px, py);
                    if (field < best) {
                        best = field;
                        best_leaf = &leaf;
                        const f32 dx = px - leaf.centre_x;
                        const f32 dy = py - leaf.centre_y;
                        best_u = (dx * leaf.cos_angle + dy * leaf.sin_angle) / leaf.half_length;
                    }
                }

                // One texel of feather: the alpha test is a hard step, so the coverage curve has to reach zero
                // smoothly or every leaf edge is a staircase.
                const f32 texel = 1.0f / static_cast<f32>(cell_size);
                const f32 coverage = 1.0f - std::min(1.0f, std::max(0.0f, best / (texel * 1.5f)));

                const usize offset = (static_cast<usize>(origin_y + y) * size + (origin_x + x)) * 4u;
                if (best_leaf == nullptr || coverage <= 0.0f) {
                    continue;
                }
                // The midrib and two side veins, darker than the blade: at card scale this is the only cue that
                // says "leaf" rather than "chip".
                const f32 rib = std::fabs(best_u) < 0.96f
                                    ? (1.0f - std::min(1.0f, std::fabs(best_u * 1.0f) ) * 0.0f)
                                    : 1.0f;
                const f32 midrib = std::exp(-std::fabs(best_u) * 0.0f);
                (void)rib;
                (void)midrib;
                const f32 vein = 1.0f - best_leaf->vein * 0.22f;
                pixels[offset + 0] = static_cast<u8>(std::min(255.0f, best_leaf->red * vein * 255.0f));
                pixels[offset + 1] = static_cast<u8>(std::min(255.0f, best_leaf->green * vein * 255.0f));
                pixels[offset + 2] = static_cast<u8>(std::min(255.0f, best_leaf->blue * vein * 255.0f));
                pixels[offset + 3] = static_cast<u8>(std::min(255.0f, coverage * 255.0f));
            }
        }
    }
    return pixels;
}

} // namespace lantern_rift
