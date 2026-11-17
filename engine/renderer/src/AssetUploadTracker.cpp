#include "whale/renderer/AssetUploadTracker.h"

#include <algorithm>

// (SSAM always-visible primitive retention); the Whale
// analogue below is, not copied.

namespace whale::renderer {

const char* upload_decision_name(UploadDecision decision) {
    switch (decision) {
    case UploadDecision::Missing:
        return "missing";
    case UploadDecision::Resident:
        return "resident";
    case UploadDecision::Stale:
        return "stale";
    case UploadDecision::Unusable:
        return "unusable";
    }
    return "unknown";
}

void AssetUploadTracker::begin_frame() {
    ++frame_;
    for (auto& entry : resident_) {
        // Per-frame: an asset nothing referenced this frame becomes an eviction candidate, but the decision
        // belongs to `end_frame()` so a mid-frame query cannot evict what a later pass still needs.
        entry.second.seen = false;
    }
    pending_.clear();
    requested_visibility_.clear();
    stats_ = UploadFrameStats{};
}

void AssetUploadTracker::stamp_visibility(Resident& entry, bool always_visible) {
    if (entry.always_visible == always_visible) {
        // Keep an existing finite clock when the flag did not change. A flagged resident already holds the
        // sentinel (nothing else writes it), so there is nothing to re-stamp in that case either.
        return;
    }
    entry.always_visible = always_visible;
    // Both directions use the same pair of values, so the request path and the streaming-state update path
    // cannot disagree: flagged ids get the sentinel, unflagged ids get a finite clock.
    entry.last_render_time = always_visible ? kAlwaysVisibleLastRenderTime : 0.0f;
}

UploadDecision AssetUploadTracker::decide(const UploadCandidate& candidate) {
    const auto it = resident_.find(candidate.id);
    // Record the intent before the upload callback runs. A missing id becomes a resident in `note_uploaded()`,
    // which has no candidate argument; this is how the opt-in survives that hop.
    if (candidate.always_visible) {
        requested_visibility_[candidate.id] = true;
    } else {
        requested_visibility_.erase(candidate.id);
    }
    if (it != resident_.end()) {
        stamp_visibility(it->second, candidate.always_visible);
    }
    if (!candidate.usable) {
        ++stats_.unusable;
        if (it != resident_.end()) {
            it->second.seen = true;
        }
        // Never uploaded and unusable must not be uploaded; resident and unusable must not be drawn.
        return UploadDecision::Unusable;
    }
    if (it == resident_.end()) {
        ++stats_.missing;
        pending_.push_back(candidate.id);
        return UploadDecision::Missing;
    }
    it->second.seen = true;
    if (it->second.revision != candidate.revision) {
        ++stats_.stale;
        pending_.push_back(candidate.id);
        return UploadDecision::Stale;
    }
    ++stats_.resident;
    return UploadDecision::Resident;
}

void AssetUploadTracker::note_uploaded(const asset::AssetId& id, u32 revision, u64 byte_size) {
    Resident& entry = resident_[id];
    // Charge the new size, credit the old one: `resident_bytes()` stays exact across a replacement.
    resident_bytes_ = resident_bytes_ >= entry.byte_size ? resident_bytes_ - entry.byte_size : 0;
    entry.revision = revision;
    entry.byte_size = byte_size;
    entry.seen = true;
    resident_bytes_ += byte_size;
    // Same write site as `decide()`: the confirmed resident picks up the flag learned at request time. With no
    // decision this frame (an explicit register path), a resident keeps the flag it already had.
    const auto vis = requested_visibility_.find(id);
    const bool always_visible = vis == requested_visibility_.end() ? entry.always_visible : vis->second;
    stamp_visibility(entry, always_visible);
}

void AssetUploadTracker::note_evicted(const asset::AssetId& id) {
    const auto it = resident_.find(id);
    if (it == resident_.end()) {
        return;
    }
    resident_bytes_ = resident_bytes_ >= it->second.byte_size ? resident_bytes_ - it->second.byte_size : 0;
    resident_.erase(it);
    requested_visibility_.erase(id);
}

void AssetUploadTracker::note_last_render_time(const asset::AssetId& id, f32 time) {
    const auto it = resident_.find(id);
    if (it == resident_.end()) {
        return;
    }
    Resident& entry = it->second;
    if (entry.always_visible) {
        // Coupled guard: a flagged resident's clock is pinned at the sentinel. A finite timestamp from an
        // ordinary visibility pass must not overwrite it and start the id aging towards eviction again.
        return;
    }
    entry.last_render_time = time;
}

void AssetUploadTracker::retain(const asset::AssetId& id) {
    const auto it = resident_.find(id);
    if (it != resident_.end()) {
        // Only residents can be retained: pinning something never uploaded would hide a missing upload from
        // the policy instead of asking for it.
        it->second.seen = true;
    }
}

std::vector<asset::AssetId> AssetUploadTracker::end_frame() {
    std::vector<asset::AssetId> evicted;
    for (auto it = resident_.begin(); it != resident_.end();) {
        // An always-visible resident is seen by definition, including frames where no candidate mentioned it.
        // Ordinary residents still follow the original `seen`-only rule unchanged.
        if (it->second.seen || it->second.always_visible) {
            ++it;
            continue;
        }
        resident_bytes_ =
            resident_bytes_ >= it->second.byte_size ? resident_bytes_ - it->second.byte_size : 0;
        evicted.push_back(it->first);
        requested_visibility_.erase(it->first);
        it = resident_.erase(it);
    }
    std::sort(evicted.begin(), evicted.end(), [](const asset::AssetId& a, const asset::AssetId& b) {
        return a.hi != b.hi ? a.hi < b.hi : a.lo < b.lo;
    });
    pending_.clear();
    stats_.evicted = static_cast<u32>(evicted.size());
    return evicted;
}

bool AssetUploadTracker::resident(const asset::AssetId& id) const {
    return resident_.find(id) != resident_.end();
}

u32 AssetUploadTracker::resident_revision(const asset::AssetId& id) const {
    const auto it = resident_.find(id);
    return it == resident_.end() ? 0u : it->second.revision;
}

f32 AssetUploadTracker::last_render_time(const asset::AssetId& id) const {
    const auto it = resident_.find(id);
    return it == resident_.end() ? 0.0f : it->second.last_render_time;
}

bool AssetUploadTracker::is_always_visible(const asset::AssetId& id) const {
    const auto it = resident_.find(id);
    return it != resident_.end() && it->second.always_visible;
}

} // namespace whale::renderer
