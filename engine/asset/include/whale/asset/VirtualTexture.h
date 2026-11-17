#pragma once

// Sparse virtual texture product (.kvtex) and its CPU-side residency model.
//
// The product is a compact page directory plus BC7 pages sliced from the
// source texture's cooked mip chain. Every page is exactly 128x128 texels
// (16 KiB of BC7). Low-resolution mips are packed into one "mip tail" page so
// a 4k source still occupies only a few thousand pages.
//
// Files are little-endian. Sections are ordered and aligned:
//
//   header (192) -> mip table -> virtual page table -> page directory ->
//   page data (64-byte aligned pages)
//
// Both hashes cover a defined byte range with their own field zeroed, so a
// reader can validate the manifest and the whole file independently. There is
// no timestamp, host path, or padding that depends on memory contents.

#include "whale/asset/CookedFormat.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/Hash.h"
#include "whale/core/FormatMagic.h"
#include "whale/core/UploadScheduler.h"

#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace whale::asset {

inline constexpr u32 kVtexMagic = format::magic_u32(format::kVirtualTexture);
inline constexpr u16 kVtexMajor = 1;
inline constexpr u16 kVtexMinor = 0;
inline constexpr u32 kVtexHeaderSize = 192;
inline constexpr u32 kVtexPageSize = 128;
inline constexpr u32 kVtexBlockSize = 4;
inline constexpr u32 kVtexBlocksPerPage = kVtexPageSize / kVtexBlockSize;
inline constexpr u32 kVtexBlockBytes = 16;
inline constexpr u32 kVtexPageBytes = kVtexBlocksPerPage * kVtexBlocksPerPage * kVtexBlockBytes; // 16384
inline constexpr u32 kVtexMaxPages = 65536;
inline constexpr u32 kVtexMaxMips = 32;
inline constexpr u32 kVtexMaxDimension = 16384;
inline constexpr u32 kVtexNoPage = 0xFFFFFFFFu;
inline constexpr u32 kVtexNoSlot = 0xFFFFFFFFu;
inline constexpr u32 kVtexMaxAnisoTaps = 8;

// Page codecs. The values match asset::TextureFormat, so a product and the
// sibling .ktex share one vocabulary. Both codecs use 4x4 blocks of 16 bytes,
// which is why a 128x128 page is 16 KiB for either and the rest of the format
// does not change.
inline constexpr u32 kVtexFormatBc7 = 2;
inline constexpr u32 kVtexFormatAstc4x4 = 4;

[[nodiscard]] inline bool vtex_format_valid(u32 format) {
    return format == kVtexFormatBc7 || format == kVtexFormatAstc4x4;
}

[[nodiscard]] const char* vtex_format_name(u32 format);

// Header flags reuse the .ktex vocabulary.
inline constexpr u32 kVtexFlagSrgb = kTextureFlagSrgb;
inline constexpr u32 kVtexFlagNormalMap = kTextureFlagNormalMap;
inline constexpr u32 kVtexFlagAll = kVtexFlagSrgb | kVtexFlagNormalMap;

// Page table entry flags (also stored in the GPU texture).
inline constexpr u8 kVtexEntryValid = 1U << 0;
inline constexpr u8 kVtexEntryDirect = 1U << 1;

struct VtexHeader {
    u32 magic = kVtexMagic;
    u16 major = kVtexMajor;
    u16 minor = kVtexMinor;
    u32 header_size = kVtexHeaderSize;
    u32 flags = 0;
    u32 format = kVtexFormatBc7;
    u32 width = 0;
    u32 height = 0;
    u32 page_size = kVtexPageSize;
    u32 mip_count = 0;
    u32 tail_mip = 0;
    u32 page_count = 0;         // physical pages in the file
    u32 virtual_page_count = 0; // entries in the virtual page table
    u32 max_pages_x = 0;
    u32 max_pages_y = 0;
    u64 mip_table_offset = kVtexHeaderSize;
    u64 page_table_offset = 0;
    u64 page_dir_offset = 0;
    u64 data_offset = 0;
    u64 file_size = 0;
    u64 manifest_hash_hi = 0;
    u64 manifest_hash_lo = 0;
    u64 payload_hash_hi = 0;
    u64 payload_hash_lo = 0;
    u32 page_bytes = kVtexPageBytes;
    u32 blocks_per_page_x = kVtexBlocksPerPage;
    u32 blocks_per_page_y = kVtexBlocksPerPage;
    u32 block_bytes = kVtexBlockBytes;
    u32 alpha_mode = static_cast<u32>(TextureAlphaMode::Opaque);
    u32 alpha_cutoff = 128;
    u8 fallback_color[4] = {0, 0, 0, 255};
    u32 reserved[9]{};
};

static_assert(sizeof(VtexHeader) == kVtexHeaderSize, "VtexHeader must match the 192-byte layout");
static_assert(offsetof(VtexHeader, mip_table_offset) == 56);
static_assert(offsetof(VtexHeader, page_bytes) == 128);
static_assert(offsetof(VtexHeader, fallback_color) == 152);

// 48 bytes per mip level. A tail level has pages_x == pages_y == 1 and points
// at the shared tail page; tail_x/tail_y are the block coordinates of that
// level inside the tail page.
struct VtexMipRecord {
    u32 width = 0;
    u32 height = 0;
    u32 pages_x = 0;
    u32 pages_y = 0;
    u32 first_page = 0;
    u32 page_count = 0;
    u32 tail = 0;
    u32 tail_page = kVtexNoPage;
    u32 tail_x = 0;
    u32 tail_y = 0;
    u32 reserved0 = 0;
    u32 reserved1 = 0;
};

static_assert(sizeof(VtexMipRecord) == 48, "VtexMipRecord must stay 48 bytes");

// 40 bytes per physical page. Pages are ordered by (mip, y, x), with the tail
// page last. offsets are absolute file offsets and 64-byte aligned.
struct VtexPageRecord {
    u64 offset = 0;
    u32 size = 0;
    u16 mip = 0;
    u16 x = 0;
    u16 y = 0;
    u16 tail = 0;
    u32 reserved = 0;
    u64 hash_hi = 0;
    u64 hash_lo = 0;
};

static_assert(sizeof(VtexPageRecord) == 40, "VtexPageRecord must stay 40 bytes");

struct VtexMip {
    u32 width = 0;
    u32 height = 0;
    u32 pages_x = 0;
    u32 pages_y = 0;
    u32 first_page = 0;
    u32 page_count = 0;
    bool tail = false;
    u32 tail_page = kVtexNoPage;
    u32 tail_x = 0; // texels inside the tail page
    u32 tail_y = 0;
};

struct VtexPage {
    u64 offset = 0;
    u32 size = 0;
    u16 mip = 0;
    u16 x = 0;
    u16 y = 0;
    u16 tail = 0;
    Hash128 hash;
};

struct VirtualTextureAsset {
    u16 version_major = kVtexMajor;
    u16 version_minor = kVtexMinor;
    u32 flags = 0;
    u32 format = kVtexFormatBc7;
    u32 width = 0;
    u32 height = 0;
    u32 page_size = kVtexPageSize;
    u32 mip_count = 0;
    u32 tail_mip = 0;
    u32 page_count = 0;
    u32 virtual_page_count = 0;
    u32 max_pages_x = 0;
    u32 max_pages_y = 0;
    TextureAlphaMode alpha_mode = TextureAlphaMode::Opaque;
    u32 alpha_cutoff = 128;
    std::array<u8, 4> fallback_color{0, 0, 0, 255};
    std::vector<VtexMip> mips;
    // Flattened by mip then row then column. Values index pages or kVtexNoPage.
    std::vector<u32> page_table;
    std::vector<VtexPage> pages;
    // The complete file bytes. Page records point into this buffer.
    std::vector<u8> data;

    [[nodiscard]] bool valid() const;
    [[nodiscard]] bool srgb() const { return (flags & kVtexFlagSrgb) != 0; }
    [[nodiscard]] bool normal_map() const { return (flags & kVtexFlagNormalMap) != 0; }
    [[nodiscard]] u32 page_table_offset(u32 mip) const;
    [[nodiscard]] u32 page_table_index(u32 mip, u32 x, u32 y) const;
    [[nodiscard]] bool decode_page_index(u32 index, u32& mip, u32& x, u32& y) const;
    [[nodiscard]] u32 mip_pages_x(u32 mip) const;
    [[nodiscard]] u32 mip_pages_y(u32 mip) const;
    [[nodiscard]] std::span<const u8> page_bytes(u32 page) const;
    [[nodiscard]] u32 blocks_x(u32 mip) const;
    [[nodiscard]] u32 blocks_y(u32 mip) const;
};

// Slices a cooked BC7 or ASTC 4x4 texture into .kvtex pages. The source must
// have a full mip chain. RGBA8/BC5/ASTC 6x6 products are rejected because their
// blocks are not 4x4 (ASTC 6x6 cannot tile a 128 px page exactly); the cooker
// builds the .ktex product first and derives pages from it, so page bytes are
// byte-identical to the corresponding region of the .ktex product.
struct VtexBuildOptions {
    u32 page_size = kVtexPageSize;
};

struct VtexBuildResult {
    std::vector<u8> bytes;
    VirtualTextureAsset asset;
};

// Deterministic packing of the tail levels into one 128x128 page. `slots`
// receives one block-space coordinate per level in [tail_mip, mip_count).
// Returns false when the levels do not fit in a single page.
struct VtexTailSlot {
    u32 x = 0;
    u32 y = 0;
};
[[nodiscard]] bool vtex_compute_tail_slots(u32 width, u32 height, u32 mip_count, u32 tail_mip,
                                           std::vector<VtexTailSlot>& slots);

[[nodiscard]] bool build_virtual_texture(const CookedTexture& source, VtexBuildResult& result,
                                         std::string* error = nullptr);

[[nodiscard]] bool parse_virtual_texture(std::span<const u8> bytes, VirtualTextureAsset& asset,
                                         std::string* error = nullptr);
[[nodiscard]] bool load_virtual_texture(const std::filesystem::path& path, VirtualTextureAsset& asset,
                                        std::string* error = nullptr);

// Runtime page-table entry after residency resolution. region and offset are
// in texels inside the physical page, so the GPU shader only needs the slot
// origin plus a scaled local coordinate.
struct VtexPageTableEntry {
    u32 slot = kVtexNoSlot;
    u16 offset_x = 0;
    u16 offset_y = 0;
    u16 region_x = 0;
    u16 region_y = 0;
    u8 source_mip = 0; // mip level whose content is resident for this entry
    u8 flags = 0;
    // 255 = freshest, 0 = oldest. Computed from the resident page's LRU touch
    // sequence; the debug heat map uses it without needing a second texture.
    u8 recency = 0;
};

// Packs one entry into the two Rgba8 texels used by the GPU page table.
//   texel 0: R = slot low, G = slot high, B = offset_x, A = offset_y
//   texel 1: R = region_x, G = region_y, B = flags, A = recency
void pack_vtex_page_table_entry(const VtexPageTableEntry& entry, u8 out[8]);

// CPU mirror of the debug heat-map colour ramp. `flags` is the page-table
// entry's flag byte, `recency` the 0..255 value from the second texel's alpha.
// The shader uses the same piecewise mapping:
//   missing           -> dark red
//   ancestor fallback -> amber, dark when stale
//   direct            -> green, dark teal when stale
struct VtexHeatColor {
    f32 r = 0.0f;
    f32 g = 0.0f;
    f32 b = 0.0f;
};
[[nodiscard]] VtexHeatColor vtex_heat_color(u8 flags, u8 recency);

// ---------------------------------------------------------------------------
// Residency manager
// ---------------------------------------------------------------------------

inline constexpr u64 kVtexDefaultBudgetBytes = 512ull * 1024ull * 1024ull;
inline constexpr u32 kVtexDefaultUploadsPerFrame = 32;

struct VtexResidencyConfig {
    u64 budget_bytes = kVtexDefaultBudgetBytes;
    // Physical atlas capacity in 128x128 page slots. 0 selects the number of
    // pages in the product (bounded by the budget).
    u32 atlas_slots = 0;
    // Atlas width in pages. 0 selects a near-square layout.
    u32 atlas_pages_x = 0;
    u32 max_uploads_per_frame = kVtexDefaultUploadsPerFrame;
    // v2 opt-in: budget the per-frame upload plan by estimated bytes as well as
    // item count. 0 keeps the v1 count-only behavior byte-for-byte.
    usize upload_byte_budget = 0;
};

struct VtexUpload {
    u32 page = kVtexNoPage; // physical page index from the file
    u32 slot = kVtexNoSlot; // atlas slot
};

struct VtexStats {
    u32 resident_pages = 0;
    u32 atlas_slots = 0;
    u32 total_pages = 0;
    u64 resident_bytes = 0;
    u64 budget_bytes = 0;
    u32 uploads_last_frame = 0;
    u32 evictions = 0;
    u64 feedback_requests = 0;
    u64 feedback_accepted = 0;
    u64 resolved_hits = 0;   // requested page or any resident ancestor
    u64 resolved_misses = 0; // no valid entry (below a one-page budget)
    u64 direct_hits = 0;     // the requested page itself is resident
    u64 fallback_hits = 0;   // an ancestor supplied the sample
    [[nodiscard]] f64 hit_rate() const {
        const u64 total = resolved_hits + resolved_misses;
        return total == 0 ? 0.0 : static_cast<f64>(resolved_hits) / static_cast<f64>(total);
    }
    [[nodiscard]] f64 direct_hit_rate() const {
        const u64 total = resolved_hits + resolved_misses;
        return total == 0 ? 0.0 : static_cast<f64>(direct_hits) / static_cast<f64>(total);
    }
};

class VtexResidency {
public:
    [[nodiscard]] bool create(const VirtualTextureAsset& asset, const VtexResidencyConfig& config,
                              std::string* error = nullptr);
    void reset();

    [[nodiscard]] const VirtualTextureAsset& asset() const { return *asset_; }
    [[nodiscard]] const VtexStats& stats() const { return stats_; }
    [[nodiscard]] const std::vector<VtexPageTableEntry>& page_table() const { return page_table_; }
    [[nodiscard]] bool pages_dirty() const { return pages_dirty_; }
    [[nodiscard]] u32 atlas_pages_x() const { return atlas_pages_x_; }
    [[nodiscard]] u32 atlas_pages_y() const { return atlas_pages_y_; }
    void clear_dirty() { pages_dirty_ = false; }

    // Deduplicates feedback page indices (mip + page coordinate already
    // decoded) and records the residency hit/miss counters. Returns the number
    // of unique requests accepted.
    u32 ingest_feedback(std::span<const u32> page_indices, u64 frame);

    // Allocates slots for missing requests (coarser requested mips are
    // allocated first so a requested parent is available before its children),
    // evicts least-recently-used pages under the budget, rebuilds the page
    // table with ancestor fallback, and returns this frame's upload plan. The
    // plan never exceeds max_uploads_per_frame. Callers that want a fallback
    // before the first feedback round should request and schedule the packed
    // mip tail once at creation (the renderer does this).
    [[nodiscard]] bool schedule(u64 frame, std::vector<VtexUpload>& uploads);
    // Census of the optional byte-budgeted upload plan. Empty when the config's
    // upload_byte_budget is zero.
    [[nodiscard]] const UploadSchedulerStats& upload_stats() const noexcept { return uploads_.stats(); }

    [[nodiscard]] bool resolve(u32 page_index, VtexPageTableEntry& entry) const;
    [[nodiscard]] bool resident(u32 page_index) const;
    [[nodiscard]] u32 slot_for(u32 page_index) const;

    // CPU model of the GLSL sampler: derivative mip selection with an
    // anisotropy clamp, page-table indirection, and the same fallback rules.
    struct CpuSample {
        bool valid = false;
        bool direct = false;
        u32 page_index = kVtexNoPage;
        VtexPageTableEntry entry;
        f32 mip_level = 0.0f;
        f32 physical_x = 0.0f;
        f32 physical_y = 0.0f;
    };

    [[nodiscard]] CpuSample sample_cpu(f32 u, f32 v, f32 du_dx, f32 dv_dx, f32 du_dy, f32 dv_dy,
                                       f32 max_aniso_log2) const;

    // Trilinear reference: the continuous LOD picks a lower and an upper mip
    // and the two resolved samples are cross-faded. `weight` is the blend
    // towards `upper`. `valid` is true when at least one level resolved.
    struct CpuTrilinearSample {
        bool valid = false;
        f32 lod = 0.0f;
        f32 weight = 0.0f;
        u32 mip_lower = 0;
        u32 mip_upper = 0;
        CpuSample lower;
        CpuSample upper;
    };

    [[nodiscard]] CpuTrilinearSample sample_cpu_trilinear(f32 u, f32 v, f32 du_dx, f32 dv_dx, f32 du_dy,
                                                          f32 dv_dy, f32 max_aniso_log2) const;

    // Anisotropic reference. The derivative footprint is reduced to a major
    // and a minor axis. The LOD follows the minor axis, offset by at most
    // log2(max_taps); the taps are spread along the major axis over the
    // elongation that the single minor-axis width does not cover. Each tap
    // resolves its own lower/upper mip pair with the same page-table contract
    // as the shader. `enabled == false` or `max_taps == 1` is exactly
    // sample_cpu_trilinear().
    struct CpuAnisoTap {
        CpuSample lower;
        CpuSample upper;
    };

    struct CpuAnisoSample {
        bool valid = false;
        bool enabled = false;
        f32 ratio = 1.0f;       // raw major / minor derivative length
        f32 aniso_ratio = 1.0f; // ratio after the tap clamp
        f32 lod = 0.0f;
        f32 weight = 0.0f; // blend towards the upper mip
        u32 max_taps = 1;
        u32 tap_count = 1;
        u32 mip_lower = 0;
        u32 mip_upper = 0;
        std::array<CpuAnisoTap, kVtexMaxAnisoTaps> taps;
    };

    [[nodiscard]] CpuAnisoSample sample_cpu_aniso(f32 u, f32 v, f32 du_dx, f32 dv_dx, f32 du_dy, f32 dv_dy,
                                                  f32 max_aniso_log2, u32 max_taps,
                                                  bool enabled = true) const;

    // Page index for a virtual page coordinate; kVtexNoPage when out of range.
    [[nodiscard]] u32 page_index(u32 mip, u32 x, u32 y) const;

private:
    struct ResidentPage {
        bool resident = false;
        u32 slot = kVtexNoSlot;
        u64 last_touch = 0;
        u64 touch_seq = 0;
    };

    [[nodiscard]] VtexPageTableEntry resolve_unchecked(u32 page_index, bool& direct) const;
    [[nodiscard]] CpuSample sample_cpu_level(f32 u, f32 v, u32 mip) const;
    void rebuild_page_table();
    [[nodiscard]] bool allocate_slot(u64 frame, const std::vector<u8>& locked, u32& slot);
    [[nodiscard]] bool evict_one(u64 frame, const std::vector<u8>& locked, u32& slot);

    const VirtualTextureAsset* asset_ = nullptr;
    VtexResidencyConfig config_{};
    UploadScheduler uploads_;
    u32 atlas_pages_x_ = 0;
    u32 atlas_pages_y_ = 0;
    std::vector<ResidentPage> pages_;
    std::vector<u32> free_slots_;
    std::vector<VtexPageTableEntry> page_table_;
    // Outstanding demand: one virtual page index per requested physical page.
    std::vector<u32> queued_virtual_;
    std::vector<u8> queued_flag_;
    std::vector<u32> request_counts_;
    std::vector<u64> frame_seen_; // physical page -> frame number, for per-frame dedup
    u64 touch_counter_ = 0;
    VtexStats stats_{};
    bool pages_dirty_ = true;
};

} // namespace whale::asset
