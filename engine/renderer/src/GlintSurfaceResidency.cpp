// GlintSurfaceResidency.cpp - The surface residency tracker (cards, pages, feedback, plan).
//
// Split out of engine/renderer/src/GlintSurfaces.cpp by the module-layout split lane. The
// definitions moved verbatim; the shared helpers now live in GlintSurfacesSupport.h.

#include "whale/renderer/GlintSurfaces.h"

#include "whale/core/Log.h"
#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>


#include "GlintSurfacesSupport.h"

namespace whale::renderer {

void GlintSurfaceResidency::configure(const GlintSurfaceConfig& config) {
    config_ = config;
    allocator_.reset(config.atlas_pages);
    physical_pages_.clear();
    last_used_.clear();
    captured_frame_.clear();
    frame_ = 0;
}

void GlintSurfaceResidency::reset() {
    allocator_.reset(config_.atlas_pages);
    physical_pages_.clear();
    last_used_.clear();
    captured_frame_.clear();
    frame_ = 0;
}

void GlintSurfaceResidency::invalidate_captures() {
    std::fill(captured_frame_.begin(), captured_frame_.end(),
              std::numeric_limits<u32>::max());
}

void GlintSurfaceResidency::invalidate_capture(u32 card) {
    if (card < captured_frame_.size()) {
        captured_frame_[card] = std::numeric_limits<u32>::max();
    }
}

GlintSurfaceResidencyPlan GlintSurfaceResidency::update(
    std::span<const GlintSurfaceCard> cards, const Vec3& camera_position, u32 frame_index,
    std::span<const GlintSurfaceFeedback> feedback) {
    GlintSurfaceResidencyPlan plan;
    frame_ = frame_index;
    if (physical_pages_.size() < cards.size()) {
        physical_pages_.resize(cards.size(), kGlintSurfaceInvalidPage);
        last_used_.resize(cards.size(), 0u);
        captured_frame_.resize(cards.size(), std::numeric_limits<u32>::max());
    }

    std::vector<u8> promoted(cards.size(), 0u);
    for (const GlintSurfaceFeedback& record : feedback) {
        if (record.card < promoted.size()) {
            promoted[record.card] = 1u;
        }
    }

    struct Candidate {
        u32 card = 0;
        f32 distance = 0.0f;
        u32 hits = 0;
        u32 last_used = 0;
    };
    std::vector<Candidate> candidates(cards.size());
    for (u32 card = 0; card < cards.size(); ++card) {
        const Vec3 to_card = cards[card].center - camera_position;
        candidates[card] = {card, length_squared(to_card), promoted[card] ? 1u : 0u,
                            last_used_.empty() ? 0u : last_used_[card]};
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.hits != b.hits) {
            return a.hits > b.hits;
        }
        if (a.distance != b.distance) {
            return a.distance < b.distance;
        }
        if (a.last_used != b.last_used) {
            return a.last_used < b.last_used;
        }
        return a.card < b.card;
    });

    const u32 desired = std::min<u32>(static_cast<u32>(cards.size()), config_.hi_page_count());
    std::vector<u8> keep(cards.size(), 0u);
    for (u32 index = 0; index < desired; ++index) {
        keep[candidates[index].card] = 1u;
    }

    // First release pages that no longer belong to the desired set, then allocate nearest-first.
    for (u32 card = 0; card < cards.size(); ++card) {
        if (keep[card] == 0u && physical_pages_[card] != kGlintSurfaceInvalidPage) {
            allocator_.free(physical_pages_[card]);
            physical_pages_[card] = kGlintSurfaceInvalidPage;
            plan.evicted_cards.push_back(card);
            ++plan.frees;
        }
    }
    for (u32 index = 0; index < desired; ++index) {
        const u32 card = candidates[index].card;
        if (physical_pages_[card] == kGlintSurfaceInvalidPage) {
            const u32 page = allocator_.allocate();
            if (page == kGlintSurfaceInvalidPage) {
                break;
            }
            physical_pages_[card] = page;
            ++plan.allocations;
        }
        if (captured_frame_[card] == std::numeric_limits<u32>::max()) {
            plan.capture_cards.push_back(card);
        }
        plan.resident_cards.push_back(card);
        last_used_[card] = frame_index;
    }

    // Capture list ordering: nearest first, then card index. The budget bounds pages/frame.
    std::sort(plan.capture_cards.begin(), plan.capture_cards.end(),
              [&](u32 a, u32 b) {
                  const Vec3 da = cards[a].center - camera_position;
                  const Vec3 db = cards[b].center - camera_position;
                  const f32 la = length_squared(da);
                  const f32 lb = length_squared(db);
                  if (la != lb) {
                      return la < lb;
                  }
                  return a < b;
              });
    const u32 capture_limit =
        std::min(config_.capture_budget, kGlintSurfaceCaptureListCapacity);
    if (plan.capture_cards.size() > capture_limit) {
        plan.capture_cards.resize(capture_limit);
    }
    // Deliberately no captured_frame_ stamp here: the plan only schedules work. The caller
    // stamps through mark_captured() once the capture dispatch has actually recorded. A pass
    // the graph culls therefore leaves its cards eligible for the next update.
    plan.pages = glint_build_page_table(config_, physical_pages_, frame_index);
    return plan;
}


} // namespace whale::renderer
