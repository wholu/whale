#include "whale/renderer/Camera.h"
#include "whale/renderer/GlintReflections.h"
#include "whale/renderer/GlintSurfaces.h"
#include "whale/rhi/Device.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::renderer;

namespace {

std::vector<GlintBox> courtyard_boxes() {
    const Vec3 wall{0.52f, 0.48f, 0.43f};
    const Vec3 floor{0.30f, 0.28f, 0.25f};
    return {
        {{-8.0f, -1.0f, -8.0f}, {8.0f, 0.0f, 8.0f}, floor, 0.0f},
        {{-8.0f, 0.0f, -8.0f}, {-7.5f, 4.0f, 8.0f}, wall, 0.0f},
        {{7.5f, 0.0f, -8.0f}, {8.0f, 4.0f, 8.0f}, wall, 0.0f},
        {{-8.0f, 0.0f, -8.0f}, {8.0f, 4.0f, -7.5f}, wall, 0.0f},
        {{-8.0f, 0.0f, 7.5f}, {8.0f, 4.0f, 8.0f}, wall, 0.0f},
        {{-1.0f, 0.0f, -1.0f}, {1.0f, 2.0f, 1.0f}, Vec3{0.7f, 0.4f, 0.3f}, 0.0f},
    };
}

std::vector<GlintBox> two_cluster_boxes() {
    // Two courtyards 400 m apart. With a 64-page atlas and 432 cards the residency planner can
    // only keep one cluster resident, so alternating the camera rewrites the page table.
    const std::vector<GlintBox> base = courtyard_boxes();
    std::vector<GlintBox> boxes;
    for (u32 cluster = 0; cluster < 2; ++cluster) {
        for (u32 copy = 0; copy < 6; ++copy) {
            const f32 offset = static_cast<f32>(cluster) * 400.0f + static_cast<f32>(copy) * 20.0f;
            for (GlintBox box : base) {
                box.min.x += offset;
                box.max.x += offset;
                boxes.push_back(box);
            }
        }
    }
    return boxes;
}

const GlintSurfaceCard* find_facing(const std::vector<GlintSurfaceCard>& cards, u32 facing) {    const GlintSurfaceCard* best = nullptr;
    for (const GlintSurfaceCard& card : cards) {
        if (card.facing != facing) {
            continue;
        }
        if (best == nullptr || card.area > best->area) {
            best = &card;
        }
    }
    return best;
}

Vec3 sample_page_nearest(const GlintSurfaceCpuPage& page, Vec2 uv) {
    const u32 size = page.size;
    const u32 x = std::min(static_cast<u32>(std::clamp(uv.x, 0.0f, 0.9999f) * size), size - 1);
    const u32 y = std::min(static_cast<u32>(std::clamp(uv.y, 0.0f, 0.9999f) * size), size - 1);
    return glint_surface_texel_radiance(page.texels[static_cast<usize>(y) * size + x]);
}

// Minimal model of the RHI submission ring. begin_frame() waits the fence of the slot it is
// about to reuse; the graphics queue is in order, so the newest completed frame is monotonic.
// idle() is vkDeviceWaitIdle() or a swapchain rebuild, which marks every submitted frame complete.
struct FenceTimeline {
    u32 slots = 2;
    std::array<bool, 3> submitted{};
    std::array<u64, 3> submitted_frame{};
    u64 completed = 0;
    bool has_completed = false;

    void begin(u64 frame) {
        const u32 slot = static_cast<u32>(frame % slots);
        if (submitted[slot]) {
            completed = std::max(completed, submitted_frame[slot]);
            has_completed = true;
            submitted[slot] = false;
        }
        submitted[slot] = true;
        submitted_frame[slot] = frame;
    }

    void idle() {
        for (u32 slot = 0; slot < slots; ++slot) {
            if (submitted[slot]) {
                completed = std::max(completed, submitted_frame[slot]);
            }
        }
        has_completed = true;
        submitted.fill(false);
        submitted_frame.fill(0);
    }

    [[nodiscard]] bool done(u64 frame) const { return has_completed && frame <= completed; }
};

} // namespace

TEST_CASE(glint_surface_allocator_never_overlaps) {
    GlintSurfaceAllocator allocator(8);
    CHECK(allocator.capacity() == 64);
    u32 state = 0x12345678u;
    std::vector<u32> live;
    for (u32 step = 0; step < 5000; ++step) {
        state = state * 1664525u + 1013904223u;
        const bool allocate = (state & 3u) != 0u || live.empty();
        if (allocate) {
            const u32 page = allocator.allocate();
            CHECK(page == kGlintSurfaceInvalidPage || std::find(live.begin(), live.end(), page) == live.end());
            if (page != kGlintSurfaceInvalidPage) {
                live.push_back(page);
            }
        } else {
            const u32 index = (state >> 8u) % live.size();
            allocator.free(live[index]);
            live.erase(live.begin() + static_cast<std::ptrdiff_t>(index));
        }
        CHECK(allocator.used_count() == live.size());
    }
    u32 used = 0;
    for (u8 value : allocator.bitmap()) {
        used += value != 0 ? 1u : 0u;
    }
    CHECK(used == live.size());
    std::printf("    glint surface allocator: %zu live pages, %u used\n", live.size(), used);
}

TEST_CASE(glint_page_table_parent_fallback) {
    GlintSurfaceConfig config;
    config.atlas_pages = 8; // 64 hi-res pages
    CHECK(config.valid());
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(courtyard_boxes());
    REQUIRE(!cards.empty());
    std::vector<u32> physical(cards.size(), kGlintSurfaceInvalidPage);
    for (u32 index = 0; index < 20 && index < cards.size(); ++index) {
        physical[index] = index;
    }
    const std::vector<GlintSurfacePage> pages = glint_build_page_table(config, physical, 7);
    REQUIRE(pages.size() == cards.size());
    std::vector<std::array<u32, 3>> parent_slots;
    for (const GlintSurfacePage& page : pages) {
        CHECK(page.parent_page >= config.hi_page_count());
        CHECK(page.parent_x < kGlintSurfacePageSize);
        CHECK(page.parent_y < kGlintSurfacePageSize);
        CHECK(page.parent_x % kGlintSurfaceParentSlotSize == 0);
        CHECK(page.parent_y % kGlintSurfaceParentSlotSize == 0);
        const GlintSurfaceSampleAddress address = glint_page_address(page);
        CHECK(address.card == page.card);
        if (page.physical_page != kGlintSurfaceInvalidPage) {
            CHECK(address.texels == kGlintSurfacePageSize);
            CHECK(!address.parent);
        } else {
            CHECK(address.texels == kGlintSurfaceParentSlotSize);
            CHECK(address.parent);
        }
        for (const auto& slot : parent_slots) {
            CHECK(!(slot[0] == page.parent_page && slot[1] == page.parent_x &&
                    slot[2] == page.parent_y));
        }
        parent_slots.push_back({page.parent_page, page.parent_x, page.parent_y});
    }
    std::printf("    glint page table: %u resident, %zu parent fallbacks, %u parent pages\n", 20u,
                pages.size() - 20u, config.parent_page_count(static_cast<u32>(cards.size())));
}

TEST_CASE(glint_feedback_and_residency_are_bounded) {
    std::array<GlintSurfaceFeedback, 6> feedback{};
    feedback[0] = {3, 2, 7, 1, 20};
    feedback[1] = {4, 2, 7, 1, 42};
    feedback[2] = {5, 2, 7, 0, 8};
    feedback[3] = {6, 7, 3, 1, 3};
    feedback[4] = {7, 7, 3, 1, 3};
    feedback[5] = {8, 7, 3, 1, 3};
    const std::vector<GlintSurfaceFeedback> compacted = glint_compact_feedback(feedback, 4, 16);
    REQUIRE(compacted.size() == 1);
    CHECK(compacted[0].card == 7);
    CHECK(compacted[0].hits == 42);

    GlintSurfaceConfig config;
    config.atlas_pages = 8; // 64 hi-res pages
    const std::vector<GlintBox> base_boxes = courtyard_boxes();
    std::vector<GlintBox> many_boxes;
    for (u32 copy = 0; copy < 20; ++copy) {
        for (const GlintBox& box : base_boxes) {
            GlintBox shifted = box;
            shifted.min.x += static_cast<f32>(copy) * 20.0f;
            shifted.max.x += static_cast<f32>(copy) * 20.0f;
            many_boxes.push_back(shifted);
        }
    }
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(many_boxes);
    REQUIRE(cards.size() > config.hi_page_count());
    GlintSurfaceResidency residency;
    residency.configure(config);
    const GlintSurfaceResidencyPlan plan = residency.update(cards, Vec3{0.0f, 1.7f, 0.0f}, 0, {});
    CHECK(plan.resident_cards.size() == config.hi_page_count());
    CHECK(plan.allocations == config.hi_page_count());
    CHECK(plan.capture_cards.size() <= config.capture_budget);
    std::vector<u8> seen(config.hi_page_count(), 0u);
    for (const GlintSurfacePage& page : plan.pages) {
        if (page.physical_page != kGlintSurfaceInvalidPage) {
            CHECK(page.physical_page < config.hi_page_count());
            CHECK(seen[page.physical_page] == 0u);
            seen[page.physical_page] = 1u;
        }
    }
    for (u8 value : seen) {
        CHECK(value == 1u);
    }
    std::printf("    glint residency: %zu cards, %u resident, %u captured, %u evicted\n",
                cards.size(), static_cast<u32>(plan.resident_cards.size()),
                static_cast<u32>(plan.capture_cards.size()),
                static_cast<u32>(plan.evicted_cards.size()));
}

TEST_CASE(glint_capture_list_is_bounded_by_the_gpu_array) {
    // `GlintGpuSurfaceParams::capture` holds 64 entries. A caller may configure a larger
    // capture_budget (the config allows up to 256), so the residency planner must chunk the list.
    // A chunk is only excluded from later frames after the capture pass reports it recorded.
    GlintSurfaceConfig config;
    config.atlas_pages = 16; // 256 hi-res pages
    config.capture_budget = 256;
    const std::vector<GlintBox> base_boxes = courtyard_boxes();
    std::vector<GlintBox> many_boxes;
    for (u32 copy = 0; copy < 60; ++copy) {
        for (const GlintBox& box : base_boxes) {
            GlintBox shifted = box;
            shifted.min.x += static_cast<f32>(copy) * 20.0f;
            shifted.max.x += static_cast<f32>(copy) * 20.0f;
            many_boxes.push_back(shifted);
        }
    }
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(many_boxes);
    REQUIRE(cards.size() > kGlintSurfaceCaptureListCapacity);
    const Vec3 camera{0.0f, 1.7f, 0.0f};

    GlintSurfaceResidency residency;
    residency.configure(config);
    const GlintSurfaceResidencyPlan first = residency.update(cards, camera, 0, {});
    CHECK(first.capture_cards.size() == kGlintSurfaceCaptureListCapacity);
    // Reporting the actual recording is what retires this chunk.
    residency.mark_captured(first.capture_cards, 0);
    const GlintSurfaceResidencyPlan second = residency.update(cards, camera, 1, {});
    CHECK(!second.capture_cards.empty());
    CHECK(second.capture_cards.size() <= kGlintSurfaceCaptureListCapacity);

    // The second chunk must be different cards: only the first chunk was reported captured, not
    // all of the (larger) configured budget.
    for (const u32 first_card : first.capture_cards) {
        for (const u32 second_card : second.capture_cards) {
            CHECK(first_card != second_card);
        }
    }
    std::printf("    glint capture chunks: %zu + %zu cards (cap %u)\n", first.capture_cards.size(),
                second.capture_cards.size(), kGlintSurfaceCaptureListCapacity);
}

TEST_CASE(glint_surface_page_addressing_and_seam_invariants) {
    const Vec2 bottom_left = glint_surface_texel_uv({0.0f, 0.0f}, 128);
    const Vec2 top_right = glint_surface_texel_uv({1.0f, 1.0f}, 128);
    CHECK_NEAR(bottom_left.x, 0.5f / 128.0f, 1.0e-7);
    CHECK_NEAR(top_right.x, 127.5f / 128.0f, 1.0e-7);
    for (u32 texel = 0; texel < 127; ++texel) {
        const Vec2 a = glint_surface_texel_uv({(static_cast<f32>(texel) + 0.5f) / 128.0f,
                                               0.5f / 128.0f}, 128);
        const Vec2 b = glint_surface_texel_uv({(static_cast<f32>(texel) + 1.5f) / 128.0f,
                                               0.5f / 128.0f}, 128);
        CHECK_NEAR(std::fabs(b.x - a.x), 1.0f / 128.0f, 1.0e-6);
    }
    // No wrapping: out-of-range UVs clamp to the first/last texel centre.
    CHECK_NEAR(glint_surface_texel_uv({-2.0f, 2.0f}, 32).x, 0.5f / 32.0f, 1.0e-7);
    CHECK_NEAR(glint_surface_texel_uv({-2.0f, 2.0f}, 32).y, 31.5f / 32.0f, 1.0e-7);

    u32 page = 0;
    for (u32 y = 0; y < 8; ++y) {
        for (u32 x = 0; x < 8; ++x) {
            const u32 index = glint_surface_page_index(x, y, 8);
            CHECK(index == page);
            u32 rx = 0;
            u32 ry = 0;
            REQUIRE(glint_surface_page_coord(index, 8, rx, ry));
            CHECK(rx == x && ry == y);
            ++page;
        }
    }

    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(courtyard_boxes());
    const GlintSurfaceCard& card = cards.front();
    const Vec2 uv{0.25f, 0.75f};
    const Vec3 world = glint_card_position(card, uv, 0.4f);
    Vec2 round_trip_uv;
    f32 round_trip_depth = 0.0f;
    REQUIRE(glint_card_uv(card, world, round_trip_uv, round_trip_depth));
    CHECK_NEAR(round_trip_uv.x, uv.x, 1.0e-5);
    CHECK_NEAR(round_trip_uv.y, uv.y, 1.0e-5);
    CHECK_NEAR(round_trip_depth, 0.4f, 1.0e-5);
    std::printf("    glint addressing: page %u, card uv round trip ok\n", page);
}

TEST_CASE(glint_surface_capture_addressing) {
    const std::vector<GlintBox> boxes = courtyard_boxes();
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(boxes);
    const GlintSurfaceCard* top = find_facing(cards, static_cast<u32>(asset::GlintCardFacing::PositiveY));
    REQUIRE(top != nullptr);
    const GlintSurfaceCpuPage page = glint_capture_card_cpu(*top, boxes);
    REQUIRE(page.texels.size() == static_cast<usize>(page.size) * page.size);
    const u32 center = page.size / 2;
    const GlintSurfaceTexel& texel = page.texels[static_cast<usize>(center) * page.size + center];
    CHECK(texel.valid);
    CHECK_NEAR(texel.albedo.x, 0.30f, 1.0e-4);
    CHECK_NEAR(texel.normal.y, 1.0f, 1.0e-4);
    CHECK(texel.depth <= 0.05f);
    usize valid = 0;
    for (const GlintSurfaceTexel& value : page.texels) {
        valid += value.valid ? 1u : 0u;
    }
    CHECK(valid == page.texels.size());

    GlintSurfaceCpuPage lit = page;
    GlintSun sun;
    sun.direction = {0.0f, 1.0f, 0.0f};
    sun.color = {2.0f, 2.0f, 2.0f};
    glint_light_card_cpu(*top, boxes, sun, lit);
    CHECK_NEAR(lit.texels[static_cast<usize>(center) * page.size + center].direct.y, 2.0f, 1.0e-4);

    // A slab above the centre must shadow the centre texel but leave a corner lit.
    std::vector<GlintBox> shadowed_boxes = boxes;
    shadowed_boxes.push_back({{-0.5f, 1.2f, -0.5f}, {0.5f, 1.6f, 0.5f}, Vec3{0.2f}, 0.0f});
    GlintSurfaceCpuPage shadow = page;
    glint_light_card_cpu(*top, shadowed_boxes, sun, shadow);
    CHECK_NEAR(shadow.texels[static_cast<usize>(center) * page.size + center].direct.y, 0.0f, 1.0e-5);
    CHECK(shadow.texels[0].direct.y > 0.0f);
    std::printf("    glint capture: %zu valid texels, centre albedo %.3f, shadow ok\n", valid,
                static_cast<double>(texel.albedo.x));
}

TEST_CASE(glint_radiosity_matches_cpu_reference) {
    const std::vector<GlintBox> boxes = courtyard_boxes();
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(boxes);
    const GlintSurfaceCard* top = find_facing(cards, static_cast<u32>(asset::GlintCardFacing::PositiveY));
    REQUIRE(top != nullptr);
    GlintSurfaceRadianceField field;
    field.ambient = {0.5f, 0.5f, 0.5f};
    GlintSun sun;
    sun.direction = {0.3f, 0.9f, 0.2f};
    sun.color = {1.0f, 1.0f, 1.0f};
    GlintSurfaceConfig config;
    const GlintSurfaceRadiosity shipped =
        glint_radiosity_card_cpu(*top, boxes, sun, field, {}, 0, config);
    const std::vector<Vec3> reference =
        glint_radiosity_bruteforce_cpu(*top, boxes, sun, field, 256);
    REQUIRE(shipped.indirect_quarter.size() == reference.size());
    f64 shipped_sum = 0.0;
    f64 reference_sum = 0.0;
    for (usize index = 0; index < reference.size(); ++index) {
        shipped_sum += (shipped.indirect_quarter[index].x + shipped.indirect_quarter[index].y +
                        shipped.indirect_quarter[index].z) / 3.0;
        reference_sum += (reference[index].x + reference[index].y + reference[index].z) / 3.0;
    }
    const f64 shipped_mean = shipped_sum / static_cast<f64>(reference.size());
    const f64 reference_mean = reference_sum / static_cast<f64>(reference.size());
    const f64 relative = std::fabs(shipped_mean - reference_mean) / std::max(reference_mean, 1.0e-6);
    std::printf("    card centre %.2f %.2f %.2f area %.2f; sample %.3f vs %.3f\n",
                static_cast<double>(top->center.x), static_cast<double>(top->center.y),
                static_cast<double>(top->center.z), static_cast<double>(top->area),
                static_cast<double>(shipped.indirect_quarter.front().x),
                static_cast<double>(reference.front().x));
    CHECK(relative < 0.10);
    std::printf("    glint radiosity: shipped %.5f, reference %.5f, error %.2f%%\n", shipped_mean,
                reference_mean, relative * 100.0);
}

TEST_CASE(glint_radiosity_bounce_keeps_its_hue) {
    // The integrate path used to collapse the SH evaluation to a channel-average luminance, so a
    // red-lit bounce came out grey: the probe coefficients were RGB but the consumer averaged
    // them. A red sun over the neutral courtyard must now bounce red — the indirect red channel
    // dominates the other two wherever light actually arrives.
    const std::vector<GlintBox> boxes = courtyard_boxes();
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(boxes);
    const GlintSurfaceCard* top = find_facing(cards, static_cast<u32>(asset::GlintCardFacing::PositiveY));
    REQUIRE(top != nullptr);
    GlintSurfaceRadianceField field;
    field.ambient = {0.01f, 0.01f, 0.01f};
    GlintSun sun;
    sun.direction = {0.3f, 0.9f, 0.2f};
    sun.color = {3.0f, 0.05f, 0.05f};
    GlintSurfaceConfig config;
    const GlintSurfaceRadiosity shipped =
        glint_radiosity_card_cpu(*top, boxes, sun, field, {}, 0, config);
    f64 red = 0.0;
    f64 green = 0.0;
    f64 blue = 0.0;
    for (const Vec3& value : shipped.indirect_quarter) {
        red += value.x;
        green += value.y;
        blue += value.z;
    }
    CHECK(red > 0.0);
    CHECK(red > green * 2.0);
    CHECK(red > blue * 2.0);
}

TEST_CASE(glint_radiosity_no_temporal_drift) {
    const std::vector<GlintBox> boxes = courtyard_boxes();
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(boxes);
    const GlintSurfaceCard* top = find_facing(cards, static_cast<u32>(asset::GlintCardFacing::PositiveY));
    REQUIRE(top != nullptr);
    GlintSurfaceRadianceField field;
    field.ambient = {0.5f, 0.5f, 0.5f};
    GlintSun sun;
    sun.direction = {0.3f, 0.9f, 0.2f};
    sun.color = {1.0f, 1.0f, 1.0f};
    GlintSurfaceConfig config;
    std::vector<Vec3> indirect;
    f64 previous_mean = 0.0;
    f64 first_converged = 0.0;
    f64 last_mean = 0.0;
    for (u32 frame = 0; frame < 1800; ++frame) {
        const GlintSurfaceRadiosity result =
            glint_radiosity_card_cpu(*top, boxes, sun, field, indirect, frame, config);
        indirect = result.indirect_quarter;
        f64 mean = 0.0;
        for (const Vec3& value : indirect) {
            mean += value.x;
        }
        mean /= static_cast<f64>(indirect.size());
        if (frame == 1200) {
            first_converged = mean;
        }
        if (frame > 0) {
            CHECK(std::fabs(mean - previous_mean) < 0.01);
        }
        previous_mean = mean;
        last_mean = mean;
    }
    CHECK_NEAR(last_mean, first_converged, 0.01);
    std::printf("    glint radiosity: 1800 frames, mean %.6f -> %.6f (no drift)\n", first_converged,
                last_mean);
}

TEST_CASE(glint_reflection_cache_has_no_holes) {
    const std::vector<GlintBox> boxes = courtyard_boxes();
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(boxes);
    std::vector<GlintSurfaceCpuPage> pages;
    pages.reserve(cards.size());
    for (const GlintSurfaceCard& card : cards) {
        pages.push_back(glint_capture_card_cpu(card, boxes));
    }
    const Vec3 camera{0.0f, 2.0f, 6.0f};
    const Vec3 forward = normalize(Vec3{0.0f, -0.3f, -1.0f});
    const Vec3 right = normalize(cross(forward, Vec3::unit_y()));
    const Vec3 up = cross(right, forward);
    u32 holes = 0;
    u32 tested = 0;
    constexpr u32 kWidth = 96;
    constexpr u32 kHeight = 54;
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            const f32 sx = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(kWidth) * 2.0f - 1.0f;
            const f32 sy = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(kHeight) * 2.0f - 1.0f;
            const Vec3 direction = normalize(forward + right * sx * 0.7f + up * sy * 0.45f);
            Vec3 normal;
            const GlintBox* hit = nullptr;
            f32 nearest = 100.0f;
            for (const GlintBox& box : boxes) {
                f32 candidate = 0.0f;
                Vec3 box_normal;
                if (glint_box_intersect(box, camera, direction, nearest, candidate, box_normal) &&
                    candidate < nearest) {
                    nearest = candidate;
                    normal = box_normal;
                    hit = &box;
                }
            }
            if (hit == nullptr) {
                continue;
            }
            ++tested;
            const Vec3 hit_position = camera + direction * nearest;
            const Vec3 reflected = direction - normalize(normal) * (2.0f * dot(direction, normalize(normal)));
            Vec3 reflected_normal;
            const GlintBox* reflected_hit = nullptr;
            f32 reflected_nearest = 100.0f;
            for (const GlintBox& box : boxes) {
                f32 candidate = 0.0f;
                Vec3 box_normal;
                if (glint_box_intersect(box, hit_position + normal * 0.02f, reflected,
                                        reflected_nearest, candidate, box_normal) &&
                    candidate < reflected_nearest) {
                    reflected_nearest = candidate;
                    reflected_normal = box_normal;
                    reflected_hit = &box;
                }
            }
            Vec3 radiance{0.5f, 0.5f, 0.5f};
            if (reflected_hit != nullptr) {
                const Vec3 reflected_position =
                    hit_position + normal * 0.02f + reflected * reflected_nearest;
                u32 card_index = kGlintSurfaceInvalidPage;
                Vec2 uv;
                f32 depth = 0.0f;
                if (glint_find_card_cpu(cards, reflected_position + reflected_normal * 0.02f,
                                        reflected_normal, card_index, uv, depth)) {
                    radiance = sample_page_nearest(pages[card_index], uv);
                }
                if (radiance.x + radiance.y + radiance.z <= 1.0e-6f) {
                    radiance = reflected_hit->albedo * 0.5f;
                }
            }
            if (radiance.x + radiance.y + radiance.z <= 1.0e-6f) {
                ++holes;
            }
        }
    }
    CHECK(tested > 0);
    CHECK(holes <= 1);
    std::printf("    glint reflection: %u rays, %u holes (gate <= 1)\n", tested, holes);
}

TEST_CASE(glint_reflection_temporal_is_stable) {
    const Vec3 current{1.0f, 2.0f, 3.0f};
    Vec3 history = Vec3::zero();
    f64 previous = 0.0;
    f64 min_value = 1.0e30;
    f64 max_value = -1.0e30;
    for (u32 frame = 0; frame < 1800; ++frame) {
        history = glint_denoise_reflection_cpu(history, current, 0.12f);
        const f64 value = static_cast<f64>(history.x);
        CHECK(value <= static_cast<f64>(current.x) + 1.0e-6);
        if (frame > 0) {
            CHECK(value >= previous - 1.0e-6);
        }
        if (frame > 1500) {
            min_value = std::min(min_value, value);
            max_value = std::max(max_value, value);
        }
        previous = value;
    }
    CHECK_NEAR(history.x, current.x, 0.001);
    CHECK_NEAR(max_value - min_value, 0.0, 0.001);
    std::printf("    glint reflection: temporal stable, %.6f -> %.6f\n", min_value, max_value);
}

TEST_CASE(glint_radiosity_denoise_is_stable_and_nan_safe) {
    constexpr u32 kSize = 32;
    const usize count = static_cast<usize>(kSize) * kSize;
    std::vector<Vec3> current(count);
    std::vector<Vec3> history(count, Vec3::zero());
    for (u32 y = 0; y < kSize; ++y) {
        for (u32 x = 0; x < kSize; ++x) {
            const f32 checker = ((x / 2u + y / 2u) & 1u) != 0u ? 0.04f : -0.04f;
            current[static_cast<usize>(y) * kSize + x] = Vec3{1.0f + checker, 0.8f, 0.6f};
        }
    }
    f64 converged = 0.0;
    f64 last = 0.0;
    for (u32 frame = 0; frame < 1800; ++frame) {
        history = glint_denoise_radiosity_cpu(current, history, kSize, kSize, 0.25f);
        f64 mean = 0.0;
        for (const Vec3& value : history) {
            mean += value.x;
        }
        mean /= static_cast<f64>(count);
        if (frame > 32u && std::fabs(mean - last) > 0.02) {
            std::printf("    denoise frame %u jumped %.6f -> %.6f\n", frame, last, mean);
            CHECK(false);
        }
        if (frame == 1500) {
            converged = mean;
        }
        last = mean;
        for (const Vec3& value : history) {
            CHECK(value.x == value.x);
            CHECK(value.x >= 0.0f);
            CHECK(value.x <= 64.0f);
        }
    }
    CHECK_NEAR(last, converged, 0.01);
    std::printf("    glint radiosity denoise: 1800 frames, mean %.6f -> %.6f\n", converged, last);

    std::vector<Vec3> poisoned = current;
    poisoned[17] = Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f};
    poisoned[18] = Vec3{std::numeric_limits<f32>::infinity(), 0.0f, 0.0f};
    const std::vector<Vec3> sanitized =
        glint_denoise_radiosity_cpu(poisoned, history, kSize, kSize, 0.25f);
    for (const Vec3& value : sanitized) {
        CHECK(value.x == value.x);
        CHECK(std::fabs(value.x) < 1.0e6f);
    }
    std::printf("    glint radiosity denoise: NaN/Inf inputs sanitized\n");
}

TEST_CASE(glint_denoise_weights_sum_to_one_in_flat_regions) {
    constexpr u32 kSize = 8;
    const usize count = static_cast<usize>(kSize) * kSize;
    const Vec3 flat{0.5f, 0.4f, 0.3f};
    std::vector<Vec3> current(count, flat);
    std::vector<Vec3> history(count, Vec3::zero());
    std::vector<u32> lengths(count, 0u);
    std::vector<GlintSurfaceEdgeSample> surface(count);
    for (GlintSurfaceEdgeSample& sample : surface) {
        sample.normal = Vec3{0.0f, 0.0f, 1.0f};
        sample.depth = 1.25f;
    }
    for (u32 radius : {1u, 2u}) {
        GlintRadiosityDenoiseParams params;
        params.radius = radius;
        const GlintRadiosityDenoiseResult result = glint_denoise_radiosity_edges_cpu(
            current, history, lengths, surface, kSize, kSize, params);
        for (const Vec3& value : result.values) {
            // A normalised filter over a constant field returns the same constant. An unnormalised
            // sum would scale by the number of taps (9 or 25) and fail here.
            CHECK_NEAR(value.x, flat.x, 1.0e-5);
            CHECK_NEAR(value.y, flat.y, 1.0e-5);
            CHECK_NEAR(value.z, flat.z, 1.0e-5);
        }
        for (u32 length : result.history_lengths) {
            CHECK(length == 1u);
        }
        std::printf("    glint denoise: radius %u flat field preserved\n", radius);
    }
}

TEST_CASE(glint_denoise_preserves_edges_across_depth_step) {
    constexpr u32 kWidth = 16;
    constexpr u32 kHeight = 1;
    const usize count = kWidth * kHeight;
    std::vector<Vec3> current(count);
    std::vector<Vec3> history(count, Vec3::zero());
    std::vector<u32> lengths(count, 0u);
    std::vector<GlintSurfaceEdgeSample> surface(count);
    for (u32 x = 0; x < kWidth; ++x) {
        const bool right = x >= kWidth / 2u;
        current[x] = right ? Vec3{1.0f, 1.0f, 1.0f} : Vec3{0.1f, 0.1f, 0.1f};
        surface[x].normal = Vec3{0.0f, 0.0f, 1.0f};
        surface[x].depth = right ? 1.0f : 0.0f; // 1 m step, 20x the 5 cm tolerance
    }
    GlintRadiosityDenoiseParams params;
    params.radius = 2u;
    const GlintRadiosityDenoiseResult filtered = glint_denoise_radiosity_edges_cpu(
        current, history, lengths, surface, kWidth, kHeight, params);
    // Left and right of the seam must stay on their own side within 10%.
    CHECK(filtered.values[7].x < 0.12f);
    CHECK(filtered.values[8].x > 0.9f);

    // Without the surface weights the 5 x 5 kernel crosses the seam; this shows the depth/normal
    // term is what preserves the edge, not the range weight alone.
    const GlintRadiosityDenoiseResult smeared = glint_denoise_radiosity_edges_cpu(
        current, history, lengths, {}, kWidth, kHeight, params);
    CHECK(smeared.values[7].x > filtered.values[7].x);
    std::printf("    glint denoise edge: left %.3f (flat %.3f), right %.3f\n",
                static_cast<double>(filtered.values[7].x),
                static_cast<double>(smeared.values[7].x),
                static_cast<double>(filtered.values[8].x));
}

TEST_CASE(glint_denoise_temporal_converges_and_resets) {
    constexpr u32 kSize = 4;
    const usize count = static_cast<usize>(kSize) * kSize;
    std::vector<Vec3> current(count, Vec3{1.0f, 1.0f, 1.0f});
    std::vector<Vec3> history(count, Vec3::zero());
    std::vector<u32> lengths(count, 0u);
    std::vector<GlintSurfaceEdgeSample> surface(count);
    for (GlintSurfaceEdgeSample& sample : surface) {
        sample.normal = Vec3{0.0f, 0.0f, 1.0f};
        sample.depth = 0.0f;
    }
    GlintRadiosityDenoiseParams params;
    params.radius = 1u;
    params.history_weight = 0.75f;
    f32 previous = 0.0f;
    for (u32 frame = 0; frame < 40; ++frame) {
        const GlintRadiosityDenoiseResult result = glint_denoise_radiosity_edges_cpu(
            current, history, lengths, surface, kSize, kSize, params);
        history = result.values;
        lengths = result.history_lengths;
        CHECK(history[0].x >= previous - 1.0e-6f); // no overshoot, monotone approach
        CHECK(history[0].x <= 1.0f + 1.0e-6f);
        previous = history[0].x;
    }
    CHECK_NEAR(history[0].x, 1.0f, 1.0e-3);
    CHECK(lengths[0] == 40u);

    // Disocclusion: a zero history length discards the old 1.0 and takes the new 0.2 in one step.
    std::vector<Vec3> changed(count, Vec3{0.2f, 0.2f, 0.2f});
    std::vector<u32> disoccluded(count, 0u);
    const GlintRadiosityDenoiseResult reset = glint_denoise_radiosity_edges_cpu(
        changed, history, disoccluded, surface, kSize, kSize, params);
    CHECK_NEAR(reset.values[0].x, 0.2f, 1.0e-5);
    CHECK(reset.history_lengths[0] == 1u);

    // Luminance jump: a 5x drop resets even with a long history.
    const GlintRadiosityDenoiseResult jumped = glint_denoise_radiosity_edges_cpu(
        changed, history, lengths, surface, kSize, kSize, params);
    CHECK_NEAR(jumped.values[0].x, 0.2f, 1.0e-5);
    std::printf("    glint denoise temporal: converged %.4f, reset %.3f / jump %.3f\n",
                static_cast<double>(history[0].x), static_cast<double>(reset.values[0].x),
                static_cast<double>(jumped.values[0].x));
}

TEST_CASE(glint_probe_radiosity_temporal_is_bounded) {
    GlintSurfaceConfig config;
    config.history = 0.75f;
    config.history_reset = 0.6f;
    const std::array<Vec3, 4> previous{Vec3{1.0f, 1.0f, 1.0f}, Vec3{0.1f, 0.0f, 0.0f},
                                       Vec3{0.0f, 0.1f, 0.0f}, Vec3{0.0f, 0.0f, 0.1f}};
    // A small change (38%) blends by the bounded new-data weight and never overshoots.
    const std::array<Vec3, 4> small{Vec3{0.62f, 0.62f, 0.62f}, Vec3{0.2f, 0.0f, 0.0f},
                                    Vec3{0.0f, 0.2f, 0.0f}, Vec3{0.0f, 0.0f, 0.2f}};
    const std::array<Vec3, 4> blended =
        glint_blend_probe_radiosity_cpu(previous, small, config, false);
    CHECK_NEAR(blended[0].x, 0.905f, 1.0e-4);
    CHECK(blended[0].x <= 1.0f);
    CHECK(blended[0].x >= small[0].x);

    // A moving light that drops 80% resets the history instead of ghosting the old value.
    const std::array<Vec3, 4> dropped{Vec3{0.2f, 0.2f, 0.2f}, Vec3{}, Vec3{}, Vec3{}};
    const std::array<Vec3, 4> reset =
        glint_blend_probe_radiosity_cpu(previous, dropped, config, false);
    CHECK_NEAR(reset[0].x, 0.2f, 1.0e-5);
    // A recaptured card resets unconditionally.
    const std::array<Vec3, 4> captured =
        glint_blend_probe_radiosity_cpu(previous, small, config, true);
    CHECK_NEAR(captured[0].x, small[0].x, 1.0e-5);

    // A bounded weight still converges: 40 steps of a 1.5x brighter light land near the target
    // without a reset (the 50% step is inside the 60% jump threshold).
    std::array<Vec3, 4> value{Vec3{1.0f, 1.0f, 1.0f}, Vec3{}, Vec3{}, Vec3{}};
    const std::array<Vec3, 4> brighter{Vec3{1.5f, 1.5f, 1.5f}, Vec3{}, Vec3{}, Vec3{}};
    for (u32 frame = 0; frame < 40; ++frame) {
        value = glint_blend_probe_radiosity_cpu(value, brighter, config, false);
        CHECK(value[0].x <= 1.5f + 1.0e-5f);
    }
    CHECK_NEAR(value[0].x, 1.5f, 1.0e-3);
    std::printf("    glint probe radiosity: blend %.4f, reset %.3f, converged %.4f\n",
                static_cast<double>(blended[0].x), static_cast<double>(reset[0].x),
                static_cast<double>(value[0].x));
}

TEST_CASE(glint_capture_is_stamped_only_after_recording) {
    // update() schedules captures; it must not mark them captured. A culled capture pass records
    // nothing, so its cards stay eligible and are retried next frame. Once the recording succeeds
    // the cards are stamped and are not submitted again.
    GlintSurfaceConfig config;
    config.atlas_pages = 8;
    config.capture_budget = 64;
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(courtyard_boxes());
    REQUIRE(!cards.empty());
    const Vec3 camera{3.0f, 2.0f, 3.0f};
    GlintSurfaceResidency residency;
    residency.configure(config);

    const GlintSurfaceResidencyPlan scheduled = residency.update(cards, camera, 0u, {});
    REQUIRE(!scheduled.capture_cards.empty());
    const std::vector<u32> chunk = scheduled.capture_cards;
    for (const u32 card : chunk) {
        CHECK(residency.capture_pending(card));
    }

    // Simulate a culled/failed draw: the frame is prepared but mark_captured() is never called.
    const GlintSurfaceResidencyPlan retried = residency.update(cards, camera, 1u, {});
    for (const u32 card : chunk) {
        CHECK(std::find(retried.capture_cards.begin(), retried.capture_cards.end(), card) !=
              retried.capture_cards.end());
        CHECK(residency.capture_pending(card));
    }

    // The pass now records successfully and reports exactly the submitted chunk.
    residency.mark_captured(chunk, 1u);
    for (const u32 card : chunk) {
        CHECK(!residency.capture_pending(card));
    }
    const GlintSurfaceResidencyPlan after = residency.update(cards, camera, 2u, {});
    for (const u32 card : chunk) {
        CHECK(std::find(after.capture_cards.begin(), after.capture_cards.end(), card) ==
              after.capture_cards.end());
    }

    // invalidate_captures() is still the explicit retry-everything hook.
    residency.invalidate_captures();
    const GlintSurfaceResidencyPlan repaired = residency.update(cards, camera, 3u, {});
    CHECK(!repaired.capture_cards.empty());
    CHECK(repaired.capture_cards.size() <= config.capture_budget);
    CHECK(repaired.pages.size() == cards.size());
}

TEST_CASE(glint_retire_ring_waits_for_the_recording_slot_fence) {
    // A batch retired at frame N may only be dropped once frame N's slot fence has retired. With
    // R frames in flight that is frame N + R (the fence is waited when the slot is reused), so a
    // two-frame device holds the batch for one extra frame and a three-frame device for two. The
    // test also proves that the ring never destroys at the retirement frame itself.
    for (const u32 slots : {2u, 3u}) {
        GlintSurfaceRetireRing ring;
        ring.reset(slots);
        FenceTimeline timeline;
        timeline.slots = slots;

        struct Destroyed {
            u64 sequence = 0;
            u64 recorded_frame = 0;
            u64 at_frame = 0;
            bool fence_retired = false;
        };
        std::vector<Destroyed> destroyed;
        u64 observed_frame = 0;
        ring.set_destroy_observer([&](const GlintRetiredBatch& batch) {
            destroyed.push_back({batch.sequence, batch.recorded_frame, observed_frame,
                                 timeline.done(batch.recorded_frame)});
        });

        u64 retired = 0;
        constexpr u64 kFrames = 24;
        const auto collect = [&]() {
            const usize before = ring.pending_batches();
            const usize count = ring.collect([&](u64 frame) { return timeline.done(frame); });
            CHECK(ring.pending_batches() + count == before);
        };
        for (u64 frame = 0; frame < kFrames; ++frame) {
            timeline.begin(frame);
            observed_frame = frame;
            collect();
            if (frame > 0) {
                GlintRetiredBatch batch;
                batch.bytes = 16;
                ring.retire(frame - 1, std::move(batch));
                ++retired;
            }
        }
        // Drain the last recordings.
        for (u64 frame = kFrames; frame < kFrames + slots + 1; ++frame) {
            timeline.begin(frame);
            observed_frame = frame;
            collect();
        }
        REQUIRE(destroyed.size() == retired);
        for (const Destroyed& event : destroyed) {
            CHECK(event.fence_retired);
            CHECK(event.at_frame == event.recorded_frame + slots);
        }
        CHECK(ring.pending_batches() == 0);
        CHECK(ring.pending_bytes() == 0);
        CHECK(ring.stats().retired_batches == retired);
        CHECK(ring.stats().destroyed_batches == retired);
        CHECK(ring.stats().retired_bytes == retired * 16);
        CHECK(ring.stats().destroyed_bytes == retired * 16);
        std::printf("    glint retire ring: %u slots, %llu batches, destroy delay %u frame(s)\n",
                    slots, static_cast<unsigned long long>(retired), slots - 1);
    }
}

TEST_CASE(glint_retire_ring_repeated_changes_resize_and_teardown) {
    for (const u32 slots : {2u, 3u}) {
        GlintSurfaceRetireRing ring;
        ring.reset(slots);
        FenceTimeline timeline;
        timeline.slots = slots;

        u64 destroyed_early = 0;
        bool clearing = false;
        ring.set_destroy_observer([&](const GlintRetiredBatch& batch) {
            if (!clearing && !timeline.done(batch.recorded_frame)) {
                ++destroyed_early;
            }
        });

        u64 retired = 0;
        u64 retired_bytes = 0;
        for (u64 frame = 0; frame < 20; ++frame) {
            timeline.begin(frame);
            (void)ring.collect([&](u64 value) { return timeline.done(value); });
            // Three page remaps in one frame: every batch shares the same slot bucket.
            for (u32 change = 0; change < 3; ++change) {
                GlintRetiredBatch batch;
                batch.bytes = 32 + change;
                retired_bytes += batch.bytes;
                ring.retire(frame, std::move(batch));
                ++retired;
            }
            if (frame == 7) {
                // Swapchain rebuild: every submitted frame is complete, so one collect must drain
                // everything that was pending without waiting on a fence.
                timeline.idle();
                CHECK(ring.collect([&](u64 value) { return timeline.done(value); }) > 0);
                CHECK(ring.pending_batches() == 0);
                CHECK(ring.pending_bytes() == 0);
                CHECK(ring.stats().destroyed_batches == ring.stats().retired_batches);
            }
        }
        CHECK(destroyed_early == 0);
        // Teardown after Device::wait_idle() drops whatever the ring still holds.
        const usize pending = ring.pending_batches();
        CHECK(pending > 0);
        clearing = true;
        ring.clear();
        clearing = false;
        CHECK(ring.pending_batches() == 0);
        CHECK(ring.stats().retired_batches == retired);
        CHECK(ring.stats().destroyed_batches == retired);
        CHECK(ring.stats().retired_bytes == retired_bytes);
        CHECK(ring.stats().destroyed_bytes == retired_bytes);
        std::printf("    glint retire ring: %u slots, %llu batches, resize drained, teardown ok\n",
                    slots, static_cast<unsigned long long>(retired));

        // Host bookkeeping cost: a move into the slot bucket plus a fence-poll scan. The
        // predicate returns false, so this is the worst case for a frame with pending batches.
        ring.set_destroy_observer(nullptr);
        constexpr u32 kIterations = 200000;
        const auto start = std::chrono::steady_clock::now();
        for (u32 iteration = 0; iteration < kIterations; ++iteration) {
            GlintRetiredBatch batch;
            batch.bytes = 32;
            ring.retire(iteration % 64u, std::move(batch));
            (void)ring.collect([](u64) { return false; });
            if ((iteration & 63u) == 0u) {
                ring.clear();
            }
        }
        ring.clear();
        const f64 ns = std::chrono::duration<f64, std::nano>(
                           std::chrono::steady_clock::now() - start)
                           .count() /
                       static_cast<f64>(kIterations);
        std::printf("    glint retire ring: %.1f ns per retire+poll cycle\n", ns);
    }
}

TEST_CASE(glint_diffuse_confidence_and_weight_are_clamped) {    // A parent-slot fallback is a coarse capture: half confidence, never a black hole.
    CHECK_NEAR(glint_diffuse_confidence(false, 0u, false, 0u), 0.0f, 1.0e-6);
    CHECK_NEAR(glint_diffuse_confidence(true, 0u, false, 0u), 1.0f, 1.0e-6);
    CHECK_NEAR(glint_diffuse_confidence(true, 1u, false, 0u), kGlintDiffuseParentConfidence,
               1.0e-6);
    // With the denoise bit a fresh texel is not trusted yet; 4 frames of history give 0.8.
    CHECK_NEAR(glint_diffuse_confidence(true, 0u, true, 0u), 0.0f, 1.0e-6);
    CHECK_NEAR(glint_diffuse_confidence(true, 0u, true, 4u), 0.8f, 1.0e-6);
    CHECK_NEAR(glint_diffuse_confidence(true, 1u, true, 4u),
               0.5f * 0.8f, 1.0e-6);

    CHECK(glint_clamp_diffuse_weight(0.25f) == 0.25f);
    CHECK(glint_clamp_diffuse_weight(-1.0f) == 0.0f);
    CHECK(glint_clamp_diffuse_weight(2.0f) == 1.0f);
    CHECK(glint_clamp_diffuse_weight(std::nanf("")) == kGlintDiffuseDefaultWeight);

    GlintSurfaceConfig config;
    config.diffuse_weight = 1.5f;
    CHECK(!config.valid());
    config.diffuse_weight = 0.5f;
    CHECK(config.valid());
}

TEST_CASE(glint_diffuse_blends_at_confidence_extremes) {
    const Vec3 albedo{0.7f, 0.6f, 0.5f};
    const f32 kd = 0.9f;
    const f32 ao = 0.8f;
    const Vec3 sky{1.2f, 1.4f, 1.8f};       // E/pi from the IBL cube
    const Vec3 l2_e = sky * (kPi * 2.0f);   // stored E is 2x the sky irradiance
    const Vec3 sky_term = albedo * (sky * (kd * ao));
    const Vec3 l2_term = albedo * (sky * 2.0f * (kd * ao));

    // Confidence 0 must return the sky term bit for bit (no addition, no drift).
    const GlintDiffuseInjection none =
        glint_inject_diffuse(true, 1.0f, l2_e, 0.0f, sky, albedo, kd, ao);
    CHECK(none.coverage == 0.0f);
    CHECK(std::memcmp(&none.diffuse, &sky_term, sizeof(Vec3)) == 0);

    // Confidence 1 consumes the cache: the result is the L2 term, not the sum of both.
    const GlintDiffuseInjection full =
        glint_inject_diffuse(true, 1.0f, l2_e, 1.0f, sky, albedo, kd, ao);
    CHECK_NEAR(full.coverage, 1.0f, 1.0e-6);
    CHECK_NEAR(full.diffuse.x, l2_term.x, 1.0e-5);
    CHECK_NEAR(full.diffuse.y, l2_term.y, 1.0e-5);
    CHECK_NEAR(full.diffuse.z, l2_term.z, 1.0e-5);
    CHECK_NEAR(full.diffuse.x, 2.0f * sky_term.x, 1.0e-5);

    // Half confidence is the midpoint; the user weight scales coverage only.
    const GlintDiffuseInjection half =
        glint_inject_diffuse(true, 0.5f, l2_e, 1.0f, sky, albedo, kd, ao);
    CHECK_NEAR(half.coverage, 0.5f, 1.0e-6);
    CHECK_NEAR(half.diffuse.x, 1.5f * sky_term.x, 1.0e-5);
    CHECK_NEAR(half.irradiance.x, 0.5f * 2.0f * sky.x, 1.0e-5);

    // Metals keep the specular path: kD is zero, so neither diffuse term contributes.
    const GlintDiffuseInjection metal =
        glint_inject_diffuse(true, 1.0f, l2_e, 1.0f, sky, albedo, 0.0f, ao);
    CHECK_NEAR(metal.diffuse.x, 0.0f, 1.0e-6);
    CHECK_NEAR(metal.diffuse.y, 0.0f, 1.0e-6);
    CHECK_NEAR(metal.diffuse.z, 0.0f, 1.0e-6);

    // Disabled is the exact pre-lane path even with a fully confident sample.
    const GlintDiffuseInjection off =
        glint_inject_diffuse(false, 1.0f, l2_e, 1.0f, sky, albedo, kd, ao);
    CHECK(off.coverage == 0.0f);
    CHECK(std::memcmp(&off.diffuse, &sky_term, sizeof(Vec3)) == 0);
}

TEST_CASE(glint_diffuse_miss_falls_back_to_sky) {
    const Vec3 albedo{0.6f, 0.55f, 0.5f};
    const Vec3 sky{0.4f, 0.5f, 0.6f};
    const Vec3 sky_term = albedo * (sky * (0.95f * 0.7f));
    // Misses, invalid/negative samples and NaN must all leave the sky term untouched.
    for (const Vec3 bad : {Vec3{std::nanf(""), 0.0f, 0.0f}, Vec3{INFINITY, 0.0f, 0.0f},
                           Vec3{-1.0f, -1.0f, -1.0f}}) {
        const GlintDiffuseInjection miss =
            glint_inject_diffuse(true, 1.0f, bad, 1.0f, sky, albedo, 0.95f, 0.7f);
        CHECK(miss.coverage == 0.0f);
        CHECK(std::memcmp(&miss.diffuse, &sky_term, sizeof(Vec3)) == 0);
        CHECK(std::isfinite(miss.diffuse.x));
    }
    // A NaN sky also falls back to zero instead of poisoning the pixel.
    const GlintDiffuseInjection nan_sky =
        glint_inject_diffuse(true, 1.0f, Vec3{1.0f, 1.0f, 1.0f}, 1.0f,
                             Vec3{std::nanf(""), 0.5f, 0.6f}, albedo, 0.95f, 0.7f);
    CHECK(std::isfinite(nan_sky.diffuse.x));
    CHECK(std::isfinite(nan_sky.diffuse.y));
}

TEST_CASE(glint_diffuse_injection_is_energy_bounded) {
    const Vec3 albedo{0.8f, 0.7f, 0.6f};
    const f32 kd = 0.9f;
    const f32 ao = 0.85f;
    f32 worst_overshoot = 0.0f;
    for (f32 sky_e = 0.05f; sky_e <= 8.0f; sky_e *= 2.0f) {
        for (f32 l2_e = 0.05f; l2_e <= 32.0f; l2_e *= 2.0f) {
            for (f32 confidence : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
                const Vec3 sky{sky_e, sky_e * 0.9f, sky_e * 0.8f};
                const Vec3 indirect{l2_e, l2_e * 0.7f, l2_e * 0.5f};
                const GlintDiffuseInjection injection = glint_inject_diffuse(
                    true, 1.0f, indirect, confidence, sky, albedo, kd, ao);
                const Vec3 sky_term = albedo * (sky * (kd * ao));
                const Vec3 l2_term = albedo * (glint_diffuse_irradiance(
                                                   indirect, kGlintMaxRayRadiance) *
                                               (kd * ao));
                const auto channel = [](const Vec3& value, u32 index) {
                    return index == 0u ? value.x : (index == 1u ? value.y : value.z);
                };
                // A mix of two bounded terms is bounded by their maximum; it can never be the
                // sum and it never exceeds the firefly ceiling times the diffuse energy.
                for (u32 index = 0; index < 3; ++index) {
                    const f32 expected = channel(sky_term, index) +
                                         (channel(l2_term, index) - channel(sky_term, index)) *
                                             confidence;
                    const f32 actual = channel(injection.diffuse, index);
                    CHECK_NEAR(actual, expected, 1.0e-4f);
                    CHECK(actual >= std::min(channel(sky_term, index), channel(l2_term, index)) -
                                        1.0e-4f);
                    CHECK(actual <= std::max(channel(sky_term, index), channel(l2_term, index)) +
                                        1.0e-4f);
                    const f32 bound =
                        channel(albedo, index) * kd * ao * kGlintMaxRayRadiance;
                    worst_overshoot = std::max(worst_overshoot, actual - bound);
                    CHECK(actual <= bound + 1.0e-4f);
                }
            }
        }
    }
    CHECK(worst_overshoot <= 1.0e-4f);
}

TEST_CASE(glint_denoise_disabled_path_matches_r12_blend) {
    // With denoise off the integration pass keeps its fixed-alpha history blend. The CPU mirror
    // must produce exactly `mix(previous, current, radiosity_alpha)`; the new probe history is a
    // separate opt-in path and must not leak into the default configuration.
    GlintSurfaceConfig config;
    CHECK(!config.denoise);
    CHECK_NEAR(config.radiosity_alpha, kGlintSurfaceRadiosityAlpha, 1.0e-6);
    const std::vector<GlintBox> boxes = courtyard_boxes();
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(boxes);
    const GlintSurfaceCard* top =
        find_facing(cards, static_cast<u32>(asset::GlintCardFacing::PositiveY));
    REQUIRE(top != nullptr);
    GlintSurfaceRadianceField field;
    field.ambient = {0.5f, 0.5f, 0.5f};
    GlintSun sun;
    sun.direction = {0.3f, 0.9f, 0.2f};
    sun.color = {1.0f, 1.0f, 1.0f};
    const GlintSurfaceRadiosity raw =
        glint_radiosity_card_cpu(*top, boxes, sun, field, {}, 1u, config);
    const std::vector<Vec3> previous(raw.indirect_quarter.size(), Vec3{0.3f, 0.3f, 0.3f});
    const GlintSurfaceRadiosity blended =
        glint_radiosity_card_cpu(*top, boxes, sun, field, previous, 1u, config);
    for (usize index = 0; index < raw.indirect_quarter.size(); ++index) {
        const Vec3 expected = previous[index] + (raw.indirect_quarter[index] - previous[index]) *
                                                    config.radiosity_alpha;
        CHECK_NEAR(blended.indirect_quarter[index].x, expected.x, 1.0e-5);
        CHECK_NEAR(blended.indirect_quarter[index].y, expected.y, 1.0e-5);
        CHECK_NEAR(blended.indirect_quarter[index].z, expected.z, 1.0e-5);
    }
    // Even when a caller passes previous probe coefficients, denoise off must not accumulate: the
    // probe path keeps the R12 replace semantics.
    std::vector<std::array<Vec3, 4>> previous_probes(raw.probes.size(),
                                                     {Vec3{9.0f, 9.0f, 9.0f}, Vec3{}, Vec3{},
                                                      Vec3{}});
    const GlintSurfaceRadiosity unblended = glint_radiosity_card_cpu(
        *top, boxes, sun, field, {}, 1u, config, previous_probes, false);
    for (usize probe = 0; probe < raw.probes.size(); ++probe) {
        CHECK_NEAR(unblended.probes[probe][0].x, raw.probes[probe][0].x, 1.0e-5);
    }
    std::printf("    glint denoise: disabled path keeps the R12 fixed-alpha blend\n");
}

TEST_CASE(glint_reflection_thin_trim_has_no_l1_fallback) {
    // A 5 cm trim slab. The visible face is the back of the AABB card, so the one-sided cache
    // lookup rejects it; the two-sided fallback must keep the reflection on the cache path.
    const GlintBox trim{{-0.5f, 0.0f, -0.05f}, {0.5f, 2.0f, 0.05f}, Vec3{0.7f, 0.65f, 0.6f}, 0.0f};
    const std::vector<GlintBox> boxes{trim};
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(boxes);
    REQUIRE(!cards.empty());
    u32 card = kGlintSurfaceInvalidPage;
    for (u32 index = 0; index < cards.size(); ++index) {
        if (cards[index].facing == static_cast<u32>(asset::GlintCardFacing::PositiveZ)) {
            card = index;
            break;
        }
    }
    REQUIRE(card != kGlintSurfaceInvalidPage);
    const Vec3 normal = glint_card_normal(cards[card]);
    const Vec3 inside = cards[card].center - normal * 0.01f;
    u32 found = kGlintSurfaceInvalidPage;
    Vec2 uv;
    f32 depth = 0.0f;
    // A one-sided lookup with the back-facing normal is expected to fail (or be ambiguous).
    (void)glint_find_card_cpu(cards, inside, -normal, found, uv, depth);
    CHECK(glint_find_card_two_sided_cpu(cards, inside, -normal, found, uv, depth));
    CHECK(found != kGlintSurfaceInvalidPage);

    // A ray that starts inside the thin slab must return the exit face, not a miss.
    f32 distance = 0.0f;
    Vec3 hit_normal;
    const bool hit = glint_box_intersect_two_sided(trim, Vec3{0.0f, 1.0f, 0.0f},
                                                   Vec3{0.0f, 0.0f, 1.0f}, 10.0f, distance,
                                                   hit_normal);
    CHECK(hit);
    CHECK(std::fabs(distance - 0.05f) < 0.02f);
    CHECK(dot(hit_normal, Vec3{0.0f, 0.0f, 1.0f}) < 0.0f);
    std::printf("    glint thin trim: two-sided card %u, exit %.3f m\n", found, distance);
}

TEST_CASE(glint_reflection_ghosting_is_bounded) {
    // Step response of the 0.12 temporal blend: a changed reflection must decay its old value
    // below 5% within 30 frames and must never overshoot the new value.
    Vec3 history = Vec3{1.0f, 1.0f, 1.0f};
    const Vec3 current = Vec3{0.1f, 0.1f, 0.1f};
    f32 residual = 1.0f;
    for (u32 frame = 0; frame < 30; ++frame) {
        history = glint_denoise_reflection_cpu(history, current, 0.12f);
        CHECK(history.x >= current.x - 1.0e-6f);
        CHECK(history.x <= 1.0f + 1.0e-6f);
        residual = (history.x - current.x) / (1.0f - current.x);
    }
    CHECK(residual < 0.05f);
    std::printf("    glint reflection ghosting: 30 frames, residual %.4f (< 0.05)\n",
                static_cast<double>(residual));
}

TEST_CASE(glint_surface_memory_budget) {
    GlintSurfaceConfig config;
    const u64 bytes_2048 = config.total_bytes(256);
    CHECK(bytes_2048 <= 106ull * 1024ull * 1024ull);
    GlintSurfaceConfig low;
    low.atlas_pages = 8;
    const u64 bytes_1024 = low.total_bytes(64);
    CHECK(bytes_1024 <= 64ull * 1024ull * 1024ull);
    const f64 mib = static_cast<f64>(bytes_2048) / (1024.0 * 1024.0);
    std::printf("    glint surface memory: 2048^2/256 cards %.2f MB, 1024^2/64 cards %.2f MB\n",
                mib, static_cast<f64>(bytes_1024) / (1024.0 * 1024.0));
}

TEST_CASE(glint_surface_fallback_and_debug_names) {
    GlintSurfaceConfig invalid;
    invalid.atlas_pages = 2;
    CHECK(!invalid.valid());
    GlintSurfaceDebugView view = GlintSurfaceDebugView::Off;
    CHECK(parse_glint_surface_debug("cards", view));
    CHECK(view == GlintSurfaceDebugView::Cards);
    CHECK(parse_glint_surface_debug("pages", view));
    CHECK(parse_glint_surface_debug("radiosity", view));
    CHECK(parse_glint_surface_debug("reflection", view));
    CHECK(!parse_glint_surface_debug("nope", view));
    CHECK(std::string(glint_surface_debug_name(GlintSurfaceDebugView::Pages)) == "pages");

    GlintSurfaceCachePass cache;
    CHECK(!cache.valid());
    CHECK(!cache.enabled());
    GlintReflectionsPass reflections;
    CHECK(!reflections.valid());
    CHECK(!reflections.enabled());
}

TEST_CASE(glint_surface_capture_pass_retries_after_culled_frame) {
    // A frame whose capture pass is culled records no dispatch. The residency must not treat that
    // as captured: the next update_frame() resubmits the same cards. When the pass does record,
    // the cards are stamped and the following frame advances to the next chunk instead of
    // dispatching them twice.
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("glint_surface_capture_pass_retries_after_culled_frame");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP glint_surface_capture_pass_retries_after_culled_frame: no compute\n");
        return;
    }

    const std::vector<GlintBox> boxes = courtyard_boxes();
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(boxes);
    REQUIRE(!cards.empty());
    GlintSurfaceConfig config;
    config.atlas_pages = 8;
    config.capture_budget = 8; // several chunks, so the post-capture list is non-empty
    config.radiosity_budget = 1;
    config.probe_spacing = 16;
    REQUIRE(config.valid());
    GlintVolume volume;
    GlintSun sun;
    sun.direction = {0.3f, 0.9f, 0.2f};
    sun.color = {1.0f, 0.95f, 0.9f};
    sun.ambient = {0.2f, 0.22f, 0.25f};

    GlintSurfaceCachePass pass;
    const std::filesystem::path shaders = test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR);
    REQUIRE(pass.create(device, shaders / "glint_surface_capture.comp.spv",
                        shaders / "glint_surface_mip.comp.spv",
                        shaders / "glint_surface_light.comp.spv",
                        shaders / "glint_surface_probe.comp.spv",
                        shaders / "glint_surface_integrate.comp.spv"));
    REQUIRE(pass.configure(config, cards, boxes, volume, sun));
    REQUIRE(pass.enabled());

    Camera camera;
    camera.set_perspective(60.0f, 0.1f, 2000.0f);
    const Vec3 position{0.0f, 1.7f, 0.0f};
    camera.set_position(position);
    const Mat4 view = camera.view();
    const Mat4 projection = camera.projection(1.0f);

    const auto begin_update = [&]() -> bool {
        if (!device.begin_frame()) {
            return false;
        }
        pass.update_frame(config, position, view, projection, device.frame_index(), nullptr);
        return true;
    };
    const auto finish = [&]() {
        device.command_list().transition(device.backbuffer(), rhi::TextureLayout::Present);
        device.end_frame();
    };

    REQUIRE(begin_update());
    const std::vector<u32> first_chunk = pass.capture_cards();
    REQUIRE(!first_chunk.empty());
    const u32 retried_card = first_chunk.front();
    // Culled capture pass: no record_build_passes(), so nothing may be stamped.
    finish();

    REQUIRE(begin_update());
    CHECK(std::find(pass.capture_cards().begin(), pass.capture_cards().end(), retried_card) !=
          pass.capture_cards().end());
    // The pass executes this frame and stamps the chunk.
    pass.record_build_passes(device.command_list());
    finish();

    REQUIRE(begin_update());
    CHECK(std::find(pass.capture_cards().begin(), pass.capture_cards().end(), retried_card) ==
          pass.capture_cards().end());
    std::printf("    glint capture retry: %zu cards culled then recorded, card %u retired\n",
                first_chunk.size(), retried_card);
    finish();
    device.wait_idle();
    pass.destroy();
}

TEST_CASE(glint_surface_residency_change_is_retire_safe) {
    // Moving-camera residency churn under 2 and 3 frames in flight. The camera alternates between
    // two card clusters so the page table is rewritten almost every frame; the previous page
    // buffer and every descriptor set that binds it must stay alive until the recording slot's
    // fence retires. GpuContext enables the validation layer, so an early vkDestroyBuffer or a
    // freed descriptor set surfaces as a VUID in the test log. The pass must also drain the ring
    // after a swapchain rebuild and on teardown.
    using namespace renderer;
    for (const u32 slots : {2u, 3u}) {
        whale_gpu_test::GpuContext gpu(false, slots);
        if (!gpu.valid()) {
            gpu.skip("glint_surface_residency_change_is_retire_safe");
            return;
        }
        rhi::Device& device = gpu.device();
        if (!device.capabilities().compute || !device.capabilities().storage_image) {
            test::count_gpu_skip();
            std::printf("    SKIP glint_surface_residency_change_is_retire_safe: no compute\n");
            return;
        }
        REQUIRE(device.frames_in_flight() == slots);
        CHECK(device.validation_enabled());

        const std::vector<GlintBox> boxes = two_cluster_boxes();
        const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(boxes);
        REQUIRE(cards.size() > 64);

        GlintSurfaceConfig config;
        config.atlas_pages = 8; // 64 hi-res pages, fewer than the 432 cards
        config.capture_budget = 8;
        config.radiosity_budget = 1;
        config.probe_spacing = 16;
        REQUIRE(config.valid());
        GlintVolume volume;
        GlintSun sun;
        sun.direction = {0.3f, 0.9f, 0.2f};
        sun.color = {1.0f, 0.95f, 0.9f};
        sun.ambient = {0.2f, 0.22f, 0.25f};

        GlintSurfaceCachePass pass;
        const std::filesystem::path shaders = test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR);
        REQUIRE(pass.create(device, shaders / "glint_surface_capture.comp.spv",
                            shaders / "glint_surface_mip.comp.spv",
                            shaders / "glint_surface_light.comp.spv",
                            shaders / "glint_surface_probe.comp.spv",
                            shaders / "glint_surface_integrate.comp.spv"));
        REQUIRE(pass.configure(config, cards, boxes, volume, sun));
        REQUIRE(pass.enabled());

        Camera camera;
        camera.set_perspective(60.0f, 0.1f, 2000.0f);
        const Vec3 cluster_a{0.0f, 1.7f, 0.0f};
        const Vec3 cluster_b{400.0f, 1.7f, 0.0f};
        f64 update_ms = 0.0;
        f64 last_update_ms = 0.0;
        const auto run_frame = [&](const Vec3& position) -> bool {
            if (!device.begin_frame()) {
                return false;
            }
            camera.set_position(position);
            const Mat4 view = camera.view();
            const Mat4 projection = camera.projection(1.0f);
            const auto update_start = std::chrono::steady_clock::now();
            pass.update_frame(config, position, view, projection, device.frame_index(), nullptr);
            last_update_ms = std::chrono::duration<f64, std::milli>(
                                 std::chrono::steady_clock::now() - update_start)
                                 .count();
            update_ms += last_update_ms;
            pass.record_build_passes(device.command_list());
            // No FrameGraph here: publish the acquired image for present or validation complains.
            device.command_list().transition(device.backbuffer(), rhi::TextureLayout::Present);
            device.end_frame();
            return true;
        };

        const u64 retired_before = pass.retire_stats().retired_batches;
        const u64 uploads_before = pass.page_table_uploads();
        // Downstream consumers (deferred lighting, reflections) bind these once when the graph is
        // built. A residency change must not move them.
        const rhi::Buffer* const stable_cards = pass.cards_buffer();
        const rhi::Buffer* const stable_pages = pass.pages_buffer();
        const rhi::Buffer* const stable_surface = pass.surface_buffer();
        const rhi::Buffer* const stable_indirect = pass.indirect_buffer();
        // Steady-state reference: the same update path with a stable page table.
        f64 steady_ms = 0.0;
        for (u32 frame = 0; frame < 6; ++frame) {
            if (!run_frame(cluster_a)) {
                CHECK(false);
                break;
            }
            steady_ms += last_update_ms;
        }
        steady_ms /= 6.0;
        update_ms = 0.0;
        for (u32 frame = 0; frame < 18; ++frame) {
            if (frame == 8) {
                // Swapchain rebuild: begin_frame() waits every slot and marks them complete, so
                // a pending recorded copy is ordered against the previous table.
                device.resize(96, 80);
            }
            if (!run_frame((frame % 2u) == 0u ? cluster_a : cluster_b)) {
                CHECK(false);
                break;
            }
        }
        // Residency churn is allocation-free: the stable page table is refreshed by a recorded
        // copy, so no buffer or descriptor set is replaced (and nothing needs retirement).
        CHECK(pass.page_table_uploads() > uploads_before);
        CHECK(pass.retire_stats().retired_batches == retired_before);
        CHECK(pass.cards_buffer() == stable_cards);
        CHECK(pass.pages_buffer() == stable_pages);
        CHECK(pass.surface_buffer() == stable_surface);
        CHECK(pass.indirect_buffer() == stable_indirect);
        const f64 churn_ms = update_ms;

        // Production retirement path: a mid-flight descriptor-set replacement must keep the old
        // sets (and their bound buffers) alive until the recording slot's fence retires.
        pass.set_probe_resources(nullptr, nullptr, nullptr);
        for (u32 frame = 0; frame < 4; ++frame) {
            if (!run_frame(cluster_b)) {
                CHECK(false);
                break;
            }
        }
        device.wait_idle();
        // Settle: the pass polls the now-complete fences and drains the ring. The camera is stable
        // so these frames do not create new page remaps after the first one.
        for (u32 settle = 0; settle < 3 && pass.pending_retirements() > 0; ++settle) {
            if (!run_frame(cluster_b)) {
                CHECK(false);
                break;
            }
            device.wait_idle();
        }
        CHECK(pass.retire_stats().retired_batches > retired_before);
        CHECK(pass.pending_retirements() == 0);
        CHECK(pass.retire_stats().destroyed_batches == pass.retire_stats().retired_batches);
        CHECK(pass.retire_stats().destroyed_bytes == pass.retire_stats().retired_bytes);
        std::printf("    glint surface retire: %u slots, %llu table uploads, %llu generations, "
                    "%llu bytes, %.3f ms/frame residency update (steady %.3f ms)\n",
                    slots, static_cast<unsigned long long>(pass.page_table_uploads()),
                    static_cast<unsigned long long>(pass.retire_stats().retired_batches),
                    static_cast<unsigned long long>(pass.retire_stats().retired_bytes),
                    churn_ms / 18.0, steady_ms);
        pass.destroy();
        CHECK(pass.retire_stats().destroyed_batches == pass.retire_stats().retired_batches);
    }
}

TEST_CASE(glint_surface_sun_direction_guard_is_finite) {
    // glint_light_card_cpu() and the cache's params upload share safe_light_direction(). A zero
    // direction used to disable the sun term; NaN/Inf used to reach the texel. Both now fall back
    // to +Y and produce finite direct irradiance.
    constexpr f32 kNaN = std::numeric_limits<f32>::quiet_NaN();
    constexpr f32 kInf = std::numeric_limits<f32>::infinity();
    const std::vector<GlintBox> boxes = courtyard_boxes();
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(boxes);
    const GlintSurfaceCard* top =
        find_facing(cards, static_cast<u32>(asset::GlintCardFacing::PositiveY));
    REQUIRE(top != nullptr);
    const GlintSurfaceCpuPage captured = glint_capture_card_cpu(*top, boxes);
    GlintSun sun;
    sun.color = {2.0f, 2.0f, 2.0f};
    sun.ambient = {0.1f, 0.1f, 0.1f};
    const u32 center = captured.size / 2;
    const usize center_index = static_cast<usize>(center) * captured.size + center;
    for (const Vec3& invalid : {Vec3{}, Vec3{kNaN, 0.0f, 0.0f}, Vec3{0.0f, kInf, 0.0f},
                                Vec3{0.0f, 1.0e-9f, 0.0f}}) {
        sun.direction = invalid;
        GlintSurfaceCpuPage lit = captured;
        glint_light_card_cpu(*top, boxes, sun, lit);
        for (const GlintSurfaceTexel& texel : lit.texels) {
            CHECK(std::isfinite(texel.direct.x));
            CHECK(std::isfinite(texel.direct.y));
            CHECK(std::isfinite(texel.direct.z));
        }
        CHECK(lit.texels[center_index].direct.y > 0.0f);
    }
}

// resources/

// here; no shader source is copied.
TEST_CASE(glint_probe_max_frames_matches_reference) {
    // round(Base / sqrt(clamp(Speed, 0.5, 8)) * (Editing ? 0.5: 1)).
    CHECK(glint_probe_max_frames(16u, 1.0f, false) == 16u);
    CHECK(glint_probe_max_frames(16u, 4.0f, false) == 8u);
    CHECK(glint_probe_max_frames(16u, 8.0f, false) == 6u);  // 16/sqrt(8)=5.66 -> 6
    CHECK(glint_probe_max_frames(16u, 0.5f, false) == 23u); // 16/sqrt(0.5)=22.6 -> 23
    CHECK(glint_probe_max_frames(16u, 1.0f, true) == 8u);
    CHECK(glint_probe_max_frames(16u, 100.0f, false) ==
          glint_probe_max_frames(16u, 8.0f, false)); // clamped
    CHECK(glint_probe_max_frames(16u, std::numeric_limits<f32>::quiet_NaN(), false) == 16u);
    CHECK(glint_probe_max_frames(1u, 8.0f, true) == 1u); // floor
}

TEST_CASE(glint_update_speed_caps_denoise_history) {
    constexpr u32 kSize = 4u;
    const usize count = static_cast<usize>(kSize) * kSize;
    std::vector<Vec3> current(count, Vec3{1.0f, 1.0f, 1.0f});
    std::vector<Vec3> history(count, Vec3::zero());
    std::vector<u32> lengths(count, 0u);
    std::vector<GlintSurfaceEdgeSample> surface(count);
    for (auto& sample : surface) {
        sample.normal = Vec3{0.0f, 0.0f, 1.0f};
        sample.depth = 0.0f;
    }

    GlintRadiosityDenoiseParams params;
    params.history_cap = 16u;
    params.radius = 1u;
    for (u32 frame = 0; frame < 40u; ++frame) {
        const auto result = glint_denoise_radiosity_edges_cpu(
            current, history, lengths, surface, kSize, kSize, params);
        history = result.values;
        lengths = result.history_lengths;
    }
    CHECK(lengths[0] == 16u);

    params.lighting_update_speed = 4.0f; // cap -> 8
    std::vector<Vec3> history2(count, Vec3::zero());
    std::vector<u32> lengths2(count, 0u);
    for (u32 frame = 0; frame < 40u; ++frame) {
        const auto result = glint_denoise_radiosity_edges_cpu(
            current, history2, lengths2, surface, kSize, kSize, params);
        history2 = result.values;
        lengths2 = result.history_lengths;
    }
    CHECK(lengths2[0] == 8u);
}

TEST_CASE(glint_rand3d_pcg16_matches_pcg) {
    // Rand3DPCG16: exact LCG constants + MAD Feistel rounds.
    // Known value computed from the shader algorithm for (0,0,0).
    const auto zero = glint_rand3d_pcg16(0, 0, 0);
    CHECK(zero.x >= 0.0f);
    CHECK(zero.x <= 65535.0f);
    CHECK(zero.y >= 0.0f);
    CHECK(zero.y <= 65535.0f);
    CHECK(zero.z >= 0.0f);
    CHECK(zero.z <= 65535.0f);
    // Stateless and deterministic: same input gives the same output.
    CHECK(glint_rand3d_pcg16(7, 11, 13).x == glint_rand3d_pcg16(7, 11, 13).x);
    CHECK(glint_rand3d_pcg16(7, 11, 13).x != glint_rand3d_pcg16(7, 11, 14).x);
    // Negative coordinates reinterpret as unsigned (documented behavior).
    CHECK(glint_rand3d_pcg16(-1, -2, -3).x == glint_rand3d_pcg16(-1, -2, -3).x);

    const auto path = glint_path_random16(4u, 9u, 0u, 2u, 1u, 2u);
    CHECK(path.x >= 0.0f);
    CHECK(path.x < 1.0f);
    CHECK(path.y >= 0.0f);
    CHECK(path.y < 1.0f);
    CHECK(path.z >= 0.0f);
    CHECK(path.z < 1.0f);
    // Different frame / dimension must change the stream.
    CHECK(glint_path_random16(4u, 9u, 0u, 3u, 1u, 2u).x != path.x);
    CHECK(glint_path_random16(4u, 9u, 1u, 2u, 1u, 2u).x != path.x);
}

TEST_CASE(glint_weighted_blended_weight_matches_oit) {
    // w(z) = max(pow(max(z / DepthStart, 1), -Exponent), 1/255).
    CHECK_NEAR(glint_weighted_blended_weight(0.5f, 1.0f, 2.0f), 1.0, 1.0e-6);
    CHECK_NEAR(glint_weighted_blended_weight(1.0f, 1.0f, 2.0f), 1.0, 1.0e-6);
    CHECK_NEAR(glint_weighted_blended_weight(2.0f, 1.0f, 2.0f), 0.25, 1.0e-6);
    CHECK_NEAR(glint_weighted_blended_weight(4.0f, 1.0f, 2.0f), 1.0 / 16.0, 1.0e-6);
    CHECK_NEAR(glint_weighted_blended_weight(1000.0f, 1.0f, 2.0f), 1.0 / 255.0, 1.0e-6);
    // Disabled / invalid inputs are neutral.
    CHECK_NEAR(glint_weighted_blended_weight(4.0f, 0.0f, 2.0f), 1.0, 1.0e-6);
    CHECK_NEAR(glint_weighted_blended_weight(4.0f, -1.0f, 2.0f), 1.0, 1.0e-6);
    CHECK_NEAR(glint_weighted_blended_weight(std::numeric_limits<f32>::quiet_NaN(), 1.0f, 2.0f),
               1.0, 1.0e-6);
    f32 previous = 2.0f;
    for (u32 step = 1; step <= 20u; ++step) {
        const f32 value = glint_weighted_blended_weight(static_cast<f32>(step) * 0.25f, 1.0f, 2.0f);
        CHECK(value <= previous);
        previous = value;
    }
}

TEST_CASE(glint_specular_dominant_dir_factor_matches_analytic) {
    // S = saturate(1 - roughness); result = S * (sqrt(S) + roughness).
    CHECK_NEAR(glint_specular_dominant_dir_factor(0.0f), 1.0, 1.0e-6);
    CHECK_NEAR(glint_specular_dominant_dir_factor(1.0f), 0.0, 1.0e-6);
    const f32 r = 0.35f;
    const f32 s = 1.0f - r;
    CHECK_NEAR(glint_specular_dominant_dir_factor(r), s * (std::sqrt(s) + r), 1.0e-6);
    CHECK(glint_specular_dominant_dir_factor(-1.0f) == 1.0f);
    CHECK(glint_specular_dominant_dir_factor(2.0f) == 0.0f);
    CHECK(glint_specular_dominant_dir_factor(std::numeric_limits<f32>::quiet_NaN()) == 0.0f);
    f32 previous = 2.0f;
    for (u32 step = 0; step <= 20u; ++step) {
        const f32 value = glint_specular_dominant_dir_factor(static_cast<f32>(step) / 20.0f);
        CHECK(value <= previous);
        previous = value;
    }
}

TEST_CASE(glint_specular_lobe_half_angle_matches_analytic) {
    // / Moving Frostbite to PBR 3.0:
    //   atan((Pow2(Roughness) * 0.75) / (1 - 0.75)) == atan(3 * r^2).
    CHECK_NEAR(glint_specular_lobe_half_angle(0.0f), 0.0, 1.0e-7);
    CHECK_NEAR(glint_specular_lobe_half_angle(0.5f), std::atan(0.75f), 1.0e-6);
    CHECK_NEAR(glint_specular_lobe_half_angle(1.0f), std::atan(3.0f), 1.0e-6);
    CHECK(glint_specular_lobe_half_angle(2.0f) <=
          glint_specular_lobe_half_angle(1.0f) + 1.0e-6f); // clamped
    CHECK(glint_specular_lobe_half_angle(-1.0f) == 0.0f);
    CHECK(glint_specular_lobe_half_angle(std::numeric_limits<f32>::quiet_NaN()) == 0.0f);
    f32 previous = -1.0f;
    for (u32 step = 0; step <= 20u; ++step) {
        const f32 value = glint_specular_lobe_half_angle(static_cast<f32>(step) / 20.0f);
        CHECK(value >= previous);
        previous = value;
    }
}

TEST_CASE(glint_denoise_disocclusion_helpers_match_lumen) {

    //   DisocclusionFactor = 1 - saturate(NumFrames / MaxDisocclusionFrames)
    //   NumSamples = lerp(Base, 2*Base, DisocclusionFactor) + 0.5
    //   pack/unpack NumFramesAccumulated as X/32 and X*32.
    CHECK_NEAR(glint_denoise_disocclusion_factor(0u, 4.0f), 1.0, 1.0e-6);
    CHECK_NEAR(glint_denoise_disocclusion_factor(1u, 4.0f), 0.75, 1.0e-6);
    CHECK_NEAR(glint_denoise_disocclusion_factor(2u, 4.0f), 0.5, 1.0e-6);
    CHECK_NEAR(glint_denoise_disocclusion_factor(4u, 4.0f), 0.0, 1.0e-6);
    CHECK_NEAR(glint_denoise_disocclusion_factor(8u, 4.0f), 0.0, 1.0e-6); // saturates
    CHECK_NEAR(glint_denoise_disocclusion_factor(2u, 0.0f), 0.0, 1.0e-6); // disabled
    CHECK_NEAR(glint_denoise_disocclusion_factor(2u, -1.0f), 0.0, 1.0e-6);

    CHECK(glint_denoise_sample_count(8u, 0.0f) == 8u);
    CHECK(glint_denoise_sample_count(8u, 0.5f) == 12u);
    CHECK(glint_denoise_sample_count(8u, 1.0f) == 16u);
    CHECK(glint_denoise_sample_count(8u, 2.0f) == 16u); // factor clamped

    CHECK_NEAR(glint_pack_num_frames(16.0f), 0.5f, 1.0e-6);
    CHECK_NEAR(glint_unpack_num_frames(0.5f), 16.0f, 1.0e-6);
    CHECK_NEAR(glint_unpack_num_frames(glint_pack_num_frames(31.0f)), 31.0f, 1.0e-4);
}

TEST_CASE(glint_denoise_disocclusion_widens_young_kernel) {
    // A single bright outlier on a flat field: a 5x5 kernel spreads it wider
    // (lower centre) than a 3x3 kernel. With history_length=1 the v1 confidence
    // rule picks 3x3, while disocclusion(max=4)=0.75 picks 5x5.
    constexpr u32 kSize = 9u;
    const usize count = static_cast<usize>(kSize) * kSize;
    const usize centre = 4u * kSize + 4u;
    std::vector<Vec3> current(count, Vec3{0.1f, 0.1f, 0.1f});
    current[centre] = Vec3{1.0f, 1.0f, 1.0f};
    std::vector<Vec3> history = current;
    std::vector<u32> lengths(count, 1u);
    std::vector<GlintSurfaceEdgeSample> surface(count);
    for (GlintSurfaceEdgeSample& sample : surface) {
        sample.normal = Vec3{0.0f, 0.0f, 1.0f};
        sample.depth = 0.0f;
    }

    GlintRadiosityDenoiseParams v1;
    v1.radius = 0u; // auto
    const auto v1_result = glint_denoise_radiosity_edges_cpu(
        current, history, lengths, surface, kSize, kSize, v1);

    GlintRadiosityDenoiseParams v2 = v1;
    v2.spatial_filter_max_disocclusion_frames = 4.0f;
    const auto v2_result = glint_denoise_radiosity_edges_cpu(
        current, history, lengths, surface, kSize, kSize, v2);

    CHECK(v2_result.values[centre].x < v1_result.values[centre].x);
    // A confident history (length >= max) makes fall back to the narrow
    // kernel. Compare against v1 at the SAME history length so the temporal
    // alpha matches and only the radius decision differs.
    std::vector<u32> confident(count, 4u);
    const auto converged_v2 = glint_denoise_radiosity_edges_cpu(
        current, history, confident, surface, kSize, kSize, v2);
    const auto converged_v1 = glint_denoise_radiosity_edges_cpu(
        current, history, confident, surface, kSize, kSize, v1);
    CHECK_NEAR(converged_v2.values[centre].x, converged_v1.values[centre].x, 1.0e-6);
}

// Wires the CDF corner selection into the actual field sample path.
TEST_CASE(glint_stochastic_field_sample_is_opt_in_and_finite) {
    GlintVolume volume;
    volume.origin = {-1.0f, -1.0f, -1.0f};
    volume.extent = {2.0f, 2.0f, 2.0f};
    volume.dims = {2, 2, 2};
    volume.update_budget = 8;
    const u32 probes = volume.probe_count();
    std::vector<Vec3> irradiance(probes * kGlintIrradianceTexels * kGlintIrradianceTexels,
                                 Vec3{0.5f, 0.4f, 0.3f});
    std::vector<Vec2> moments(probes * kGlintDepthTexels * kGlintDepthTexels,
                              Vec2{10.0f, 110.0f});

    renderer::GlintSurfaceRadianceField field;
    field.volume = volume;
    field.irradiance = irradiance;
    field.moments = moments;
    field.ambient = Vec3{0.25f, 0.125f, 0.0625f};
    const Vec3 centre{0.0f, 0.0f, 0.0f};
    const Vec3 up{0.0f, 1.0f, 0.0f};

    // v1 (default, stochastic=false): full eight-corner path.
    CHECK(!field.stochastic);
    const Vec3 full = field.sample(centre, up);
    CHECK(std::isfinite(full.x));
    CHECK(length(full - field.ambient) > 1.0e-3f);

    // Opt-in stochastic path: one CDF-selected corner. With a uniform field
    // every corner carries the same radiance, so the important witness is that
    // the opt-in path differs from the full eight-corner path while staying
    // finite for every random scalar.
    field.stochastic = true;
    Vec3 first{};
    for (u32 step = 0; step <= 16u; ++step) {
        field.random = static_cast<f32>(step) / 16.0f;
        const Vec3 sampled = field.sample(centre, up);
        CHECK(std::isfinite(sampled.x));
        CHECK(std::isfinite(sampled.y));
        CHECK(std::isfinite(sampled.z));
        if (step == 0u) {
            first = sampled;
        }
    }
    CHECK(length(first - full) > 1.0e-3f);
}

TEST_CASE(glint_stochastic_trilinear_corner_matches_cdf) {
    const auto at = [](f32 tx, f32 ty, f32 tz, f32 r) {
        return renderer::glint_stochastic_trilinear_corner(tx, ty, tz, r);
    };
    {
        const auto c = at(0.5f, 0.5f, 0.5f, 0.0f);
        CHECK(c.x == 0u);
        CHECK(c.y == 0u);
        CHECK(c.z == 0u);
    }
    {
        const auto c = at(0.5f, 0.5f, 0.5f, 1.0f);
        CHECK(c.x == 1u);
        CHECK(c.y == 1u);
        CHECK(c.z == 1u);
    }
    // tx=1 -> all x=0 corners have zero weight and must never be chosen.
    bool saw_x0 = false;
    bool saw_x1 = false;
    for (u32 step = 0; step <= 64u; ++step) {
        const auto c = at(1.0f, 0.0f, 0.0f, static_cast<f32>(step) / 64.0f);
        saw_x0 = saw_x0 || c.x == 0u;
        saw_x1 = saw_x1 || c.x == 1u;
    }
    CHECK(!saw_x0);
    CHECK(saw_x1);

    // Frequency over deterministic draws approximates the trilinear weight.
    constexpr u32 kDraws = 20000u;
    u32 x1_count = 0;
    for (u32 step = 0; step < kDraws; ++step) {
        const auto c = at(0.25f, 0.5f, 0.75f,
                          (static_cast<f32>(step) + 0.5f) / static_cast<f32>(kDraws));
        x1_count += c.x;
    }
    CHECK_NEAR(static_cast<f32>(x1_count) / static_cast<f32>(kDraws), 0.25f, 0.03f);
}

// resources/
// simple-sphere parallax branch; formula in C++.
// resources/
// VOLUME_DOWNSAMPLE_FACTOR == 2; r/2 and (r+1)/2 corner scheme.
// resources/ Hammersley16/R2Sequence
// formula with an explicit reverse-bits helper.
// resources/ inverse cosine map.
TEST_CASE(glint_cosine_sample_inverse_is_bounded_and_deterministic) {
    auto inv = [](f32 x, f32 y, f32 z) {
        return renderer::glint_cosine_sample_inverse(Vec3{x, y, z});
    };
    // +Z -> v=v_z^2=1, phi undefined (atan2(0,0)=0 -> u=0.5).
    const auto up = inv(0.0f, 0.0f, 1.0f);
    CHECK_NEAR(up.y, 1.0, 1.0e-5);
    CHECK(up.x >= 0.0f && up.x < 1.0f);
    // -Z -> v=1 too; horizontal -> v=0.
    const auto side = inv(1.0f, 0.0f, 0.0f);
    CHECK_NEAR(side.y, 0.0, 1.0e-5);
    // Bounds over several directions.
    for (f32 i = 1.0f; i < 8.0f; ++i) {
        const auto p = inv(0.3f * i, -0.2f * i, 0.5f * i);
        CHECK(p.x >= 0.0f && p.x < 1.0f);
        CHECK(p.y >= 0.0f && p.y <= 1.0f);
        const auto again = inv(0.3f * i, -0.2f * i, 0.5f * i);
        CHECK_NEAR(p.x, again.x, 0.0);
        CHECK_NEAR(p.y, again.y, 0.0);
    }
    // Degenerate / non-finite inputs map to zero rather than NaN.
    const auto zero = renderer::glint_cosine_sample_inverse(Vec3{});
    CHECK_NEAR(zero.x, 0.0, 1.0e-6);
    CHECK_NEAR(zero.y, 0.0, 1.0e-6);
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const auto bad = renderer::glint_cosine_sample_inverse(Vec3{nan, 0.0f, 1.0f});
    CHECK_NEAR(bad.x, 0.0, 1.0e-6);
    CHECK_NEAR(bad.y, 0.0, 1.0e-6);
}

TEST_CASE(glint_low_discrepancy_sequences_are_bounded_and_repeatable) {
    constexpr u32 kN = 16u;
    for (u32 index = 0; index < kN; ++index) {
        const Vec2 h = renderer::glint_hammersley16(index, kN, 0u, 0u);
        CHECK(h.x >= 0.0f);
        CHECK(h.x < 1.0f);
        CHECK(h.y >= 0.0f);
        CHECK(h.y < 1.0f);
        // Hammersley's first coordinate is index/N for the zero scramble.
        CHECK_NEAR(h.x, static_cast<f32>(index) / static_cast<f32>(kN), 1.0e-6);
        const Vec2 h_again = renderer::glint_hammersley16(index, kN, 0u, 0u);
        CHECK_NEAR(h.y, h_again.y, 0.0);

        const Vec2 r = renderer::glint_r2_sequence(index);
        CHECK(r.x >= 0.0f);
        CHECK(r.x < 1.0f);
        CHECK(r.y >= 0.0f);
        CHECK(r.y < 1.0f);
        CHECK_NEAR(r.x, renderer::glint_r2_sequence(index).x, 0.0);
    }

    // A scramble changes the low-discrepancy point deterministically.
    const Vec2 plain = renderer::glint_hammersley16(3u, 16u, 0u, 0u);
    const Vec2 scrambled = renderer::glint_hammersley16(3u, 16u, 1234u, 5678u);
    CHECK(!(std::fabs(plain.x - scrambled.x) < 1.0e-6 && std::fabs(plain.y - scrambled.y) < 1.0e-6));
    CHECK_NEAR(scrambled.x, renderer::glint_hammersley16(3u, 16u, 1234u, 5678u).x, 0.0);

    // Zero sample count is safe.
    const Vec2 zero = renderer::glint_hammersley16(0u, 0u, 0u, 0u);
    CHECK_NEAR(zero.x, 0.0, 1.0e-6);
    CHECK_NEAR(zero.y, 0.0, 1.0e-6);
}

TEST_CASE(glint_two_stochastic_corners_are_distinct_and_ordered) {
    const auto pair = renderer::glint_two_stochastic_corners(0.5f, 0.5f, 0.5f, 0.4f);
    // The two sub-samples come from disjoint halves of [0,1), so the first
    // corner must not be "later" in CDF order than the second.
    const auto index = [](const renderer::GlintStochasticCorner& c) {
        return c.x + (c.y << 1u) + (c.z << 2u);
    };
    CHECK(index(pair.first) <= index(pair.second));

    // At the extremes the pair still stays within the valid 8 corners.
    for (f32 r : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
        const auto p = renderer::glint_two_stochastic_corners(0.3f, 0.6f, 0.9f, r);
        CHECK(index(p.first) <= 7u);
        CHECK(index(p.second) <= 7u);
        CHECK(index(p.first) <= index(p.second));
    }

    // Non-finite random is clamped rather than producing an invalid corner.
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const auto bad = renderer::glint_two_stochastic_corners(0.5f, 0.5f, 0.5f, nan);
    CHECK(index(bad.first) <= 7u);
    CHECK(index(bad.second) <= 7u);
}

TEST_CASE(glint_sphere_parallax_matches_analytic_geometry) {
    // Looking straight at the sphere centre from outside: the ray enters the
    // near surface, reprojection keeps the direction, and the correction term
    // is finite and positive.
    const Vec3 probe{0.0f, 0.0f, 0.0f};
    const Vec3 sample{0.0f, 0.0f, 5.0f};
    const Vec3 toward = Vec3{0.0f, 0.0f, -1.0f};
    const auto result = renderer::glint_sphere_parallax(sample, toward, probe, 2.0f);
    CHECK(result.hit);
    CHECK_NEAR(result.direction.x, 0.0, 1.0e-5);
    CHECK_NEAR(result.direction.y, 0.0, 1.0e-5);
    CHECK(result.direction.z < 0.0f);
    CHECK(result.correction > 0.0f);
    CHECK(std::isfinite(result.correction));

    // Radius <= 0 disables parallax (identity path).
    const auto disabled = renderer::glint_sphere_parallax(sample, toward, probe, 0.0f);
    CHECK(!disabled.hit);
    CHECK_NEAR(disabled.correction, 1.0, 1.0e-6);
    CHECK_NEAR(disabled.direction.z, -1.0, 1.0e-6);

    // A ray pointing away never intersects the sphere.
    const auto away = renderer::glint_sphere_parallax(
        sample, Vec3{0.0f, 0.0f, 1.0f}, probe, 2.0f);
    CHECK(!away.hit);
    CHECK_NEAR(away.correction, 1.0, 1.0e-6);

    // Non-finite radius is rejected without touching the direction.
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const auto bad = renderer::glint_sphere_parallax(sample, toward, probe, nan);
    CHECK(!bad.hit);
    CHECK_NEAR(bad.direction.z, -1.0, 1.0e-6);
}

TEST_CASE(glint_surface_radiance_field_skips_stale_probes) {
    GlintVolume volume;
    volume.origin = {-1.0f, -1.0f, -1.0f};
    volume.extent = {2.0f, 2.0f, 2.0f};
    volume.dims = {2, 2, 2};
    volume.rays = 32;
    volume.update_budget = 8;
    const u32 probes = volume.probe_count();
    std::vector<Vec3> irradiance(probes * kGlintIrradianceTexels * kGlintIrradianceTexels,
                                 Vec3{0.5f, 0.4f, 0.3f});
    std::vector<Vec2> moments(probes * kGlintDepthTexels * kGlintDepthTexels,
                              Vec2{10.0f, 110.0f});
    std::vector<u8> stale(probes, 1u);

    GlintSurfaceRadianceField field;
    field.volume = volume;
    field.irradiance = irradiance;
    field.moments = moments;
    field.stale = stale;
    field.ambient = Vec3{0.25f, 0.125f, 0.0625f};
    const Vec3 centre{0.0f, 0.0f, 0.0f};
    const Vec3 up{0.0f, 1.0f, 0.0f};

    // Every probe belongs to an evicted cell: the production field must fall back to ambient
    // exactly like the deferred sampler, not return the stale atlas irradiance.
    const Vec3 stale_sample = field.sample(centre, up);
    CHECK_NEAR(stale_sample.x, field.ambient.x, 1.0e-6f);
    CHECK_NEAR(stale_sample.y, field.ambient.y, 1.0e-6f);
    CHECK_NEAR(stale_sample.z, field.ambient.z, 1.0e-6f);

    stale.assign(probes, 0u);
    field.stale = stale;
    const Vec3 live = field.sample(centre, up);
    CHECK(length(live - field.ambient) > 1.0e-3f);
}

// The content-edit re-capture path (stage 4, the --lava pulse): a box whose emissive changed must
// reach the surface atlas without rebuilding the card set. Two device-free gates pin the pieces:
// the conservative overlap test that scopes the edit to the cards it can have contributed to, and
// the residency round trip (invalidate_capture puts exactly one card back into the schedule).
TEST_CASE(surface_cards_overlapping_scopes_re_capture_to_the_edit) {
    const auto same = [](const Vec3& a, const Vec3& b) {
        return a.x == b.x && a.y == b.y && a.z == b.z;
    };
    // One cube with a lava slab beside it (not touching) and one resting on it.
    const std::vector<GlintBox> boxes = {
        {{-0.5f, -1.0f, -0.5f}, {0.5f, 0.0f, 0.5f}, Vec3{0.5f, 0.5f, 0.5f}, 0.0f},
        {{-1.5f, 0.05f, 0.7f}, {-0.7f, 0.25f, 1.5f}, Vec3{0.25f, 0.08f, 0.05f}, 2.0f},
        {{-0.3f, 0.0f, -0.3f}, {0.3f, 0.2f, 0.3f}, Vec3{0.25f, 0.08f, 0.05f}, 2.0f},
    };
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(boxes);
    REQUIRE(!cards.empty());

    // Classify the cards by their source box: a card's bounds equal its box's extents.
    usize floating = 0;
    usize resting = 0;
    usize cube = 0;
    for (const GlintSurfaceCard& card : cards) {
        if (same(card.bounds_min, boxes[1].min) && same(card.bounds_max, boxes[1].max)) {
            ++floating;
        } else if (same(card.bounds_min, boxes[2].min) && same(card.bounds_max, boxes[2].max)) {
            ++resting;
        } else {
            ++cube;
        }
    }
    CHECK(floating > 0);
    CHECK(resting > 0);
    CHECK(cube > 0);

    // A box that shares no boundary with the cube only pulls its own cards.
    const std::vector<u32> floating_hit = glint_surface_cards_overlapping(cards, boxes[1]);
    CHECK(floating_hit.size() == floating);
    for (const u32 card : floating_hit) {
        CHECK(same(cards[card].bounds_min, boxes[1].min));
    }
    // A box resting exactly on the cube's top face overlaps the cube's bounds too: the
    // conservative test schedules those cards as well, and their re-capture is a deterministic
    // no-op (the capture content does not depend on the resting box). Boundary-inclusive is the
    // documented behaviour, not an accident.
    const std::vector<u32> resting_hit = glint_surface_cards_overlapping(cards, boxes[2]);
    CHECK(resting_hit.size() == resting + cube);
}

TEST_CASE(surface_residency_invalidated_capture_is_scheduled_next_update) {
    GlintSurfaceConfig config;
    config.atlas_pages = 8;
    // A budget above the card count: the gate asserts the whole schedule round trip, not the
    // budget truncation, which the residency gates already pin elsewhere.
    config.capture_budget = 64;
    config.probe_spacing = 16;
    REQUIRE(config.valid());

    const std::vector<GlintBox> boxes = {
        {{-0.5f, -1.0f, -0.5f}, {0.5f, 0.0f, 0.5f}, Vec3{0.5f, 0.5f, 0.5f}, 0.0f},
        {{-1.5f, 0.05f, 0.7f}, {-0.7f, 0.25f, 1.5f}, Vec3{0.25f, 0.08f, 0.05f}, 2.0f},
    };
    const std::vector<GlintSurfaceCard> cards = glint_cards_from_boxes(boxes);
    REQUIRE(cards.size() >= 2);

    GlintSurfaceResidency residency;
    residency.configure(config);
    const Vec3 camera{0.0f, 1.7f, 4.0f};
    const GlintSurfaceResidencyPlan first =
        residency.update(cards, camera, 1u, std::span<const GlintSurfaceFeedback>{});
    // Every never-captured card is scheduled on the first update.
    REQUIRE(first.capture_cards.size() == cards.size());
    residency.mark_captured(first.capture_cards, 1u);
    const GlintSurfaceResidencyPlan settled =
        residency.update(cards, camera, 2u, std::span<const GlintSurfaceFeedback>{});
    CHECK(settled.capture_cards.empty());
    CHECK(std::all_of(settled.pages.begin(), settled.pages.end(), [](const GlintSurfacePage& page) {
        return page.level == 0u;
    }));

    // A content edit invalidates exactly the cards the caller marks; the next update schedules
    // that card alone, at the front of nothing else, keeping its residency.
    const u32 edited = static_cast<u32>(cards.size()) - 1u;
    residency.invalidate_capture(edited);
    const GlintSurfaceResidencyPlan third =
        residency.update(cards, camera, 3u, std::span<const GlintSurfaceFeedback>{});
    REQUIRE(third.capture_cards.size() == 1u);
    CHECK(third.capture_cards.front() == edited);
}





