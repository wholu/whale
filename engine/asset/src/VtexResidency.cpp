#include "whale/asset/VirtualTexture.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>

namespace whale::asset {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] u32 clamp_u32(u32 value, u32 low, u32 high) {
    return std::min(std::max(value, low), high);
}

[[nodiscard]] u16 clamp_u16(u32 value, u32 low, u32 high) {
    return static_cast<u16>(std::min(std::max(value, low), high));
}

// image sampling clamps pixel

// helpers are applied at the wrap/clamp/index sites of the CPU sampler so a NaN or Infinity can
// never reach a `static_cast<u32>`. Every finite value takes the original path below unchanged.
static inline f32 vtex_uv_wrap(f32 uv) {
    return std::isfinite(uv) ? uv - std::floor(uv) : 0.0f;
}

// NaN -> 0, +/-Inf -> the clamped edge, finite -> the Whale clamp (which keeps the epsilon that
// makes the last texel representable). `std::clamp` is kept for the finite path so its bits are
// identical to the previous inline expression.
static inline f32 vtex_uv_clamp(f32 uv) {
    if (std::isnan(uv)) {
        return 0.0f;
    }
    if (uv == std::numeric_limits<f32>::infinity()) {
        return 1.0f - 1.0e-6f;
    }
    if (uv == -std::numeric_limits<f32>::infinity()) {
        return 0.0f;
    }
    return std::clamp(uv, 0.0f, 1.0f - 1.0e-6f);
}

// UV = 1 addresses the last page (extent - 1), never row == extent. A finite uv in [0, 1] yields
// the same floor(uv * extent) clamp as the previous index expression; only non-finite inputs and
// a zero extent take the new guard.
static inline u32 vtex_uv_to_page(f32 uv, u32 extent) {
    if (!std::isfinite(uv) || extent == 0u) {
        return 0u;
    }
    const f32 scaled = uv * static_cast<f32>(extent);
    const f32 clamped = std::clamp(scaled, 0.0f, static_cast<f32>(extent - 1u));
    return static_cast<u32>(std::floor(clamped));
}

struct AncestorMapping {
    u32 page_x = 0;
    u32 page_y = 0;
};

// Maps an LRU touch sequence to the 0..255 heat-map recency byte. The scale is
// deliberately coarse: four touch events cost one step, so a static view keeps
// a visible gradient instead of saturating after a handful of frames.
[[nodiscard]] u8 recency_from_age(u64 age) {
    const u64 scaled = std::min<u64>(age * 4ull, 255ull);
    return static_cast<u8>(255ull - scaled);
}

[[nodiscard]] AncestorMapping map_ancestor(const VirtualTextureAsset& asset, u32 mip, u32 x, u32 y,
                                           u32 ancestor_mip) {
    const u32 child_pages_x = std::max(1u, asset.mip_pages_x(mip));
    const u32 ancestor_pages_x = std::max(1u, asset.mip_pages_x(ancestor_mip));
    const u32 child_pages_y = std::max(1u, asset.mip_pages_y(mip));
    const u32 ancestor_pages_y = std::max(1u, asset.mip_pages_y(ancestor_mip));
    AncestorMapping mapping;
    mapping.page_x = static_cast<u32>(static_cast<u64>(x) * ancestor_pages_x / child_pages_x);
    mapping.page_y = static_cast<u32>(static_cast<u64>(y) * ancestor_pages_y / child_pages_y);
    mapping.page_x = std::min(mapping.page_x, ancestor_pages_x - 1);
    mapping.page_y = std::min(mapping.page_y, ancestor_pages_y - 1);
    return mapping;
}

// Computes the physical sub-rectangle that a child page occupies inside an
// ancestor page. region is in physical-page texels; offset is the texel
// coordinate of the sub-rectangle's top-left corner inside that page.
void compute_subrect(const VirtualTextureAsset& asset, u32 mip, u32 x, u32 y, u32 ancestor_mip,
                     VtexPageTableEntry& entry) {
    const VtexMip& child = asset.mips[mip];
    const VtexMip& ancestor = asset.mips[ancestor_mip];
    const u32 child_pages_x = std::max(1u, child.pages_x);
    const u32 child_pages_y = std::max(1u, child.pages_y);

    if (ancestor_mip >= asset.tail_mip) {
        // The tail level owns one page whose useful area is the level size.
        const f64 region_x = static_cast<f64>(ancestor.width) / static_cast<f64>(child_pages_x);
        const f64 region_y = static_cast<f64>(ancestor.height) / static_cast<f64>(child_pages_y);
        const f64 offset_x =
            static_cast<f64>(ancestor.tail_x) + static_cast<f64>(x) * ancestor.width / child_pages_x;
        const f64 offset_y =
            static_cast<f64>(ancestor.tail_y) + static_cast<f64>(y) * ancestor.height / child_pages_y;
        entry.region_x = clamp_u16(static_cast<u32>(std::llround(std::max(1.0, region_x))), 1, 128);
        entry.region_y = clamp_u16(static_cast<u32>(std::llround(std::max(1.0, region_y))), 1, 128);
        entry.offset_x = clamp_u16(static_cast<u32>(std::llround(offset_x)), 0, 128u - entry.region_x);
        entry.offset_y = clamp_u16(static_cast<u32>(std::llround(offset_y)), 0, 128u - entry.region_y);
    } else {
        const u32 ancestor_pages_x = std::max(1u, ancestor.pages_x);
        const u32 ancestor_pages_y = std::max(1u, ancestor.pages_y);
        const f64 scaled_x = 128.0 * static_cast<f64>(ancestor_pages_x) / static_cast<f64>(child_pages_x);
        const f64 scaled_y = 128.0 * static_cast<f64>(ancestor_pages_y) / static_cast<f64>(child_pages_y);
        entry.region_x = clamp_u16(static_cast<u32>(std::llround(std::max(1.0, scaled_x))), 1, 128);
        entry.region_y = clamp_u16(static_cast<u32>(std::llround(std::max(1.0, scaled_y))), 1, 128);
        const f64 ancestor_local_x = static_cast<f64>(x) * ancestor_pages_x / child_pages_x;
        const f64 ancestor_local_y = static_cast<f64>(y) * ancestor_pages_y / child_pages_y;
        const f64 local_x = 128.0 * (ancestor_local_x - std::floor(ancestor_local_x));
        const f64 local_y = 128.0 * (ancestor_local_y - std::floor(ancestor_local_y));
        entry.offset_x =
            clamp_u16(static_cast<u32>(std::llround(std::max(0.0, local_x))), 0, 128u - entry.region_x);
        entry.offset_y =
            clamp_u16(static_cast<u32>(std::llround(std::max(0.0, local_y))), 0, 128u - entry.region_y);
    }
    entry.source_mip = static_cast<u8>(std::min(ancestor_mip, static_cast<u32>(255)));
}

} // namespace

bool VtexResidency::create(const VirtualTextureAsset& asset, const VtexResidencyConfig& config,
                           std::string* error) {
    reset();
    if (!asset.valid()) {
        set_error(error, "virtual texture residency needs a valid product");
        return false;
    }
    asset_ = &asset;
    config_ = config;
    if (config_.budget_bytes < kVtexPageBytes) {
        set_error(error, "virtual texture budget is smaller than one page");
        return false;
    }
    if (config_.max_uploads_per_frame == 0) {
        config_.max_uploads_per_frame = 1;
    }
    uploads_.clear();
    uploads_.set_byte_budget(config_.upload_byte_budget);
    uploads_.set_max_items(config_.max_uploads_per_frame);

    u32 slots = config_.atlas_slots;
    const u64 budget_slots = config_.budget_bytes / kVtexPageBytes;
    if (slots == 0) {
        slots = static_cast<u32>(std::min<u64>(asset.page_count, budget_slots));
    } else {
        slots = static_cast<u32>(std::min<u64>(slots, budget_slots));
    }
    slots = std::min(slots, asset.page_count);
    if (slots == 0) {
        set_error(error, "virtual texture budget cannot hold one page");
        return false;
    }
    config_.atlas_slots = slots;
    u32 pages_x = config_.atlas_pages_x;
    if (pages_x == 0) {
        pages_x = static_cast<u32>(std::ceil(std::sqrt(static_cast<f64>(slots))));
    }
    pages_x = std::clamp(pages_x, 1u, slots);
    atlas_pages_x_ = pages_x;
    atlas_pages_y_ = (slots + pages_x - 1) / pages_x;

    pages_.assign(asset.page_count, ResidentPage{});
    queued_flag_.assign(asset.page_count, 0);
    request_counts_.assign(asset.page_count, 0);
    frame_seen_.assign(asset.page_count, std::numeric_limits<u64>::max());
    free_slots_.clear();
    free_slots_.reserve(slots);
    for (u32 slot = slots; slot-- > 0;) {
        free_slots_.push_back(slot);
    }
    page_table_.assign(asset.virtual_page_count, VtexPageTableEntry{});
    stats_ = VtexStats{};
    stats_.atlas_slots = slots;
    stats_.total_pages = asset.page_count;
    stats_.budget_bytes = config_.budget_bytes;
    stats_.resident_pages = 0;
    stats_.resident_bytes = 0;
    touch_counter_ = 0;
    pages_dirty_ = true;
    rebuild_page_table();
    return true;
}

void VtexResidency::reset() {
    asset_ = nullptr;
    config_ = VtexResidencyConfig{};
    atlas_pages_x_ = 0;
    atlas_pages_y_ = 0;
    pages_.clear();
    free_slots_.clear();
    page_table_.clear();
    queued_virtual_.clear();
    queued_flag_.clear();
    request_counts_.clear();
    frame_seen_.clear();
    touch_counter_ = 0;
    stats_ = VtexStats{};
    pages_dirty_ = true;
}

u32 VtexResidency::page_index(u32 mip, u32 x, u32 y) const {
    if (asset_ == nullptr) {
        return kVtexNoPage;
    }
    return asset_->page_table_index(mip, x, y);
}

bool VtexResidency::resident(u32 page_index) const {
    if (asset_ == nullptr || page_index >= asset_->page_table.size()) {
        return false;
    }
    const u32 physical = asset_->page_table[page_index];
    return physical < pages_.size() && pages_[physical].resident;
}

u32 VtexResidency::slot_for(u32 page_index) const {
    if (asset_ == nullptr || page_index >= asset_->page_table.size()) {
        return kVtexNoSlot;
    }
    const u32 physical = asset_->page_table[page_index];
    if (physical >= pages_.size() || !pages_[physical].resident) {
        return kVtexNoSlot;
    }
    return pages_[physical].slot;
}

VtexPageTableEntry VtexResidency::resolve_unchecked(u32 page_index, bool& direct) const {
    VtexPageTableEntry entry;
    direct = false;
    if (asset_ == nullptr || page_index >= asset_->page_table.size()) {
        return entry;
    }
    u32 mip = 0;
    u32 x = 0;
    u32 y = 0;
    if (!asset_->decode_page_index(page_index, mip, x, y)) {
        return entry;
    }

    const u32 physical = asset_->page_table[page_index];
    if (physical < pages_.size() && pages_[physical].resident) {
        entry.slot = pages_[physical].slot;
        if (mip >= asset_->tail_mip) {
            compute_subrect(*asset_, mip, x, y, mip, entry);
        } else {
            entry.offset_x = 0;
            entry.offset_y = 0;
            entry.region_x = 128;
            entry.region_y = 128;
            entry.source_mip = static_cast<u8>(mip);
        }
        entry.flags = kVtexEntryValid | kVtexEntryDirect;
        entry.recency = recency_from_age(
            touch_counter_ > pages_[physical].touch_seq ? touch_counter_ - pages_[physical].touch_seq : 0);
        direct = true;
        return entry;
    }

    for (u32 d = 1; mip + d < asset_->mip_count; ++d) {
        const u32 ancestor_mip = mip + d;
        const AncestorMapping mapping = map_ancestor(*asset_, mip, x, y, ancestor_mip);
        const u32 ancestor_index = asset_->page_table_index(ancestor_mip, mapping.page_x, mapping.page_y);
        if (ancestor_index == kVtexNoPage) {
            continue;
        }
        const u32 ancestor_physical = asset_->page_table[ancestor_index];
        if (ancestor_physical >= pages_.size() || !pages_[ancestor_physical].resident) {
            continue;
        }
        entry.slot = pages_[ancestor_physical].slot;
        compute_subrect(*asset_, mip, x, y, ancestor_mip, entry);
        entry.flags = kVtexEntryValid;
        entry.recency = recency_from_age(touch_counter_ > pages_[ancestor_physical].touch_seq
                                             ? touch_counter_ - pages_[ancestor_physical].touch_seq
                                             : 0);
        return entry;
    }
    return entry;
}

void VtexResidency::rebuild_page_table() {
    if (asset_ == nullptr) {
        return;
    }
    page_table_.assign(asset_->virtual_page_count, VtexPageTableEntry{});
    for (u32 index = 0; index < asset_->virtual_page_count; ++index) {
        bool direct = false;
        page_table_[index] = resolve_unchecked(index, direct);
    }
}

bool VtexResidency::evict_one(u64 frame, const std::vector<u8>& locked, u32& slot) {
    u64 best_touch = std::numeric_limits<u64>::max();
    u64 best_seq = std::numeric_limits<u64>::max();
    u32 best_page = kVtexNoPage;
    for (u32 page = 0; page < pages_.size(); ++page) {
        const ResidentPage& resident_page = pages_[page];
        if (!resident_page.resident) {
            continue;
        }
        if (page < locked.size() && locked[page] != 0) {
            continue;
        }
        if (resident_page.last_touch >= frame) {
            continue;
        }
        if (resident_page.last_touch < best_touch ||
            (resident_page.last_touch == best_touch && resident_page.touch_seq < best_seq) ||
            (resident_page.last_touch == best_touch && resident_page.touch_seq == best_seq &&
             page < best_page)) {
            best_touch = resident_page.last_touch;
            best_seq = resident_page.touch_seq;
            best_page = page;
        }
    }
    if (best_page == kVtexNoPage) {
        return false;
    }
    slot = pages_[best_page].slot;
    pages_[best_page].resident = false;
    pages_[best_page].slot = kVtexNoSlot;
    stats_.resident_pages = stats_.resident_pages == 0 ? 0 : stats_.resident_pages - 1;
    stats_.resident_bytes =
        stats_.resident_bytes >= kVtexPageBytes ? stats_.resident_bytes - kVtexPageBytes : 0;
    ++stats_.evictions;
    pages_dirty_ = true;
    return true;
}

bool VtexResidency::allocate_slot(u64 frame, const std::vector<u8>& locked, u32& slot) {
    if (config_.atlas_slots == 0) {
        return false;
    }
    if (free_slots_.empty()) {
        if (!evict_one(frame, locked, slot)) {
            return false;
        }
        return true;
    }
    slot = free_slots_.back();
    free_slots_.pop_back();
    return true;
}

u32 VtexResidency::ingest_feedback(std::span<const u32> page_indices, u64 frame) {
    if (asset_ == nullptr) {
        return 0;
    }
    u32 accepted = 0;
    for (const u32 index : page_indices) {
        if (index >= asset_->page_table.size()) {
            continue;
        }
        const u32 physical = asset_->page_table[index];
        if (physical >= pages_.size()) {
            continue;
        }
        ++stats_.feedback_requests;
        bool direct = false;
        const VtexPageTableEntry entry = resolve_unchecked(index, direct);
        if ((entry.flags & kVtexEntryValid) != 0) {
            ++stats_.resolved_hits;
            if (direct) {
                ++stats_.direct_hits;
            } else {
                ++stats_.fallback_hits;
            }
        } else {
            ++stats_.resolved_misses;
        }
        if (frame_seen_[physical] != frame) {
            frame_seen_[physical] = frame;
            ++accepted;
            ++stats_.feedback_accepted;
        }
        ++request_counts_[physical];
        if (pages_[physical].resident) {
            pages_[physical].last_touch = frame;
            pages_[physical].touch_seq = ++touch_counter_;
            continue;
        }
        if (queued_flag_[physical] == 0) {
            queued_flag_[physical] = 1;
            queued_virtual_.push_back(index);
        }
    }
    return accepted;
}

bool VtexResidency::schedule(u64 frame, std::vector<VtexUpload>& uploads) {
    uploads.clear();
    if (asset_ == nullptr) {
        return false;
    }
    stats_.uploads_last_frame = 0;

    struct Candidate {
        u32 virtual_index = kVtexNoPage;
        u32 physical = kVtexNoPage;
        u32 mip = 0;
        u32 priority = 0;
    };
    std::vector<Candidate> candidates;
    std::vector<u8> seen(asset_->page_count, 0);
    const auto add_candidate = [&](u32 virtual_index) {
        if (virtual_index == kVtexNoPage || virtual_index >= asset_->page_table.size()) {
            return;
        }
        u32 mip = 0;
        u32 x = 0;
        u32 y = 0;
        if (!asset_->decode_page_index(virtual_index, mip, x, y)) {
            return;
        }
        const u32 physical = asset_->page_table[virtual_index];
        if (physical >= seen.size() || seen[physical] != 0) {
            return;
        }
        seen[physical] = 1;
        candidates.push_back(Candidate{virtual_index, physical, mip, request_counts_[physical]});
    };

    // Only the pages that feedback actually requested are scheduled. The renderer
    // preloads the packed mip tail on creation, so every page has a resident
    // ancestor from the first frame even when its own page is still queued.
    for (const u32 virtual_index : queued_virtual_) {
        u32 mip = 0;
        u32 x = 0;
        u32 y = 0;
        if (!asset_->decode_page_index(virtual_index, mip, x, y)) {
            continue;
        }
        add_candidate(virtual_index);
    }

    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.mip != b.mip) {
            return a.mip > b.mip; // coarser levels first so fallback always has a parent
        }
        if (a.priority != b.priority) {
            return a.priority > b.priority;
        }
        return a.virtual_index < b.virtual_index;
    });

    std::vector<u8> locked(asset_->page_count, 0);
    for (const Candidate& candidate : candidates) {
        if (candidate.physical < locked.size()) {
            locked[candidate.physical] = 1;
        }
    }

    // Optional byte budget: the same candidates go through UploadScheduler so a
    // frame's real GPU upload cost is bounded by bytes as well as item count.
    // The v1 (byte_budget == 0) path below is untouched.
    std::vector<UploadPlanItem> upload_plan;
    std::map<u64, const Candidate*> planned_candidates;
    const bool byte_budgeted = config_.upload_byte_budget != 0u;
    if (byte_budgeted) {
        for (const Candidate& candidate : candidates) {
            if (pages_[candidate.physical].resident) {
                continue;
            }
            UploadRequest request;
            request.key = static_cast<u64>(candidate.physical) + 1u;
            request.bytes = static_cast<usize>(kVtexPageBytes);
            request.priority = static_cast<i32>(std::min<u32>(candidate.mip, 1u << 20u)) * 4 +
                               static_cast<i32>(std::min<u32>(candidate.priority, 3u));
            request.generation = frame;
            uploads_.submit(request);
        }
        uploads_.plan(upload_plan);
        for (const Candidate& candidate : candidates) {
            planned_candidates.emplace(static_cast<u64>(candidate.physical) + 1u, &candidate);
        }
    }

    const auto allocate = [&](const Candidate& candidate) {
        if (uploads.size() >= config_.max_uploads_per_frame) {
            return;
        }
        if (pages_[candidate.physical].resident) {
            return;
        }
        // The atlas slot count is derived from the budget at create(), so a
        // page can always be admitted by evicting an unlocked resident page.
        // Checking resident_bytes here would deadlock streaming at exactly
        // the budget instead of applying LRU.
        u32 slot = kVtexNoSlot;
        if (!allocate_slot(frame, locked, slot)) {
            return;
        }
        pages_[candidate.physical].resident = true;
        pages_[candidate.physical].slot = slot;
        pages_[candidate.physical].last_touch = frame;
        pages_[candidate.physical].touch_seq = ++touch_counter_;
        ++stats_.resident_pages;
        stats_.resident_bytes += kVtexPageBytes;
        uploads.push_back(VtexUpload{candidate.physical, slot});
        locked[candidate.physical] = 1;
        pages_dirty_ = true;
    };

    if (byte_budgeted) {
        for (const UploadPlanItem& item : upload_plan) {
            const auto found = planned_candidates.find(item.key);
            if (found == planned_candidates.end()) {
                continue;
            }
            allocate(*found->second);
            // The GPU page is now resident; retire the pending upload request.
            if (generation_completion_enabled()) {
                // A newer frame may have re-queued this page while the upload ran.
                uploads_.complete(item.key, item.generation);
            } else {
                uploads_.complete(item.key);
            }
        }
    } else {
        for (const Candidate& candidate : candidates) {
            allocate(candidate);
        }
    }

    std::erase_if(queued_virtual_, [&](u32 virtual_index) {
        const u32 physical = asset_->page_table[virtual_index];
        if (physical >= pages_.size()) {
            return true;
        }
        if (pages_[physical].resident) {
            queued_flag_[physical] = 0;
            return true;
        }
        return false;
    });
    stats_.uploads_last_frame = static_cast<u32>(uploads.size());
    rebuild_page_table();
    return true;
}

bool VtexResidency::resolve(u32 page_index, VtexPageTableEntry& entry) const {
    if (page_index >= page_table_.size()) {
        entry = VtexPageTableEntry{};
        return false;
    }
    entry = page_table_[page_index];
    return (entry.flags & kVtexEntryValid) != 0;
}

VtexResidency::CpuSample VtexResidency::sample_cpu_level(f32 u, f32 v, u32 mip) const {
    CpuSample sample;
    if (asset_ == nullptr || mip >= asset_->mip_count) {
        return sample;
    }
    // The GPU shader repeats the product per UV tile with fract(); the CPU
    // reference mirrors that and keeps the last texel representable. Sanitize the
    // wrap/clamp/index chain before any integer cast.
    const f32 wrapped_u = vtex_uv_wrap(u);
    const f32 wrapped_v = vtex_uv_wrap(v);
    const f32 clamped_u = vtex_uv_clamp(wrapped_u);
    const f32 clamped_v = vtex_uv_clamp(wrapped_v);
    const u32 pages_x = std::max(1u, asset_->mip_pages_x(mip));
    const u32 pages_y = std::max(1u, asset_->mip_pages_y(mip));
    const f32 page_space_x = clamped_u * static_cast<f32>(pages_x);
    const f32 page_space_y = clamped_v * static_cast<f32>(pages_y);
    const u32 page_x = vtex_uv_to_page(clamped_u, pages_x);
    const u32 page_y = vtex_uv_to_page(clamped_v, pages_y);
    const u32 index = asset_->page_table_index(mip, page_x, page_y);
    if (index == kVtexNoPage) {
        return sample;
    }
    VtexPageTableEntry entry;
    if (!resolve(index, entry)) {
        return sample;
    }
    const f32 local_x = std::clamp(page_space_x - static_cast<f32>(page_x), 0.0f, 0.999999f);
    const f32 local_y = std::clamp(page_space_y - static_cast<f32>(page_y), 0.0f, 0.999999f);
    const u32 atlas_x = entry.slot % atlas_pages_x_;
    const u32 atlas_y = entry.slot / atlas_pages_x_;
    sample.valid = true;
    sample.direct = (entry.flags & kVtexEntryDirect) != 0;
    sample.page_index = index;
    sample.entry = entry;
    sample.mip_level = static_cast<f32>(mip);
    sample.physical_x = static_cast<f32>(atlas_x * kVtexPageSize + entry.offset_x) +
                        local_x * static_cast<f32>(entry.region_x);
    sample.physical_y = static_cast<f32>(atlas_y * kVtexPageSize + entry.offset_y) +
                        local_y * static_cast<f32>(entry.region_y);
    return sample;
}

VtexResidency::CpuSample VtexResidency::sample_cpu(f32 u, f32 v, f32 du_dx, f32 dv_dx, f32 du_dy, f32 dv_dy,
                                                   f32 max_aniso_log2) const {
    if (asset_ == nullptr) {
        return CpuSample{};
    }
    // Derivatives arrive in UV space, like the shader; scale them by the mip-0
    // size before reducing, exactly as vtex.glsl does.
    const f32 size_x = static_cast<f32>(std::max(1u, asset_->mips.empty() ? 1u : asset_->mips[0].width));
    const f32 size_y = static_cast<f32>(std::max(1u, asset_->mips.empty() ? 1u : asset_->mips[0].height));
    const f32 dx_x = du_dx * size_x;
    const f32 dy_x = dv_dx * size_y;
    const f32 dx_y = du_dy * size_x;
    const f32 dy_y = dv_dy * size_y;
    const f32 px = dx_x * dx_x + dy_x * dy_x;
    const f32 py = dx_y * dx_y + dy_y * dy_y;
    const f32 min_level = 0.5f * std::log2(std::max(std::min(px, py), 1.0e-20f));
    const f32 max_level = 0.5f * std::log2(std::max(std::max(px, py), 1.0e-20f));
    const f32 aniso_bias = std::min(max_level - min_level, std::max(max_aniso_log2, 0.0f));
    const f32 level = std::max(max_level - aniso_bias, 0.0f);
    const u32 mip = clamp_u32(static_cast<u32>(std::floor(level + 0.5f)), 0, asset_->mip_count - 1);
    return sample_cpu_level(u, v, mip);
}

VtexResidency::CpuTrilinearSample VtexResidency::sample_cpu_trilinear(f32 u, f32 v, f32 du_dx, f32 dv_dx,
                                                                      f32 du_dy, f32 dv_dy,
                                                                      f32 max_aniso_log2) const {
    CpuTrilinearSample sample;
    if (asset_ == nullptr) {
        return sample;
    }
    const f32 size_x = static_cast<f32>(std::max(1u, asset_->mips.empty() ? 1u : asset_->mips[0].width));
    const f32 size_y = static_cast<f32>(std::max(1u, asset_->mips.empty() ? 1u : asset_->mips[0].height));
    const f32 dx_x = du_dx * size_x;
    const f32 dy_x = dv_dx * size_y;
    const f32 dx_y = du_dy * size_x;
    const f32 dy_y = dv_dy * size_y;
    const f32 px = dx_x * dx_x + dy_x * dy_x;
    const f32 py = dx_y * dx_y + dy_y * dy_y;
    const f32 min_level = 0.5f * std::log2(std::max(std::min(px, py), 1.0e-20f));
    const f32 max_level = 0.5f * std::log2(std::max(std::max(px, py), 1.0e-20f));
    const f32 aniso_bias = std::min(max_level - min_level, std::max(max_aniso_log2, 0.0f));
    const f32 lod = std::max(max_level - aniso_bias, 0.0f);
    const f32 clamped_lod =
        std::min(lod, static_cast<f32>(asset_->mip_count > 0 ? asset_->mip_count - 1 : 0));
    const f32 floor_lod = std::floor(clamped_lod);
    sample.lod = lod;
    sample.mip_lower = clamp_u32(static_cast<u32>(floor_lod), 0, asset_->mip_count - 1);
    sample.mip_upper = std::min(sample.mip_lower + 1, asset_->mip_count - 1);
    sample.weight = sample.mip_upper == sample.mip_lower ? 0.0f : clamped_lod - floor_lod;
    sample.lower = sample_cpu_level(u, v, sample.mip_lower);
    sample.upper =
        sample.mip_upper == sample.mip_lower ? sample.lower : sample_cpu_level(u, v, sample.mip_upper);
    sample.valid = sample.lower.valid || sample.upper.valid;
    return sample;
}

VtexResidency::CpuAnisoSample VtexResidency::sample_cpu_aniso(f32 u, f32 v, f32 du_dx, f32 dv_dx, f32 du_dy,
                                                              f32 dv_dy, f32 max_aniso_log2, u32 max_taps,
                                                              bool enabled) const {
    CpuAnisoSample sample;
    sample.max_taps = std::clamp(max_taps, 1u, kVtexMaxAnisoTaps);
    if (asset_ == nullptr) {
        return sample;
    }
    if (!enabled || sample.max_taps == 1) {
        // Disabled parity: the caller gets the exact trilinear reference,
        // including its isotropic derivative reduction and mip weights.
        const CpuTrilinearSample trilinear =
            sample_cpu_trilinear(u, v, du_dx, dv_dx, du_dy, dv_dy, max_aniso_log2);
        sample.valid = trilinear.valid;
        sample.enabled = false;
        sample.lod = trilinear.lod;
        sample.weight = trilinear.weight;
        sample.mip_lower = trilinear.mip_lower;
        sample.mip_upper = trilinear.mip_upper;
        sample.tap_count = 1;
        sample.aniso_ratio = 1.0f;
        sample.taps[0].lower = trilinear.lower;
        sample.taps[0].upper = trilinear.upper;
        return sample;
    }

    const f32 size_x = static_cast<f32>(std::max(1u, asset_->mips.empty() ? 1u : asset_->mips[0].width));
    const f32 size_y = static_cast<f32>(std::max(1u, asset_->mips.empty() ? 1u : asset_->mips[0].height));
    const f32 dx_x = du_dx * size_x;
    const f32 dy_x = dv_dx * size_y;
    const f32 dx_y = du_dy * size_x;
    const f32 dy_y = dv_dy * size_y;
    const f32 len_x = std::sqrt(dx_x * dx_x + dy_x * dy_x);
    const f32 len_y = std::sqrt(dx_y * dx_y + dy_y * dy_y);
    const f32 len_major = std::max(len_x, len_y);
    const f32 len_minor = std::min(len_x, len_y);
    sample.ratio = len_major / std::max(len_minor, 1.0e-8f);

    const f32 major_log2 = std::log2(std::max(len_major, 1.0e-8f));
    const f32 minor_log2 = std::log2(std::max(len_minor, 1.0e-8f));
    const f32 aniso_log2 = std::min(major_log2 - minor_log2, std::max(max_aniso_log2, 0.0f));
    const f32 target_ratio = std::exp2(std::max(aniso_log2, 0.0f));
    sample.aniso_ratio = std::clamp(target_ratio, 1.0f, static_cast<f32>(sample.max_taps));

    u32 taps = 1;
    if (sample.aniso_ratio >= 1.5f) {
        while (taps < sample.max_taps && static_cast<f32>(taps) < sample.aniso_ratio - 1.0e-4f) {
            taps <<= 1;
        }
        taps = std::min(taps, sample.max_taps);
    }
    sample.tap_count = taps;
    sample.enabled = taps > 1;
    if (sample.tap_count == 1) {
        // A 1:1 footprint has no elongation; fall through to the exact
        // trilinear result so the disabled and single-tap paths agree.
        const CpuTrilinearSample trilinear =
            sample_cpu_trilinear(u, v, du_dx, dv_dx, du_dy, dv_dy, max_aniso_log2);
        sample.valid = trilinear.valid;
        sample.lod = trilinear.lod;
        sample.weight = trilinear.weight;
        sample.mip_lower = trilinear.mip_lower;
        sample.mip_upper = trilinear.mip_upper;
        sample.taps[0].lower = trilinear.lower;
        sample.taps[0].upper = trilinear.upper;
        return sample;
    }

    const f32 lod = std::max(major_log2 - aniso_log2, 0.0f);
    const f32 clamped_lod =
        std::min(lod, static_cast<f32>(asset_->mip_count > 0 ? asset_->mip_count - 1 : 0));
    const f32 floor_lod = std::floor(clamped_lod);
    sample.lod = lod;
    sample.mip_lower = clamp_u32(static_cast<u32>(floor_lod), 0, asset_->mip_count - 1);
    sample.mip_upper = std::min(sample.mip_lower + 1, asset_->mip_count - 1);
    sample.weight = sample.mip_upper == sample.mip_lower ? 0.0f : clamped_lod - floor_lod;

    // The minor axis already covers one tap width. Distribute the remaining
    // elongation along the major derivative direction, centred on the sample.
    const f32 span = len_minor * (sample.aniso_ratio - 1.0f);
    const bool major_is_x = len_x >= len_y;
    const f32 axis_u = major_is_x ? du_dx : du_dy;
    const f32 axis_v = major_is_x ? dv_dx : dv_dy;
    const f32 inv_major = len_major > 1.0e-8f ? 1.0f / len_major : 0.0f;
    for (u32 tap = 0; tap < sample.tap_count; ++tap) {
        const f32 t = (static_cast<f32>(tap) + 0.5f) / static_cast<f32>(sample.tap_count) - 0.5f;
        const f32 offset_scale = t * span * inv_major;
        const f32 tap_u = u + axis_u * offset_scale;
        const f32 tap_v = v + axis_v * offset_scale;
        sample.taps[tap].lower = sample_cpu_level(tap_u, tap_v, sample.mip_lower);
        sample.taps[tap].upper = sample.mip_upper == sample.mip_lower
                                     ? sample.taps[tap].lower
                                     : sample_cpu_level(tap_u, tap_v, sample.mip_upper);
        sample.valid = sample.valid || sample.taps[tap].lower.valid || sample.taps[tap].upper.valid;
    }
    return sample;
}

} // namespace whale::asset
