#pragma once

// Asset streaming driver (architecture step 5).
//
// `AssetUploadTracker` says what a frame needs; something has to *do* it. `AssetStreamer` is that loop, and it
// takes the device out of the picture by asking for two callbacks instead of owning an uploader: an upload
// callback ("make this resident, tell me if it worked") and a retire callback ("this may go away now"). The
// renderer supplies the real ones; a test supplies fakes. Keeping the loop device-free is what lets eviction
// order, retry-after-failure and stale replacement be gated without a GPU.
//
// Two rules the driver enforces on behalf of its callers:
//  * **A failed upload is not residency.** The tracker is only told about an upload that returned true, so the
//    next frame asks again instead of drawing an empty slot.
//  * **Retirement carries a drop frame.** An evicted asset's GPU objects may still be referenced by commands
//    in flight, so the callback receives the frame boundary the caller must not free before (the uploader's
//    own `frame_boundary_drop_frame()` convention, computed here so no caller gets it wrong).

#include "whale/asset/CookedMesh.h"
#include "whale/renderer/AssetUploadTracker.h"

#include <functional>
#include <vector>

namespace whale::renderer {

// Builds the policy's view of a cooked mesh: identity from the caller, bytes from the payload it would upload
// (vertices + indices + submesh table). Keeping this next to the streamer means the sample's cooked path cannot
// forget to charge a payload, which is the bug that makes a budget line quietly meaningless.
[[nodiscard]] UploadCandidate cooked_mesh_candidate(const asset::AssetId& id, u32 revision,
                                                   const asset::CookedMesh& mesh);

struct AssetStreamCallbacks {
    // Returns true when the payload is now resident. False means "not uploaded" — the id stays pending and is
    // asked for again next frame, which is what makes a transient failure self-healing.
    std::function<bool(const asset::AssetId& id, u32 revision)> upload;
    // Called once per id that left residency, with the earliest frame at which the caller may free it.
    std::function<void(const asset::AssetId& id, u64 drop_frame)> retire;
};

// Per-frame counters, so a caller can log one line instead of reconstructing intent.
struct AssetStreamFrame {
    u32 requested = 0;
    u32 uploaded = 0;
    u32 failed = 0;
    u32 evicted = 0;
    u32 retired = 0;
};

class AssetStreamer {
public:
    // `retire_delay` mirrors the uploader's frame-boundary convention: the drop frame is
    // `frame + retire_delay`, so objects stay alive for every submission that may still read them.
    explicit AssetStreamer(AssetUploadTracker& tracker, u32 retire_delay = 2)
        : tracker_(&tracker), retire_delay_(retire_delay) {}

    void begin_frame() { tracker_->begin_frame(); frame_stats_ = AssetStreamFrame{}; }

    // Asks for one asset. Uploads only when the policy says the payload is missing or stale, and confirms
    // residency only when the upload succeeded. Returns the decision the policy made, before the upload, so a
    // caller can log the intent even when the upload failed. The frame number is not needed here: retirement
    // is the only place a drop frame exists, and it is computed in `end_frame()`.
    UploadDecision request(const UploadCandidate& candidate, const AssetStreamCallbacks& callbacks) {
        ++frame_stats_.requested;
        const UploadDecision decision = tracker_->decide(candidate);
        if (decision != UploadDecision::Missing && decision != UploadDecision::Stale) {
            return decision;
        }
        if (!callbacks.upload) {
            ++frame_stats_.failed;
            return decision;
        }
        if (callbacks.upload(candidate.id, candidate.revision)) {
            tracker_->note_uploaded(candidate.id, candidate.revision, candidate.byte_size);
            ++frame_stats_.uploaded;
        } else {
            ++frame_stats_.failed;
        }
        return decision;
    }

    // Pins a resident for the rest of this frame (see `AssetUploadTracker::retain`).
    void retain(const asset::AssetId& id) { tracker_->retain(id); }

    // Streaming-state update path for the `always_visible` opt-in: a visibility pass reports when an id was
    // last drawn. Flagged residents ignore finite times, so their sentinel never goes stale.
    void note_last_render_time(const asset::AssetId& id, f32 time) { tracker_->note_last_render_time(id, time); }

    // Ends the frame: everything not requested or pinned retires, oldest-id first.
    AssetStreamFrame end_frame(const AssetStreamCallbacks& callbacks, u64 frame_number) {
        const std::vector<asset::AssetId> evicted = tracker_->end_frame();
        const u64 drop_frame = frame_number + retire_delay_;
        frame_stats_.evicted = static_cast<u32>(evicted.size());
        for (const asset::AssetId& id : evicted) {
            if (!callbacks.retire) {
                continue;
            }
            callbacks.retire(id, drop_frame);
            ++frame_stats_.retired;
        }
        return frame_stats_;
    }

    [[nodiscard]] const AssetUploadTracker& tracker() const { return *tracker_; }
    [[nodiscard]] const AssetStreamFrame& frame_stats() const { return frame_stats_; }

private:
    AssetUploadTracker* tracker_ = nullptr;
    u32 retire_delay_ = 2;
    AssetStreamFrame frame_stats_{};
};

} // namespace whale::renderer
