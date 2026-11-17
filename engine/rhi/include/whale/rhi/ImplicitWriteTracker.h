#pragma once


//
// Host-side, opt-in validation of *implicit* GPU texture writes across pipes. The tracker models
// the fence ordering a graphics / compute / upload submission actually establishes; it records
// nothing and reports nothing while validation is disabled. No Vulkan state is observed or
// changed: the hooks feed it host-side labels and the fence values the RHI already has.
//
// Key = (texture id, subresource mip/layer, pipe). A write or access on pipe P carries a fence
// point from one monotonically increasing host timeline. A write on P at V is ordered before an
// op on pipe Q only when Q has awaited a fence P signalled at >= V; same-pipe ops are always
// ordered by queue program order.

#include "whale/core/Config.h"
#include "whale/rhi/Resources.h"

#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::rhi {

enum class ImplicitWritePipe : u8 { Graphics = 0, Compute = 1, Upload = 2 };

[[nodiscard]] const char* implicit_write_pipe_name(ImplicitWritePipe pipe);

// A mip/layer pair, or the whole-resource sentinel used by transitions that cover every
// subresource of a texture.
struct ImplicitSubresource {
    u32 mip = 0;
    u32 layer = 0;
    bool whole_resource = false;

    [[nodiscard]] static ImplicitSubresource mip_level(u32 mip, u32 layer = 0) {
        return ImplicitSubresource{mip, layer, false};
    }
    [[nodiscard]] static ImplicitSubresource whole() { return ImplicitSubresource{0, 0, true}; }
};

// Stable identity for a Texture without touching its private implementation. Hooks and tests use
// the same address, so the key stays valid for the texture's lifetime.
[[nodiscard]] u64 implicit_texture_id(const Texture& texture);

// One cross-pipe race. Emitted at most once per (write op, access label, subresource) pair until
// reset_history() runs at GPU idle.
struct ImplicitWriteDiagnostic {
    u64 texture_id = 0;
    u32 mip = 0;
    u32 layer = 0;
    ImplicitWritePipe write_pipe = ImplicitWritePipe::Graphics;
    ImplicitWritePipe access_pipe = ImplicitWritePipe::Graphics;
    u64 write_fence = 0;
    u64 access_fence = 0;
    std::string write_label;
    std::string access_label;
};

// Read-only snapshot of one (texture, subresource, pipe) slot: last write and last access fence
// points plus the labels of the last operations on that pipe.
struct ImplicitWriteEntry {
    u64 texture_id = 0;
    u32 mip = 0;
    u32 layer = 0;
    ImplicitWritePipe pipe = ImplicitWritePipe::Graphics;
    bool has_write = false;
    u64 last_write_fence = 0;
    bool has_access = false;
    u64 last_access_fence = 0;
    std::string write_label;
    std::string access_label;
};

class ImplicitWriteTracker {
public:
    // The killswitch. A Device binds this to DeviceDesc::enable_validation; a standalone tracker
    // used by CPU tests can toggle it directly. While disabled every recording/ordering method
    // below is a no-op and the fence timeline does not move.
    void set_enabled(bool enabled) noexcept;
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }

    // Monotonic fence points. fence() advances the timeline and returns the pipe's new point;
    // current_fence() only reads it.
    u64 fence(ImplicitWritePipe pipe);
    [[nodiscard]] u64 current_fence(ImplicitWritePipe pipe) const;
    [[nodiscard]] u64 global_fence() const noexcept { return timeline_; }

    // Cross-pipe ordering. `observer` awaited a fence `signaler` signalled at `signaled_fence`.
    void note_await(ImplicitWritePipe observer, ImplicitWritePipe signaler, u64 signaled_fence);
    [[nodiscard]] u64 awaited_fence(ImplicitWritePipe observer, ImplicitWritePipe signaler) const;
    // compute_frame_completed(): compute writes up to now are visible to graphics and upload, and
    // the graphics-fence await recorded by submit_compute() is retired.
    void note_compute_completed();

    // Implicit GPU writes: initial texture upload, clear_color, copy_texture,
    // copy_buffer_to_texture, initial layout/clear. A write also checks for a race with earlier
    // writes on other pipes (write-after-write is itself an implicit-write race).
    void record_implicit_write(u64 texture_id, ImplicitSubresource subresource, std::string_view label,
                               ImplicitWritePipe pipe);
    // Descriptor binds / transitions / dispatches.
    void record_access(u64 texture_id, ImplicitSubresource subresource, std::string_view label,
                       ImplicitWritePipe pipe);
    // Attach a more specific caller label to the existing last write (e.g. the cooked texture
    // name at AssetUploader level). Does not advance a fence and never creates an entry.
    void relabel_last_write(u64 texture_id, ImplicitSubresource subresource, std::string_view label,
                            ImplicitWritePipe pipe);

    // Upload-context replay. submit_immediate() records its operations while capture is active;
    // ending the capture forwards them to the Graphics pipe at the graphics fence point, before
    // the immediate submission (and therefore before any frame submission) happens.
    void begin_upload_capture();
    void end_upload_capture_and_replay();

    // GPU idle clears entries, latched pairs and the diagnostic list. The timeline and the
    // cumulative diagnostic counter are preserved.
    void reset_history();

    [[nodiscard]] usize diagnostic_count() const noexcept { return diagnostics_.size(); }
    [[nodiscard]] usize total_diagnostic_count() const noexcept { return total_diagnostics_; }
    [[nodiscard]] usize entry_count() const noexcept { return entries_.size(); }
    [[nodiscard]] const std::vector<ImplicitWriteDiagnostic>& diagnostics() const noexcept {
        return diagnostics_;
    }
    [[nodiscard]] std::vector<ImplicitWriteEntry> entries() const noexcept {
        std::vector<ImplicitWriteEntry> snapshot;
        snapshot.reserve(entries_.size());
        for (const Entry& entry : entries_) {
            ImplicitWriteEntry out;
            out.texture_id = entry.texture_id;
            out.mip = entry.mip;
            out.layer = entry.layer;
            out.pipe = entry.pipe;
            out.has_write = entry.has_write;
            out.last_write_fence = entry.write_fence;
            out.has_access = entry.has_access;
            out.last_access_fence = entry.access_fence;
            out.write_label = entry.write_label;
            out.access_label = entry.access_label;
            snapshot.push_back(std::move(out));
        }
        return snapshot;
    }

private:
    struct Entry {
        u64 texture_id = 0;
        u32 mip = 0;
        u32 layer = 0;
        ImplicitWritePipe pipe = ImplicitWritePipe::Graphics;
        bool has_write = false;
        u64 write_fence = 0;
        u64 write_op = 0;
        std::string write_label;
        bool write_closed = false;
        bool has_access = false;
        u64 access_fence = 0;
        std::string access_label;
    };
    struct WriteRecord {
        u64 texture_id = 0;
        ImplicitWritePipe pipe = ImplicitWritePipe::Graphics;
        u64 fence = 0;
        u64 op = 0;
        std::string label;
        bool closed = false;
    };
    struct PendingOp {
        bool is_write = false;
        u64 texture_id = 0;
        ImplicitSubresource subresource;
        std::string label;
    };

    [[nodiscard]] bool ordered(ImplicitWritePipe write_pipe, u64 write_fence,
                               ImplicitWritePipe access_pipe) const;
    [[nodiscard]] Entry* find_entry(u64 texture_id, u32 mip, u32 layer, ImplicitWritePipe pipe);
    [[nodiscard]] std::vector<std::pair<u32, u32>> targets(u64 texture_id,
                                                           ImplicitSubresource subresource) const;
    void check_conflicts(u64 texture_id, ImplicitSubresource subresource, std::string_view label,
                         u64 fence, ImplicitWritePipe pipe);
    void report(u64 texture_id, u32 mip, u32 layer, ImplicitWritePipe write_pipe, u64 write_fence,
                u64 write_op, std::string_view write_label, ImplicitWritePipe access_pipe,
                u64 access_fence, std::string_view access_label);

    bool enabled_ = false;
    bool capture_active_ = false;
    u64 timeline_ = 0;
    u64 next_op_ = 1;
    u64 pipe_fence_[3]{};
    // awaited_[observer][signaler] = greatest signaler fence the observer has waited on.
    u64 awaited_[3][3]{};
    std::vector<PendingOp> pending_;
    std::vector<Entry> entries_;
    std::vector<WriteRecord> whole_writes_;
    std::set<std::string> latched_;
    std::vector<ImplicitWriteDiagnostic> diagnostics_;
    u64 total_diagnostics_ = 0;
};

// Per-device tracker registry, keyed by Device::Impl::device_token (unique for every create()).
// The two-argument form sets the killswitch on first registration; later calls never silently
// re-enable a tracker that validation code or a test deliberately disabled.
[[nodiscard]] ImplicitWriteTracker& implicit_write_tracker_for(u64 device_token,
                                                              bool validation_enabled);
[[nodiscard]] ImplicitWriteTracker& implicit_write_tracker_for(u64 device_token);

// FrameGraph pass label scope. The graph's operations are recorded by the CommandList hooks, so
// the current pass label is keyed by the CommandList pointer the graph is recording into; those
// hooks append it to their own labels instead of recording duplicate operations. The scope is
// inert when no validation tracker has ever been enabled.
class ImplicitWriteLabelScope {
public:
    ImplicitWriteLabelScope(const void* commands, std::string label);
    ~ImplicitWriteLabelScope();
    ImplicitWriteLabelScope(const ImplicitWriteLabelScope&) = delete;
    ImplicitWriteLabelScope& operator=(const ImplicitWriteLabelScope&) = delete;

private:
    bool pushed_ = false;
};

[[nodiscard]] std::string implicit_command_label(const void* commands);

} // namespace whale::rhi
