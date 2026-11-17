
// Host-side implicit-GPU-write tracker. No Vulkan calls, no renderer dependencies.

#include "whale/rhi/ImplicitWriteTracker.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace whale::rhi {
namespace {

constexpr usize kPipeCount = 3;
usize pipe_index(ImplicitWritePipe pipe) {
    return static_cast<usize>(pipe);
}

// Per-process registry. device_token is assigned once per Device::Impl, so a recreated device
// never inherits the previous device's latched diagnostics. unordered_map is node-based: a
// reference handed out here stays valid across later insertions.
std::mutex& registry_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<u64, ImplicitWriteTracker>& registry() {
    static std::unordered_map<u64, ImplicitWriteTracker> trackers;
    return trackers;
}

// Lets the FrameGraph label scope stay inert for processes that never enabled validation.
std::atomic<bool>& any_validation_enabled() {
    static std::atomic<bool> enabled{false};
    return enabled;
}

struct LabelFrame {
    const void* commands = nullptr;
    std::string label;
};

std::vector<LabelFrame>& label_stack() {
    static thread_local std::vector<LabelFrame> stack;
    return stack;
}

} // namespace

const char* implicit_write_pipe_name(ImplicitWritePipe pipe) {
    switch (pipe) {
    case ImplicitWritePipe::Graphics:
        return "Graphics";
    case ImplicitWritePipe::Compute:
        return "Compute";
    case ImplicitWritePipe::Upload:
        return "Upload";
    }
    return "Unknown";
}

u64 implicit_texture_id(const Texture& texture) {
    return static_cast<u64>(reinterpret_cast<std::uintptr_t>(std::addressof(texture)));
}

void ImplicitWriteTracker::set_enabled(bool enabled) noexcept {
    enabled_ = enabled;
    if (enabled) {
        any_validation_enabled().store(true, std::memory_order_relaxed);
    }
}

u64 ImplicitWriteTracker::fence(ImplicitWritePipe pipe) {
    if (!enabled_) {
        return 0;
    }
    const u64 value = ++timeline_;
    pipe_fence_[pipe_index(pipe)] = value;
    return value;
}

u64 ImplicitWriteTracker::current_fence(ImplicitWritePipe pipe) const {
    if (!enabled_) {
        return 0;
    }
    return pipe_fence_[pipe_index(pipe)];
}

void ImplicitWriteTracker::note_await(ImplicitWritePipe observer, ImplicitWritePipe signaler,
                                      u64 signaled_fence) {
    if (!enabled_) {
        return;
    }
    u64& slot = awaited_[pipe_index(observer)][pipe_index(signaler)];
    slot = std::max(slot, signaled_fence);
}

u64 ImplicitWriteTracker::awaited_fence(ImplicitWritePipe observer, ImplicitWritePipe signaler) const {
    if (!enabled_) {
        return 0;
    }
    return awaited_[pipe_index(observer)][pipe_index(signaler)];
}

void ImplicitWriteTracker::note_compute_completed() {
    if (!enabled_) {
        return;
    }
    const u64 compute_fence = current_fence(ImplicitWritePipe::Compute);
    note_await(ImplicitWritePipe::Graphics, ImplicitWritePipe::Compute, compute_fence);
    note_await(ImplicitWritePipe::Upload, ImplicitWritePipe::Compute, compute_fence);
 // The compute submission's wait on the previous graphics submission is retired with it; a
 // later graphics write must not inherit an ordering from an old wait.
    awaited_[pipe_index(ImplicitWritePipe::Compute)][pipe_index(ImplicitWritePipe::Graphics)] = 0;
}

bool ImplicitWriteTracker::ordered(ImplicitWritePipe write_pipe, u64 write_fence,
                                   ImplicitWritePipe access_pipe) const {
    if (write_pipe == access_pipe) {
        return true;
    }
    return awaited_[pipe_index(access_pipe)][pipe_index(write_pipe)] >= write_fence;
}

ImplicitWriteTracker::Entry* ImplicitWriteTracker::find_entry(u64 texture_id, u32 mip, u32 layer,
                                                             ImplicitWritePipe pipe) {
    for (Entry& entry : entries_) {
        if (entry.texture_id == texture_id && entry.mip == mip && entry.layer == layer &&
            entry.pipe == pipe) {
            return &entry;
        }
    }
    return nullptr;
}

std::vector<std::pair<u32, u32>> ImplicitWriteTracker::targets(u64 texture_id,
                                                               ImplicitSubresource subresource) const {
    std::vector<std::pair<u32, u32>> result;
    if (!subresource.whole_resource) {
        result.emplace_back(subresource.mip, subresource.layer);
        return result;
    }
 // A whole-resource transition covers every subresource that has an entry. Subresources with
 // no entry cannot hold a pending write, so they need no slot of their own.
    for (const Entry& entry : entries_) {
        if (entry.texture_id != texture_id) {
            continue;
        }
        const auto candidate = std::make_pair(entry.mip, entry.layer);
        if (std::find(result.begin(), result.end(), candidate) == result.end()) {
            result.push_back(candidate);
        }
    }
    if (result.empty()) {
        result.emplace_back(0u, 0u);
    }
    return result;
}

void ImplicitWriteTracker::report(u64 texture_id, u32 mip, u32 layer, ImplicitWritePipe write_pipe,
                                  u64 write_fence, u64 write_op, std::string_view write_label,
                                  ImplicitWritePipe access_pipe, u64 access_fence,
                                  std::string_view access_label) {
 // Latch per (write op, access label, subresource, pipes). Repeating the same access does not
 // emit a second diagnostic; a genuinely new write op after reset_history() can.
    const std::string key = std::to_string(write_op) + "|" + std::to_string(texture_id) + "|" +
                            std::to_string(mip) + "|" + std::to_string(layer) + "|" +
                            implicit_write_pipe_name(write_pipe) + "->" +
                            implicit_write_pipe_name(access_pipe) + "|" +
                            std::string(write_label) + ">" + std::string(access_label);
    if (!latched_.insert(key).second) {
        return;
    }

    ImplicitWriteDiagnostic diagnostic;
    diagnostic.texture_id = texture_id;
    diagnostic.mip = mip;
    diagnostic.layer = layer;
    diagnostic.write_pipe = write_pipe;
    diagnostic.access_pipe = access_pipe;
    diagnostic.write_fence = write_fence;
    diagnostic.access_fence = access_fence;
    diagnostic.write_label = std::string(write_label);
    diagnostic.access_label = std::string(access_label);
    diagnostics_.push_back(std::move(diagnostic));
    ++total_diagnostics_;
}

void ImplicitWriteTracker::check_conflicts(u64 texture_id, ImplicitSubresource subresource,
                                           std::string_view label, u64 fence,
                                           ImplicitWritePipe pipe) {
    for (const auto& [mip, layer] : targets(texture_id, subresource)) {
        for (usize index = 0; index < kPipeCount; ++index) {
            const ImplicitWritePipe writer_pipe = static_cast<ImplicitWritePipe>(index);
            if (writer_pipe == pipe) {
                continue;
            }
            Entry* entry = find_entry(texture_id, mip, layer, writer_pipe);
            if (entry != nullptr && entry->has_write && !entry->write_closed) {
                if (!ordered(writer_pipe, entry->write_fence, pipe)) {
                    report(texture_id, mip, layer, writer_pipe, entry->write_fence, entry->write_op,
                           entry->write_label, pipe, fence, label);
                }
                entry->write_closed = true;
                continue;
            }
 // No live per-subresource write: a whole-resource write on that pipe still covers
 // this subresource.
            for (WriteRecord& whole : whole_writes_) {
                if (whole.texture_id != texture_id || whole.pipe != writer_pipe || whole.closed) {
                    continue;
                }
                if (!ordered(writer_pipe, whole.fence, pipe)) {
                    report(texture_id, mip, layer, writer_pipe, whole.fence, whole.op, whole.label,
                           pipe, fence, label);
                }
                whole.closed = true;
            }
        }
    }
}

void ImplicitWriteTracker::record_implicit_write(u64 texture_id, ImplicitSubresource subresource,
                                                 std::string_view label, ImplicitWritePipe pipe) {
    if (!enabled_) {
        return;
    }
    if (capture_active_) {
        pending_.push_back(PendingOp{true, texture_id, subresource, std::string(label)});
        return;
    }
    const u64 write_fence = fence(pipe);
    check_conflicts(texture_id, subresource, label, write_fence, pipe);

    if (subresource.whole_resource) {
        WriteRecord* whole = nullptr;
        for (WriteRecord& record : whole_writes_) {
            if (record.texture_id == texture_id && record.pipe == pipe && !record.closed) {
                whole = &record;
                break;
            }
        }
        u64 whole_fence = write_fence;
        u64 whole_op = 0;
        if (whole != nullptr) {
 // Same-pipe, unobserved write: coalesce into the existing op so a later cross-pipe
 // access reports exactly one diagnostic with the most specific label - but advance
 // the record to the NEWEST fence point. Keeping the oldest one was unsound: an
 // observer that awaited the earlier write has not seen this one, yet ordered() was
 // asked about the earlier point and answered "ordered", so the race was never
 // reported. Measured on graphics writes at fence 1 and fence 2 with a compute pipe
 // that awaited fence 1: the fence-2 write produced no diagnostic (0, want 1). The
 // same staleness applied to the per-subresource path below.
            whole->fence = write_fence;
            whole->op = next_op_++;
            whole->label = std::string(label);
            whole_fence = whole->fence;
            whole_op = whole->op;
        } else {
            whole_op = next_op_++;
            whole_writes_.push_back(
                WriteRecord{texture_id, pipe, write_fence, whole_op, std::string(label), false});
        }
        for (Entry& entry : entries_) {
            if (entry.texture_id == texture_id && entry.pipe == pipe) {
 // A whole-resource write re-writes every subresource on this pipe, so every
 // entry's last write - open or already reported - is this one.
                entry.has_write = true;
                entry.write_fence = whole_fence;
                entry.write_op = whole_op;
                entry.write_closed = false;
                entry.write_label = std::string(label);
            }
        }
        return;
    }

    Entry* entry = find_entry(texture_id, subresource.mip, subresource.layer, pipe);
    if (entry == nullptr) {
        entries_.push_back(Entry{});
        entry = &entries_.back();
        entry->texture_id = texture_id;
        entry->mip = subresource.mip;
        entry->layer = subresource.layer;
        entry->pipe = pipe;
    }
    if (entry->has_write && !entry->write_closed) {
 // Coalesce the label but advance the fence point to the newest write: an observer that
 // awaited the earlier write has not seen this one (see the whole-resource note above).
        entry->write_fence = write_fence;
        entry->write_op = next_op_++;
        entry->write_label = std::string(label);
    } else {
        entry->has_write = true;
        entry->write_fence = write_fence;
        entry->write_op = next_op_++;
        entry->write_label = std::string(label);
        entry->write_closed = false;
    }
}

void ImplicitWriteTracker::record_access(u64 texture_id, ImplicitSubresource subresource,
                                         std::string_view label, ImplicitWritePipe pipe) {
    if (!enabled_) {
        return;
    }
    if (capture_active_) {
        pending_.push_back(PendingOp{false, texture_id, subresource, std::string(label)});
        return;
    }
    const u64 access_fence = fence(pipe);
    check_conflicts(texture_id, subresource, label, access_fence, pipe);

    for (const auto& [mip, layer] : targets(texture_id, subresource)) {
        Entry* entry = find_entry(texture_id, mip, layer, pipe);
        if (entry == nullptr) {
            entries_.push_back(Entry{});
            entry = &entries_.back();
            entry->texture_id = texture_id;
            entry->mip = mip;
            entry->layer = layer;
            entry->pipe = pipe;
        }
 // A whole-resource access covers every subresource for conflict checks, but
 // it must not overwrite a more specific last-operation label recorded earlier
 // on an individual mip (the reference keeps the last operation label per pipe/subresource).
        if (!entry->has_access || !subresource.whole_resource) {
            entry->has_access = true;
            entry->access_fence = access_fence;
            entry->access_label = std::string(label);
        }
    }
}

void ImplicitWriteTracker::relabel_last_write(u64 texture_id, ImplicitSubresource subresource,
                                              std::string_view label, ImplicitWritePipe pipe) {
    if (!enabled_ || capture_active_) {
        return;
    }
    for (const auto& [mip, layer] : targets(texture_id, subresource)) {
        if (Entry* entry = find_entry(texture_id, mip, layer, pipe);
            entry != nullptr && entry->has_write) {
            entry->write_label = std::string(label);
        }
    }
    for (WriteRecord& whole : whole_writes_) {
        if (whole.texture_id == texture_id && whole.pipe == pipe) {
            whole.label = std::string(label);
        }
    }
}

void ImplicitWriteTracker::begin_upload_capture() {
    if (!enabled_) {
        return;
    }
    capture_active_ = true;
    pending_.clear();
}

void ImplicitWriteTracker::end_upload_capture_and_replay() {
    if (!enabled_) {
        return;
    }
    capture_active_ = false;
    std::vector<PendingOp> ops = std::move(pending_);
    pending_.clear();
 // The upload context executes on the graphics queue. Forward every recorded op to Graphics
 // now, before the caller's vkQueueSubmit, so its fence point is the graphics point at submit
 // time and it is ordered ahead of later frame submissions.
    for (const PendingOp& op : ops) {
        if (op.is_write) {
            record_implicit_write(op.texture_id, op.subresource, op.label, ImplicitWritePipe::Graphics);
        } else {
            record_access(op.texture_id, op.subresource, op.label, ImplicitWritePipe::Graphics);
        }
    }
}

void ImplicitWriteTracker::reset_history() {
    if (!enabled_) {
        return;
    }
    entries_.clear();
    whole_writes_.clear();
    pending_.clear();
    capture_active_ = false;
    latched_.clear();
    diagnostics_.clear();
 // Keep the monotonic timeline and pipe fence points; only the observed history resets.
    for (auto& row : awaited_) {
        std::fill(std::begin(row), std::end(row), 0u);
    }
}

ImplicitWriteTracker& implicit_write_tracker_for(u64 device_token, bool validation_enabled) {
    std::lock_guard<std::mutex> lock(registry_mutex());
    auto [it, inserted] = registry().try_emplace(device_token);
    if (inserted) {
        it->second.set_enabled(validation_enabled);
    }
    return it->second;
}

ImplicitWriteTracker& implicit_write_tracker_for(u64 device_token) {
    std::lock_guard<std::mutex> lock(registry_mutex());
    return registry()[device_token];
}

ImplicitWriteLabelScope::ImplicitWriteLabelScope(const void* commands, std::string label)
    : pushed_(false) {
    if (!any_validation_enabled().load(std::memory_order_relaxed) || commands == nullptr) {
        return;
    }
    label_stack().push_back(LabelFrame{commands, std::move(label)});
    pushed_ = true;
}

ImplicitWriteLabelScope::~ImplicitWriteLabelScope() {
    if (pushed_) {
        label_stack().pop_back();
    }
}

std::string implicit_command_label(const void* commands) {
    if (!any_validation_enabled().load(std::memory_order_relaxed) || commands == nullptr) {
        return {};
    }
    auto& stack = label_stack();
    for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
        if (it->commands == commands && !it->label.empty()) {
            return it->label;
        }
    }
    return {};
}

} // namespace whale::rhi
