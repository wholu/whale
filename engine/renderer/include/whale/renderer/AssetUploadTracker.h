#pragma once

// Asset upload policy (architecture step 4e).
//
// `AssetUploader` executes an upload; this decides *what* to upload. The split exists so the policy is
// testable without a device: given the identities present in this frame and the revisions the asset layer
// reports, `AssetUploadTracker` answers missing / resident / stale / unusable and reports what should be
// evicted when the frame ends. The uploader then becomes a loop over those decisions.
//
// The rule that makes a hot reload safe: residency is keyed on `(id, revision)`, never on a pointer. A reload
// that rebuilds in place keeps the same address, so a pointer key would silently keep the stale GPU copy.
//
// (SSAM always-visible primitive retention); the Whale

// sentinel and is treated as seen by every `end_frame()`, so a visibility-driven caller can keep a shadow
// caster resident without pinning it by hand each frame. The opt-in is off by default and changes nothing
// for callers that do not set it.

#include "whale/asset/AssetId.h"
#include "whale/core/Config.h"

#include <limits>
#include <unordered_map>
#include <vector>

namespace whale::renderer {

enum class UploadDecision : u8 {
    // Nothing resident for this id: upload it.
    Missing = 0,
    // Resident at this revision: leave it alone.
    Resident = 1,
    // Resident at another revision: replace it (free then upload, in the caller's order).
    Stale = 2,
    // The asset says it cannot be used this frame; the caller must not upload, and must not draw a resident.
    Unusable = 3,
};

[[nodiscard]] const char* upload_decision_name(UploadDecision decision);

struct UploadCandidate {
    asset::AssetId id{};
    u32 revision = 0;
    u64 byte_size = 0;
    bool usable = true;
    // Opt-in: keep this id resident regardless of whether a visibility pass mentioned it this frame.
    // Default false so every existing caller keeps the exact same policy.
    bool always_visible = false;
};

// What one frame's decisions added up to. Cheap (four counters) and always available, so a build can log it
// without a flag and a test can assert on it without reaching into the maps.
struct UploadFrameStats {
    u32 missing = 0;
    u32 resident = 0;
    u32 stale = 0;
    u32 unusable = 0;
    u32 evicted = 0;

    [[nodiscard]] u32 decided() const { return missing + resident + stale + unusable; }
};

class AssetUploadTracker {
public:
    // Clock value pinned on always-visible residents. Finite updates are ignored while the flag is set, so
    // the sentinel cannot go stale. Exposed so a caller can compare an introspected clock without re-deriving
    // the constant (and so the request path and the update path agree on one value).
    static constexpr f32 kAlwaysVisibleLastRenderTime = std::numeric_limits<f32>::max();

    // Starts a frame. Evictions are reported by `end_frame()`, so one frame's decisions are one list.
    void begin_frame();

    // Decides one candidate and records the intent. A missing/stale intent is pending until the caller reports
    // back through `note_uploaded()`, which is what makes a failed upload retry instead of being remembered as
    // resident.
    [[nodiscard]] UploadDecision decide(const UploadCandidate& candidate);

    // The GPU copy now exists at this revision.
    void note_uploaded(const asset::AssetId& id, u32 revision, u64 byte_size);
    // The GPU copy was destroyed without a replacement.
    void note_evicted(const asset::AssetId& id);

    // Streaming-state update path: a visibility pass reports when this id was last drawn. For an
    // always-visible resident the clock is pinned at `kAlwaysVisibleLastRenderTime`, so a finite time here
    // is ignored rather than allowed to age the id towards eviction. This is the guard that keeps the flag
    // and the timestamp in agreement; a non-resident id has nothing to stamp and is ignored.
    void note_last_render_time(const asset::AssetId& id, f32 time);

    // Pins an id for the rest of the frame it is called in: an asset referenced on a slower cadence than the
    // frame (a shadow-only caster, an atlas page kept warm) must survive frames that do not mention it, or a
    // one-frame gap would evict and re-upload it every other frame. Pins are per-frame like `decide()`, so a
    // caller that stops pinning gives the id back to the normal policy.
    void retain(const asset::AssetId& id);

    // Ends the frame: every resident id no candidate mentioned this frame is reported for eviction (sorted by
    // id, so a log compares between runs) and forgotten.
    [[nodiscard]] std::vector<asset::AssetId> end_frame();

    [[nodiscard]] bool resident(const asset::AssetId& id) const;
    [[nodiscard]] u32 resident_revision(const asset::AssetId& id) const;
    [[nodiscard]] u64 resident_bytes() const { return resident_bytes_; }
    [[nodiscard]] std::size_t resident_count() const { return resident_.size(); }
    [[nodiscard]] std::size_t pending_count() const { return pending_.size(); }
    // Introspection for the opt-in: the sentinel for a flagged resident, the last finite time supplied through
    // `note_last_render_time()` for a normal one (0 for a normal resident never stamped). Non-residents have
    // no clock and report 0.
    [[nodiscard]] f32 last_render_time(const asset::AssetId& id) const;
    [[nodiscard]] bool is_always_visible(const asset::AssetId& id) const;
    // Decisions of the frame in progress; `evicted` is filled by `end_frame()`.
    [[nodiscard]] const UploadFrameStats& stats() const { return stats_; }
    [[nodiscard]] u32 frame_number() const { return frame_; }

private:
    struct Resident {
        u32 revision = 0;
        u64 byte_size = 0;
        bool seen = false;
        // Retention state for the opt-in. Both fields stay at their default for every candidate that does not
        // set `always_visible`, so the existing policy is untouched.
        f32 last_render_time = 0.0f;
        bool always_visible = false;
    };

    // Single write site for both clocks. The flag is learned in `decide()`, which runs before the upload
    // callback confirms residency, so `note_uploaded()` reads this intent instead of changing its signature.
    void stamp_visibility(Resident& entry, bool always_visible);

    // Hasher supplied locally: other code compares `AssetId`, nothing hashes it.
    struct Hash {
        [[nodiscard]] std::size_t operator()(const asset::AssetId& id) const noexcept {
            u64 mixed = id.hi * 0x9E3779B97F4A7C15ull ^ (id.lo + 0x165667B19E3779F9ull);
            mixed ^= mixed >> 29;
            mixed *= 0xBF58476D1CE4E5B9ull;
            mixed ^= mixed >> 32;
            return static_cast<std::size_t>(mixed);
        }
    };

    std::unordered_map<asset::AssetId, Resident, Hash> resident_;
    // This frame's flag for an id whose upload is still pending, so `note_uploaded()` can carry the opt-in
    // across the request/register hop. Per-frame like `pending_`; eviction clears it too. A resident's own flag
    // lives in `Resident` and is not tied to this map.
    std::unordered_map<asset::AssetId, bool, Hash> requested_visibility_;
    UploadFrameStats stats_{};
    std::vector<asset::AssetId> pending_;
    u64 resident_bytes_ = 0;
    u32 frame_ = 0;
};

} // namespace whale::renderer
