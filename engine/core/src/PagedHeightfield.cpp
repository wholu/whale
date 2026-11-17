#include "whale/terrain/PagedHeightfield.h"

#include "whale/math/Math.h"
#include "whale/terrain/PageProvider.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <utility>

namespace whale::terrain {
namespace {

constexpr u32 kSerializedHeightfieldMagic = 0x464C4845u; // "EHLF"
constexpr u16 kSerializedHeightfieldVersion = 1;
// A validated field may hold at most this many base pages. Combined with the
// expected-page-count check below, a tiny malformed blob cannot make create()
// allocate a continent-sized hierarchy.
constexpr u32 kMaxHeightfieldBasePages = 1u << 16;

inline f32 clamp01(f32 value) {
    return clamp(value, 0.0f, 1.0f);
}

inline u32 hash_u32(u32 value) {
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    value ^= value >> 16u;
    return value;
}

inline u32 hash2(i32 x, i32 z, u32 seed) {
    return hash_u32(static_cast<u32>(x) * 0x9e3779b9u ^ static_cast<u32>(z) * 0x85ebca6bu ^ seed);
}

inline f32 hash_unit(u32 value) {
    return static_cast<f32>(value & 0x00ffffffu) / 16777216.0f;
}

inline f32 smoothstep01(f32 value) {
    const f32 t = clamp01(value);
    return t * t * (3.0f - 2.0f * t);
}

inline f32 value_noise(f32 x, f32 z, u32 seed) {
    const f32 floor_x = std::floor(x);
    const f32 floor_z = std::floor(z);
    const i32 ix = static_cast<i32>(floor_x);
    const i32 iz = static_cast<i32>(floor_z);
    const f32 fx = x - floor_x;
    const f32 fz = z - floor_z;
    const f32 ux = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f);
    const f32 uz = fz * fz * fz * (fz * (fz * 6.0f - 15.0f) + 10.0f);
    const f32 a = hash_unit(hash2(ix, iz, seed));
    const f32 b = hash_unit(hash2(ix + 1, iz, seed));
    const f32 c = hash_unit(hash2(ix, iz + 1, seed));
    const f32 d = hash_unit(hash2(ix + 1, iz + 1, seed));
    return lerp(lerp(a, b, ux), lerp(c, d, ux), uz);
}

inline f32 fbm(f32 x, f32 z, u32 seed, u32 octaves) {
    f32 amplitude = 1.0f;
    f32 frequency = 1.0f;
    f32 sum = 0.0f;
    f32 normalization = 0.0f;
    for (u32 octave = 0; octave < octaves; ++octave) {
        sum += value_noise(x * frequency, z * frequency, seed + octave * 0x9e3779b9u) * amplitude;
        normalization += amplitude;
        amplitude *= 0.5f;
        frequency *= 2.03f;
    }
    return normalization > 0.0f ? sum / normalization : 0.0f;
}

inline u64 fnv1a(u64 state, const void* data, usize size) {
    const auto* bytes = static_cast<const u8*>(data);
    for (usize index = 0; index < size; ++index) {
        state ^= bytes[index];
        state *= 0x100000001b3ull;
    }
    return state;
}

struct Writer {
    std::vector<u8>& out;

    void put_u16(u16 value) {
        out.push_back(static_cast<u8>(value & 0xFFu));
        out.push_back(static_cast<u8>((value >> 8u) & 0xFFu));
    }
    void put_u32(u32 value) {
        for (u32 shift = 0; shift < 32u; shift += 8u) {
            out.push_back(static_cast<u8>((value >> shift) & 0xFFu));
        }
    }
    void put_i32(i32 value) { put_u32(static_cast<u32>(value)); }
    void put_u64(u64 value) {
        for (u32 shift = 0; shift < 64u; shift += 8u) {
            out.push_back(static_cast<u8>((value >> shift) & 0xFFu));
        }
    }
    void put_f32(f32 value) {
        u32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        put_u32(bits);
    }
};

struct Reader {
    std::span<const u8> in;
    usize cursor = 0;
    bool ok = true;

    [[nodiscard]] usize remaining() const { return cursor <= in.size() ? in.size() - cursor : 0; }
    [[nodiscard]] bool need(usize bytes) {
        if (!ok || remaining() < bytes) {
            ok = false;
            return false;
        }
        return true;
    }
    u16 u16_value() {
        if (!need(2)) {
            return 0;
        }
        const u16 value =
            static_cast<u16>(in[cursor]) | static_cast<u16>(static_cast<u16>(in[cursor + 1]) << 8u);
        cursor += 2;
        return value;
    }
    u32 u32_value() {
        if (!need(4)) {
            return 0;
        }
        u32 value = 0;
        for (u32 shift = 0; shift < 32u; shift += 8u) {
            value |= static_cast<u32>(in[cursor++]) << shift;
        }
        return value;
    }
    i32 i32_value() { return static_cast<i32>(u32_value()); }
    u64 u64_value() {
        if (!need(8)) {
            return 0;
        }
        u64 value = 0;
        for (u32 shift = 0; shift < 64u; shift += 8u) {
            value |= static_cast<u64>(in[cursor++]) << shift;
        }
        return value;
    }
    f32 f32_value() {
        const u32 bits = u32_value();
        f32 value = 0.0f;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }
};

u64 hash_page_payload(const HeightPage& page) {
    u64 state = 0xcbf29ce484222325ull;
    state = fnv1a(state, &page.key.level, sizeof(page.key.level));
    state = fnv1a(state, &page.key.x, sizeof(page.key.x));
    state = fnv1a(state, &page.key.z, sizeof(page.key.z));
    state = fnv1a(state, &page.quads, sizeof(page.quads));
    state = fnv1a(state, &page.spacing, sizeof(page.spacing));
    state = fnv1a(state, &page.size_meters, sizeof(page.size_meters));
    state = fnv1a(state, &page.origin_x, sizeof(page.origin_x));
    state = fnv1a(state, &page.origin_z, sizeof(page.origin_z));
    state = fnv1a(state, &page.min_height, sizeof(page.min_height));
    state = fnv1a(state, &page.max_height, sizeof(page.max_height));
    state = fnv1a(state, page.samples.data(), page.samples.size() * sizeof(f32));
    return state;
}

void update_page_extents(HeightPage& page) {
    f32 low = std::numeric_limits<f32>::max();
    f32 high = std::numeric_limits<f32>::lowest();
    for (const f32 value : page.samples) {
        low = std::min(low, value);
        high = std::max(high, value);
    }
    if (!(low <= high)) {
        low = 0.0f;
        high = 0.0f;
    }
    page.min_height = low;
    page.max_height = high;
}

} // namespace

u64 HeightPage::compute_content_hash() const noexcept {
    return hash_page_payload(*this);
}

std::vector<u8> HeightPage::encode() const {
    std::vector<u8> bytes;
    bytes.reserve(kHeightPageEncodedBytes);
    Writer writer{bytes};
    writer.put_u32(kHeightPageMagic);
    writer.put_u16(kHeightPageFormatVersion);
    writer.put_u16(static_cast<u16>(quads));
    writer.put_u32(key.level);
    writer.put_i32(key.x);
    writer.put_i32(key.z);
    writer.put_f32(spacing);
    writer.put_f32(size_meters);
    writer.put_f32(origin_x);
    writer.put_f32(origin_z);
    writer.put_f32(min_height);
    writer.put_f32(max_height);
    writer.put_u64(content_hash);
    for (const f32 value : samples) {
        writer.put_f32(value);
    }
    return bytes;
}

std::optional<HeightPage> HeightPage::decode(std::span<const u8> bytes) {
    if (bytes.size() != kHeightPageEncodedBytes) {
        return std::nullopt;
    }
    Reader reader{bytes};
    if (reader.u32_value() != kHeightPageMagic || reader.u16_value() != kHeightPageFormatVersion) {
        return std::nullopt;
    }
    HeightPage page;
    const u16 quads = reader.u16_value();
    if (!reader.ok || quads != kHeightPageQuads) {
        return std::nullopt;
    }
    page.quads = quads;
    page.key.level = reader.u32_value();
    page.key.x = reader.i32_value();
    page.key.z = reader.i32_value();
    page.spacing = reader.f32_value();
    page.size_meters = reader.f32_value();
    page.origin_x = reader.f32_value();
    page.origin_z = reader.f32_value();
    page.min_height = reader.f32_value();
    page.max_height = reader.f32_value();
    page.content_hash = reader.u64_value();
    if (!reader.ok) {
        return std::nullopt;
    }
    // A valid hash is not enough: a NaN/Inf sample or header float would poison the sampler and
    // collapse the page extents to 0. Reject the whole page instead of installing it.
    if (!std::isfinite(page.spacing) || !(page.spacing > 0.0f) || !std::isfinite(page.size_meters) ||
        !(page.size_meters >= 0.0f) || !std::isfinite(page.origin_x) || !std::isfinite(page.origin_z) ||
        !std::isfinite(page.min_height) || !std::isfinite(page.max_height)) {
        return std::nullopt;
    }
    for (f32& value : page.samples) {
        value = reader.f32_value();
    }
    if (!reader.ok || reader.remaining() != 0) {
        return std::nullopt;
    }
    for (const f32 value : page.samples) {
        if (!std::isfinite(value)) {
            return std::nullopt;
        }
    }
    if (page.compute_content_hash() != page.content_hash) {
        return std::nullopt;
    }
    return page;
}

bool PagedHeightfield::create(const HeightfieldCreateInfo& info) {
    if (!install_descriptor(info)) {
        return false;
    }
    clear(0.0f);
    return valid() && is_resident(root_page());
}

bool PagedHeightfield::install_descriptor(const HeightfieldCreateInfo& info) {
    if (info.width < 2 || info.height < 2 || info.page_quads != kHeightPageQuads ||
        info.resident_budget_bytes == 0 || !std::isfinite(info.spacing) || !(info.spacing > 0.0f) ||
        !std::isfinite(info.height_scale) || !std::isfinite(info.origin.x) || !std::isfinite(info.origin.y) ||
        !std::isfinite(info.origin.z)) {
        return false;
    }
    // Keep create() and deserialize() on the same hierarchy bound. Without this
    // a tiny descriptor with a continent-sized width/height can make clear()
    // materialise hundreds of millions of pages.
    const u32 page_columns = (info.width - 1u + info.page_quads - 1u) / info.page_quads;
    const u32 page_rows = (info.height - 1u + info.page_quads - 1u) / info.page_quads;
    if (page_columns == 0u || page_rows == 0u || page_columns > kMaxHeightfieldBasePages ||
        page_rows > kMaxHeightfieldBasePages ||
        static_cast<u64>(page_columns) * page_rows > kMaxHeightfieldBasePages) {
        return false;
    }
    width_ = info.width;
    height_ = info.height;
    spacing_ = info.spacing;
    height_scale_ = info.height_scale > 0.0f ? info.height_scale : 1.0f;
    origin_ = info.origin;
    page_quads_ = info.page_quads;
    budget_bytes_ = info.resident_budget_bytes;
    page_columns_ = page_columns;
    page_rows_ = page_rows;
    const u32 max_side = std::max(page_columns_, page_rows_);
    u32 levels = 1;
    u32 span = 1;
    while (span < max_side) {
        span <<= 1u;
        ++levels;
    }
    level_count_ = levels;
    store_.clear();
    invalidate_page_info();
    resident_.clear();
    lru_.clear();
    resident_bytes_ = 0;
    access_clock_ = 0;
    evictions_ = 0;
    return true;
}

void PagedHeightfield::clear(f32 height_meters) {
    if (page_columns_ == 0 || page_rows_ == 0) {
        return;
    }
    store_.clear();
    invalidate_page_info();
    for (u32 pz = 0; pz < page_rows_; ++pz) {
        for (u32 px = 0; px < page_columns_; ++px) {
            HeightPage page;
            page.key = PageKey{0, static_cast<i32>(px), static_cast<i32>(pz)};
            page.quads = page_quads_;
            page.spacing = spacing_;
            page.size_meters = static_cast<f32>(page_quads_) * spacing_;
            page.origin_x = origin_.x + static_cast<f32>(px * page_quads_) * spacing_;
            page.origin_z = origin_.z + static_cast<f32>(pz * page_quads_) * spacing_;
            page.samples.fill(height_meters);
            update_page_extents(page);
            page.content_hash = page.compute_content_hash();
            store_page(std::move(page));
        }
    }
    rebuild_levels();
    min_height_ = height_meters;
    max_height_ = height_meters;
    resident_.clear();
    lru_.clear();
    resident_bytes_ = 0;
    (void)ensure_resident(root_page());
    prime_residency();
    clear_dirty_pages();
    write_cursor_.reset();
}

bool PagedHeightfield::create_from_samples(u32 width, u32 height, f32 spacing, f32 height_scale, Vec3 origin,
                                           std::span<const f32> heights) {
    if (heights.size() != static_cast<usize>(width) * height) {
        return false;
    }
    // A NaN/Inf source sample would install a page the sampler cannot sanitise.
    for (const f32 value : heights) {
        if (!std::isfinite(value)) {
            return false;
        }
    }
    HeightfieldCreateInfo info;
    info.width = width;
    info.height = height;
    info.spacing = spacing;
    info.height_scale = height_scale;
    info.origin = origin;
    // install_descriptor() leaves the store empty; the loop below installs the
    // real pages directly instead of encoding, hashing and priming a zero field
    // only to discard it.
    // It also takes the streaming budget from the descriptor it is handed, and this descriptor
    // carries the 128 MiB default, so re-seeding an existing field replaced the caller's cap.
    // Keep the previous policy, the way deserialize() does for the same reason.
    const usize previous_budget = budget_bytes_;
    if (!install_descriptor(info)) {
        return false;
    }
    if (previous_budget != 0) {
        budget_bytes_ = previous_budget;
    }
    for (u32 pz = 0; pz < page_rows_; ++pz) {
        for (u32 px = 0; px < page_columns_; ++px) {
            HeightPage page;
            page.key = PageKey{0, static_cast<i32>(px), static_cast<i32>(pz)};
            page.quads = page_quads_;
            page.spacing = spacing_;
            page.size_meters = static_cast<f32>(page_quads_) * spacing_;
            page.origin_x = origin_.x + static_cast<f32>(px * page_quads_) * spacing_;
            page.origin_z = origin_.z + static_cast<f32>(pz * page_quads_) * spacing_;
            for (u32 j = 0; j < kHeightPageSamplesPerSide; ++j) {
                const u32 base_z = std::min(pz * page_quads_ + j, height_ - 1u);
                for (u32 i = 0; i < kHeightPageSamplesPerSide; ++i) {
                    const u32 base_x = std::min(px * page_quads_ + i, width_ - 1u);
                    page.samples[static_cast<usize>(j) * kHeightPageSamplesPerSide + i] =
                        heights[static_cast<usize>(base_z) * width_ + base_x];
                }
            }
            update_page_extents(page);
            page.content_hash = page.compute_content_hash();
            store_page(std::move(page));
        }
    }
    rebuild_levels();
    rebuild_extents();
    resident_.clear();
    lru_.clear();
    resident_bytes_ = 0;
    (void)ensure_resident(root_page());
    prime_residency();
    clear_dirty_pages();
    write_cursor_.reset();
    return valid();
}

void PagedHeightfield::generate_fbm(u32 seed, f32 amplitude) {
    if (!valid()) {
        return;
    }
    const f32 safe_amplitude = amplitude > 0.0f ? amplitude : height_scale_;
    const f32 extent_x = static_cast<f32>(width_ - 1u) * spacing_;
    const f32 extent_z = static_cast<f32>(height_ - 1u) * spacing_;
    const f32 feature_size = std::max(extent_x, extent_z) * 0.18f;
    std::vector<f32> heights(static_cast<usize>(width_) * height_);
    for (u32 z = 0; z < height_; ++z) {
        for (u32 x = 0; x < width_; ++x) {
            const f32 local_x = static_cast<f32>(x) * spacing_;
            const f32 local_z = static_cast<f32>(z) * spacing_;
            const f32 local_u = local_x - extent_x * 0.5f;
            const f32 local_v = local_z - extent_z * 0.5f;
            const f32 centre_falloff = 1.0f - smoothstep01(std::sqrt(local_u * local_u + local_v * local_v) /
                                                           (std::max(extent_x, extent_z) * 0.58f));
            const f32 rolling =
                (fbm(local_x / feature_size, local_z / feature_size, seed, 5) * 2.0f - 1.0f) * 0.72f;
            const f32 ridge = (1.0f - std::fabs(fbm(local_x / (feature_size * 0.45f),
                                                    local_z / (feature_size * 0.45f), seed ^ 0x51ed270bu, 3) *
                                                    2.0f -
                                                1.0f)) *
                              0.28f;
            const f32 height = (rolling + ridge * centre_falloff) * safe_amplitude;
            heights[static_cast<usize>(z) * width_ + x] = height;
        }
    }
    const usize budget = budget_bytes_;
    (void)create_from_samples(width_, height_, spacing_, height_scale_, origin_, heights);
    set_page_budget(budget);
}

u32 PagedHeightfield::level_pages_x(u32 level) const {
    return (page_columns_ + (1u << level) - 1u) >> level;
}

u32 PagedHeightfield::level_pages_z(u32 level) const {
    return (page_rows_ + (1u << level) - 1u) >> level;
}

void PagedHeightfield::store_page(HeightPage page) {
    page.content_hash = page.compute_content_hash();
    cache_page_info(page);
    store_[page.key] = page.encode();
    dirty_pages_.insert(page.key);
    write_all_done_ = false;
}

bool PagedHeightfield::decode_stored(const PageKey& key, HeightPage& out) const {
    return load_page(key, out);
}

bool PagedHeightfield::load_page(const PageKey& key, HeightPage& out) const {
    const auto found = store_.find(key);
    if (found != store_.end()) {
        const std::optional<HeightPage> page = HeightPage::decode(found->second);
        if (!page.has_value()) {
            return false;
        }
        out = *page;
        return true;
    }
    if (provider_ == nullptr) {
        return false;
    }
    std::vector<u8> bytes;
    if (!provider_->read_page(key, bytes)) {
        return false;
    }
    const std::optional<HeightPage> page = HeightPage::decode(bytes);
    if (!page.has_value() || page->key != key) {
        return false;
    }
    out = *page;
    cache_page_info(*page);
    return true;
}

void PagedHeightfield::cache_page_info(const HeightPage& page) const {
    PageInfo info;
    info.key = page.key;
    info.origin_x = page.origin_x;
    info.origin_z = page.origin_z;
    info.size_meters = page.size_meters;
    info.spacing = page.spacing;
    info.min_height = page.min_height;
    info.max_height = page.max_height;
    info.content_hash = page.content_hash;
    info_cache_[page.key] = info;
}

bool PagedHeightfield::page_key_in_range(const PageKey& key) const {
    return key.level < level_count_ && key.x >= 0 && key.z >= 0 &&
           static_cast<u32>(key.x) < level_pages_x(key.level) &&
           static_cast<u32>(key.z) < level_pages_z(key.level);
}

HeightPage PagedHeightfield::make_zero_page(const PageKey& key) const {
    HeightPage page;
    page.key = key;
    page.quads = page_quads_;
    const u32 cells = page_span_at(key.level);
    page.spacing = spacing_ * static_cast<f32>(1u << key.level);
    page.size_meters = static_cast<f32>(cells) * spacing_;
    page.origin_x = origin_.x + static_cast<f32>(key.x * static_cast<i32>(cells)) * spacing_;
    page.origin_z = origin_.z + static_cast<f32>(key.z * static_cast<i32>(cells)) * spacing_;
    page.samples.fill(0.0f);
    update_page_extents(page);
    page.content_hash = page.compute_content_hash();
    return page;
}

void PagedHeightfield::rebuild_levels() {
    if (level_count_ <= 1 || store_.empty()) {
        return;
    }
    std::map<PageKey, HeightPage> cache;
    for (u32 pz = 0; pz < page_rows_; ++pz) {
        for (u32 px = 0; px < page_columns_; ++px) {
            HeightPage page;
            if (decode_stored(PageKey{0, static_cast<i32>(px), static_cast<i32>(pz)}, page)) {
                cache[page.key] = page;
            }
        }
    }
    for (u32 level = 1; level < level_count_; ++level) {
        const u32 cells = page_quads_ << level;
        const u32 pages_x = level_pages_x(level);
        const u32 pages_z = level_pages_z(level);
        for (u32 pz = 0; pz < pages_z; ++pz) {
            for (u32 px = 0; px < pages_x; ++px) {
                HeightPage page;
                page.key = PageKey{level, static_cast<i32>(px), static_cast<i32>(pz)};
                page.quads = page_quads_;
                page.spacing = spacing_ * static_cast<f32>(1u << level);
                page.size_meters = static_cast<f32>(cells) * spacing_;
                page.origin_x = origin_.x + static_cast<f32>(px * cells) * spacing_;
                page.origin_z = origin_.z + static_cast<f32>(pz * cells) * spacing_;
                // A coarse sample is an average, so averaging its own extrema would shrink the
                // page bounds and make frustum culling and heightfield raycasts clip real peaks.
                // Carry the true extrema of every child page that feeds this page instead.
                f32 true_low = std::numeric_limits<f32>::max();
                f32 true_high = std::numeric_limits<f32>::lowest();
                for (u32 j = 0; j < kHeightPageSamplesPerSide; ++j) {
                    for (u32 i = 0; i < kHeightPageSamplesPerSide; ++i) {
                        // Sample-unit index in the previous level: one previous sample covers
                        // 2^(level-1) base cells.
                        const u32 prev_sample_x = (px * cells + i * (1u << level)) >> (level - 1u);
                        const u32 prev_sample_z = (pz * cells + j * (1u << level)) >> (level - 1u);
                        const u32 prev_px =
                            std::min(prev_sample_x / page_quads_, level_pages_x(level - 1u) - 1u);
                        const u32 prev_pz =
                            std::min(prev_sample_z / page_quads_, level_pages_z(level - 1u) - 1u);
                        const PageKey prev_key{level - 1, static_cast<i32>(prev_px),
                                               static_cast<i32>(prev_pz)};
                        const auto found = cache.find(prev_key);
                        f32 sum = 0.0f;
                        u32 count = 0;
                        const HeightPage* prev = found != cache.end() ? &found->second : nullptr;
                        if (prev != nullptr) {
                            true_low = std::min(true_low, prev->min_height);
                            true_high = std::max(true_high, prev->max_height);
                        }
                        const u32 local_x = prev_sample_x - prev_px * page_quads_;
                        const u32 local_z = prev_sample_z - prev_pz * page_quads_;
                        for (u32 dz = 0; dz < 2; ++dz) {
                            for (u32 dx = 0; dx < 2; ++dx) {
                                const u32 sample_x = prev_sample_x + dx;
                                const u32 sample_z = prev_sample_z + dz;
                                f32 sourced = 0.0f;
                                bool used = false;
                                // Under the gate, a shared sample comes from the canonical
                                // lower-right page (or a neighbour duplicate), so coarse
                                // levels agree with the canonical fine reads.
                                if (edge_copy_guard_ && is_shared_grid_vertex(sample_x, sample_z)) {
                                    used = canonical_cached_value(cache, level - 1u, sample_x, sample_z, sourced);
                                }
                                if (!used && prev != nullptr) {
                                    sourced = prev->at(local_x + dx, local_z + dz);
                                    used = true;
                                }
                                if (used) {
                                    sum += sourced;
                                    ++count;
                                }
                            }
                        }
                        page.samples[static_cast<usize>(j) * kHeightPageSamplesPerSide + i] =
                            count > 0 ? sum / static_cast<f32>(count) : 0.0f;
                    }
                }
                if (true_low <= true_high) {
                    page.min_height = true_low;
                    page.max_height = true_high;
                } else {
                    update_page_extents(page);
                }
                page.content_hash = page.compute_content_hash();
                store_page(std::move(page));
            }
        }
        // Keep the freshly built level as the downsample source for the next one.
        cache.clear();
        for (u32 z = 0; z < pages_z; ++z) {
            for (u32 x = 0; x < pages_x; ++x) {
                HeightPage page;
                if (decode_stored(PageKey{level, static_cast<i32>(x), static_cast<i32>(z)}, page)) {
                    cache[page.key] = page;
                }
            }
        }
    }
}

void PagedHeightfield::rebuild_extents() {
    f32 low = std::numeric_limits<f32>::max();
    f32 high = std::numeric_limits<f32>::lowest();
    bool any = false;
    for (u32 pz = 0; pz < page_rows_; ++pz) {
        for (u32 px = 0; px < page_columns_; ++px) {
            HeightPage page;
            if (!decode_stored(PageKey{0, static_cast<i32>(px), static_cast<i32>(pz)}, page)) {
                continue;
            }
            for (u32 j = 0; j < kHeightPageSamplesPerSide; ++j) {
                const u32 base_z = std::min(pz * page_quads_ + j, height_ - 1u);
                for (u32 i = 0; i < kHeightPageSamplesPerSide; ++i) {
                    const u32 base_x = std::min(px * page_quads_ + i, width_ - 1u);
                    const f32 value = page.samples[static_cast<usize>(base_z - pz * page_quads_) *
                                                       kHeightPageSamplesPerSide +
                                                   (base_x - px * page_quads_)];
                    low = std::min(low, value);
                    high = std::max(high, value);
                    any = true;
                }
            }
        }
    }
    if (!any || !(low <= high)) {
        low = 0.0f;
        high = 0.0f;
    }
    min_height_ = low;
    max_height_ = high;
}


// "no edit layers/weightmaps/ULandscapeComponent/Add Component tool" scope note
// live in PagedHeightfield.h. store_page() below is the package-dirtying
// analogue; the canonical read helpers on this block never insert dirty keys.
void PagedHeightfield::reset_edge_copy_counters() noexcept {
    edge_copies_written_ = 0;
    canonical_fallbacks_ = 0;
    single_page_writes_ = 0;
}

bool PagedHeightfield::is_shared_grid_vertex(u32 x, u32 z) const noexcept {
    return page_quads_ != 0u &&
           ((x > 0u && x % page_quads_ == 0u) || (z > 0u && z % page_quads_ == 0u));
}

void PagedHeightfield::write_single_page_sample(u32 x, u32 z, f32 value) {
    // The last sample of a page-aligned field (grid width-1) belongs to the final
    // page as its local sample 64, not to a phantom page one past the table.
    const u32 px = std::min(x / page_quads_, page_columns_ - 1u);
    const u32 pz = std::min(z / page_quads_, page_rows_ - 1u);
    HeightPage page;
    if (!decode_stored(PageKey{0, static_cast<i32>(px), static_cast<i32>(pz)}, page)) {
        return;
    }
    page.samples[static_cast<usize>(z - pz * page_quads_) * kHeightPageSamplesPerSide +
                 (x - px * page_quads_)] = value;
    update_page_extents(page);
    store_page(std::move(page));
}

void PagedHeightfield::write_edge_copies(u32 x, u32 z, f32 value) {
    // Every page that owns this vertex receives the same value. A seam at a multiple of
    // page_quads_ has two owners per axis (four at a corner); the field's last row/column
    // only has the final page, so no phantom page is ever created or marked dirty.
    u32 columns[2];
    u32 column_count = 0u;
    const u32 right = std::min(x / page_quads_, page_columns_ - 1u);
    columns[column_count++] = right;
    if (x > 0u && x % page_quads_ == 0u) {
        const u32 left = x / page_quads_ - 1u;
        if (left < page_columns_ && left != right) {
            columns[column_count++] = left;
        }
    }
    u32 rows[2];
    u32 row_count = 0u;
    const u32 bottom = std::min(z / page_quads_, page_rows_ - 1u);
    rows[row_count++] = bottom;
    if (z > 0u && z % page_quads_ == 0u) {
        const u32 top = z / page_quads_ - 1u;
        if (top < page_rows_ && top != bottom) {
            rows[row_count++] = top;
        }
    }
    for (u32 row = 0; row < row_count; ++row) {
        for (u32 col = 0; col < column_count; ++col) {
            const u32 px = columns[col];
            const u32 pz = rows[row];
            HeightPage page;
            if (!decode_stored(PageKey{0, static_cast<i32>(px), static_cast<i32>(pz)}, page)) {
                continue;
            }
            const u32 local_x = x - px * page_quads_;
            const u32 local_z = z - pz * page_quads_;
            page.samples[static_cast<usize>(local_z) * kHeightPageSamplesPerSide + local_x] = value;
            update_page_extents(page);
            store_page(std::move(page)); // package-dirtying analogue: every copy is dirty
            ++edge_copies_written_;
        }
    }
}

void PagedHeightfield::finish_sample_edit() {
    if (batch_depth_ > 0u) {
        levels_dirty_ = true;
        return;
    }
    rebuild_levels();
    rebuild_extents();
    resident_.clear();
    lru_.clear();
    resident_bytes_ = 0;
    (void)ensure_resident(root_page());
    prime_residency();
}

bool PagedHeightfield::canonical_shared_value(u32 x, u32 z, f32& value, PageKey& source) const {
    if (!valid() || page_quads_ == 0u || page_columns_ == 0u || page_rows_ == 0u) {
        return false;
    }
    const u32 canonical_px = std::min(x / page_quads_, page_columns_ - 1u);
    const u32 canonical_pz = std::min(z / page_quads_, page_rows_ - 1u);
    const PageKey canonical{0, static_cast<i32>(canonical_px), static_cast<i32>(canonical_pz)};
    const auto take = [&](const HeightPage& page, u32 px, u32 pz) {
        const f32 sample_value =
            page.at(x - px * page_quads_, z - pz * page_quads_); // at() clamps the terminal edge
        if (!std::isfinite(sample_value)) {
            return false;
        }
        value = sample_value;
        source = PageKey{0, static_cast<i32>(px), static_cast<i32>(pz)};
        return true;
    };
    if (const HeightPage* page = resident_page(canonical);
        page != nullptr && take(*page, canonical_px, canonical_pz)) {
        return true;
    }
    // Canonical copy is absent or evicted: read a resident neighbour duplicate instead.
    ++canonical_fallbacks_;
    const bool shared_x = x > 0u && x % page_quads_ == 0u;
    const bool shared_z = z > 0u && z % page_quads_ == 0u;
    const u32 alt_x = shared_x && canonical_px > 0u ? canonical_px - 1u : canonical_px;
    const u32 alt_z = shared_z && canonical_pz > 0u ? canonical_pz - 1u : canonical_pz;
    // Deterministic neighbour order: lower-right, upper-right, lower-left, upper-left.
    const u32 candidates[4][2] = {{alt_x, canonical_pz}, {canonical_px, alt_z},
                                  {alt_x, alt_z},       {canonical_px, canonical_pz}};
    for (const auto& candidate : candidates) {
        const u32 px = candidate[0];
        const u32 pz = candidate[1];
        if (px == canonical_px && pz == canonical_pz) {
            continue;
        }
        if (const HeightPage* page = resident_page(PageKey{0, static_cast<i32>(px),
                                                            static_cast<i32>(pz)})) {
            if (take(*page, px, pz)) {
                return true;
            }
        }
    }

    // answer stays finite without synchronous provider IO. This never installs a page or
    // inserts a dirty key, and leaves provider-backed sampling on its existing path.
    for (const auto& candidate : candidates) {
        const PageKey key{0, static_cast<i32>(candidate[0]), static_cast<i32>(candidate[1])};
        const auto stored = store_.find(key);
        if (stored == store_.end()) {
            continue;
        }
        const std::optional<HeightPage> decoded = HeightPage::decode(stored->second);
        if (decoded.has_value() && take(*decoded, candidate[0], candidate[1])) {
            return true;
        }
    }
    return false;
}

bool PagedHeightfield::canonical_cached_value(const std::map<PageKey, HeightPage>& cache, u32 level,
                                               u32 x, u32 z, f32& value) const {
    if (level >= level_count_ || level_pages_x(level) == 0u || level_pages_z(level) == 0u) {
        return false;
    }
    const u32 px = std::min(x / page_quads_, level_pages_x(level) - 1u);
    const u32 pz = std::min(z / page_quads_, level_pages_z(level) - 1u);
    const PageKey canonical{level, static_cast<i32>(px), static_cast<i32>(pz)};
    const auto take = [&](const HeightPage& page, u32 source_x, u32 source_z) {
        const f32 sample_value =
            page.at(x - source_x * page_quads_, z - source_z * page_quads_);
        if (!std::isfinite(sample_value)) {
            return false;
        }
        value = sample_value;
        return true;
    };
    const auto found = cache.find(canonical);
    if (found != cache.end() && take(found->second, px, pz)) {
        return true;
    }
    const bool shared_x = x > 0u && x % page_quads_ == 0u;
    const bool shared_z = z > 0u && z % page_quads_ == 0u;
    if (!shared_x && !shared_z) {
        return false;
    }
    ++canonical_fallbacks_;
    const u32 alt_x = shared_x && px > 0u ? px - 1u : px;
    const u32 alt_z = shared_z && pz > 0u ? pz - 1u : pz;
    const u32 candidates[4][2] = {{alt_x, pz}, {px, alt_z}, {alt_x, alt_z}, {px, pz}};
    for (const auto& candidate : candidates) {
        const u32 source_x = candidate[0];
        const u32 source_z = candidate[1];
        if (source_x == px && source_z == pz) {
            continue;
        }
        const auto other = cache.find(PageKey{level, static_cast<i32>(source_x),
                                              static_cast<i32>(source_z)});
        if (other != cache.end() && take(other->second, source_x, source_z)) {
            return true;
        }
    }
    return false;
}

f32 PagedHeightfield::at_sample(u32 x, u32 z) const {
    if (!valid()) {
        return 0.0f;
    }
    x = std::min(x, width_ - 1u);
    z = std::min(z, height_ - 1u);
    if (edge_copy_guard_ && is_shared_grid_vertex(x, z)) {
        f32 value = 0.0f;
        PageKey source{};
        if (canonical_shared_value(x, z, value, source)) {
            return value - origin_.y;
        }
    }
    return sample(static_cast<f32>(x), static_cast<f32>(z));
}

void PagedHeightfield::set_sample(u32 x, u32 z, f32 value) {
    if (!valid() || x >= width_ || z >= height_ || !std::isfinite(value)) {
        return;
    }
    if (edge_copy_guard_) {
        write_edge_copies(x, z, value);
    } else {
        write_single_page_sample(x, z, value);
    }
    finish_sample_edit();
}

void PagedHeightfield::set_component_sample(u32 x, u32 z, f32 value) {
    if (!valid() || x >= width_ || z >= height_ || !std::isfinite(value)) {
        return;
    }
    // Escape hatch: one page copy only, no fan-out, in either guard state.
    write_single_page_sample(x, z, value);
    ++single_page_writes_;
    finish_sample_edit();
}

bool PagedHeightfield::end_batch_edit() {
    // An end without a matching begin is refused: rebuilding on a clean field would
    // report work that never happened, and a caller that lost track of its begins
    // should hear about it rather than get a silent full rebuild.
    if (batch_depth_ == 0u) {
        return false;
    }
    --batch_depth_;
    // Only the OUTERMOST end rebuilds, so a nested batch's end cannot flush the
    // enclosing batch's pending hierarchy rebuild while it is still writing.
    if (batch_depth_ > 0u) {
        return false;
    }
    if (!levels_dirty_) {
        return true;
    }
    levels_dirty_ = false;
    rebuild_levels();
    rebuild_extents();
    resident_.clear();
    lru_.clear();
    resident_bytes_ = 0;
    (void)ensure_resident(root_page());
    prime_residency();
    return true;
}

f32 PagedHeightfield::sample(f32 grid_x, f32 grid_z) const {
    if (!valid() || !std::isfinite(grid_x) || !std::isfinite(grid_z)) {
        return 0.0f;
    }
    const f32 x = clamp(grid_x, 0.0f, static_cast<f32>(width_ - 1u));
    const f32 z = clamp(grid_z, 0.0f, static_cast<f32>(height_ - 1u));
    // Same ancestor-walking sampler as the world-space path; no grid->world->grid
    // round trip, so a large origin cannot lose sub-sample precision.
    const PageSample sampled = sample_grid(x, z);
    return sampled.valid ? sampled.height - origin_.y : 0.0f;
}

PageSample PagedHeightfield::sample_page(f32 world_x, f32 world_z) const {
    if (!valid() || !std::isfinite(world_x) || !std::isfinite(world_z)) {
        return {};
    }
    const f32 grid_x = clamp((world_x - origin_.x) / spacing_, 0.0f, static_cast<f32>(width_ - 1u));
    const f32 grid_z = clamp((world_z - origin_.z) / spacing_, 0.0f, static_cast<f32>(height_ - 1u));
    return sample_grid(grid_x, grid_z);
}

PageSample PagedHeightfield::sample_grid(f32 grid_x, f32 grid_z) const {
    PageSample result;
    if (!valid() || !std::isfinite(grid_x) || !std::isfinite(grid_z)) {
        return result;
    }
    if (edge_copy_guard_) {
        // An exact integer sample on a page seam has one logical value. Under the gate it
        // comes from the canonical lower-right copy (or a resident neighbour duplicate),
        // even when the page the normal walk would pick has been evicted. Fractional
        // coordinates keep the existing bilinear path untouched.
        const f32 sample_x = std::floor(grid_x);
        const f32 sample_z = std::floor(grid_z);
        if (std::fabs(grid_x - sample_x) <= 1.0e-6f && std::fabs(grid_z - sample_z) <= 1.0e-6f) {
            const u32 x = static_cast<u32>(
                std::clamp(sample_x, 0.0f, static_cast<f32>(width_ - 1u)));
            const u32 z = static_cast<u32>(
                std::clamp(sample_z, 0.0f, static_cast<f32>(height_ - 1u)));
            if (is_shared_grid_vertex(x, z)) {
                f32 value = 0.0f;
                PageKey source{};
                if (canonical_shared_value(x, z, value, source)) {
                    result.height = value;
                    result.page = source;
                    result.valid = true;
                    result.coarse = false;
                    return result;
                }
            }
        }
    }
    for (u32 level = 0; level < level_count_; ++level) {
        const u32 cells = page_quads_ << level;
        // The sample at grid coordinate width-1 belongs to the last page as its final
        // local sample. Clamping (rather than rejecting) keeps that edge from becoming
        // a 0 m hole in rendering, collision and navigation.
        const i32 pages_x = static_cast<i32>(level_pages_x(level));
        const i32 pages_z = static_cast<i32>(level_pages_z(level));
        const i32 px =
            std::clamp(static_cast<i32>(std::floor(grid_x / static_cast<f32>(cells))), 0, pages_x - 1);
        const i32 pz =
            std::clamp(static_cast<i32>(std::floor(grid_z / static_cast<f32>(cells))), 0, pages_z - 1);
        const PageKey key{level, px, pz};
        const auto found = resident_.find(key);
        if (found == resident_.end()) {
            continue;
        }
        const HeightPage& page = found->second.page;
        const f32 step = static_cast<f32>(1u << level);
        const f32 local_x = (grid_x - static_cast<f32>(px * cells)) / step;
        const f32 local_z = (grid_z - static_cast<f32>(pz * cells)) / step;
        const u32 x0 = std::min(static_cast<u32>(std::max(local_x, 0.0f)), page_quads_);
        const u32 z0 = std::min(static_cast<u32>(std::max(local_z, 0.0f)), page_quads_);
        const u32 x1 = std::min(x0 + 1u, page_quads_);
        const u32 z1 = std::min(z0 + 1u, page_quads_);
        const f32 tx = clamp(local_x - static_cast<f32>(x0), 0.0f, 1.0f);
        const f32 tz = clamp(local_z - static_cast<f32>(z0), 0.0f, 1.0f);
        const f32 top = lerp(page.at(x0, z0), page.at(x1, z0), tx);
        const f32 bottom = lerp(page.at(x0, z1), page.at(x1, z1), tx);
        result.height = origin_.y + lerp(top, bottom, tz);
        result.page = key;
        result.valid = true;
        result.coarse = level > 0;
        return result;
    }
    return result;
}

TerrainSample PagedHeightfield::sample_terrain(f32 world_x, f32 world_z) const {
    TerrainSample result;
    const PageSample center = sample_page(world_x, world_z);
    if (!center.valid) {
        return result;
    }
    const f32 eps = std::max(spacing_ * 0.5f, 0.01f);
    // A neighbour sample can be invalid when its page (and every ancestor) is not resident.
    // Reading its default height would fabricate a cliff; fall back to the centre height.
    const auto neighbour_height = [&](f32 x, f32 z) {
        const PageSample sample = sample_page(x, z);
        return sample.valid ? sample.height : center.height;
    };
    const f32 left = neighbour_height(world_x - eps, world_z);
    const f32 right = neighbour_height(world_x + eps, world_z);
    const f32 down = neighbour_height(world_x, world_z - eps);
    const f32 up = neighbour_height(world_x, world_z + eps);
    const f32 dx = (right - left) / (2.0f * eps);
    const f32 dz = (up - down) / (2.0f * eps);
    result.height = center.height;
    result.normal = normalize(Vec3{-dx, 1.0f, -dz});
    result.page = center.page;
    result.valid = true;
    result.coarse = center.coarse;
    return result;
}

Vec3 PagedHeightfield::normal_at_sample(f32 grid_x, f32 grid_z) const {
    if (!valid() || !std::isfinite(grid_x) || !std::isfinite(grid_z)) {
        return Vec3::unit_y();
    }
    const f32 left = sample(grid_x - 1.0f, grid_z);
    const f32 right = sample(grid_x + 1.0f, grid_z);
    const f32 down = sample(grid_x, grid_z - 1.0f);
    const f32 up = sample(grid_x, grid_z + 1.0f);
    const f32 dx = (right - left) / (2.0f * spacing_);
    const f32 dz = (up - down) / (2.0f * spacing_);
    return normalize(Vec3{-dx, 1.0f, -dz});
}

void PagedHeightfield::refresh_extents() {
    rebuild_extents();
}

void PagedHeightfield::prime_residency() {
    for (u32 level = 0; level < level_count_; ++level) {
        const u32 pages_x = level_pages_x(level);
        const u32 pages_z = level_pages_z(level);
        for (u32 pz = 0; pz < pages_z; ++pz) {
            for (u32 px = 0; px < pages_x; ++px) {
                if (resident_bytes_ >= budget_bytes_) {
                    return;
                }
                if (!ensure_resident(PageKey{level, static_cast<i32>(px), static_cast<i32>(pz)}) &&
                    resident_bytes_ >= budget_bytes_) {
                    return;
                }
            }
        }
    }
}

PageKey PagedHeightfield::root_page() const noexcept {
    return PageKey{root_level(), 0, 0};
}

PageKey PagedHeightfield::page_key_for_base(u32 base_x, u32 base_z, u32 level) const {
    level = std::min(level, root_level());
    const u32 cells = page_span_at(level);
    if (cells == 0u) {
        return PageKey{};
    }
    return PageKey{level, static_cast<i32>(base_x / cells), static_cast<i32>(base_z / cells)};
}

PageKey PagedHeightfield::page_key_for_world(f32 world_x, f32 world_z, u32 level) const {
    level = std::min(level, root_level());
    if (!std::isfinite(world_x) || !std::isfinite(world_z)) {
        // Non-finite coordinates have no page; fall back to the first page of
        // this level instead of casting NaN/Inf to an integer (undefined).
        return PageKey{level, 0, 0};
    }
    const f32 grid_x = (world_x - origin_.x) / spacing_;
    const f32 grid_z = (world_z - origin_.z) / spacing_;
    const u32 cells = page_span_at(level);
    if (cells == 0u) {
        return PageKey{};
    }
    return PageKey{level, static_cast<i32>(std::floor(grid_x / static_cast<f32>(cells))),
                   static_cast<i32>(std::floor(grid_z / static_cast<f32>(cells)))};
}

bool PagedHeightfield::is_resident(const PageKey& key) const {
    return resident_.find(key) != resident_.end();
}

const HeightPage* PagedHeightfield::resident_page(const PageKey& key) const {
    const auto found = resident_.find(key);
    return found == resident_.end() ? nullptr : &found->second.page;
}

bool PagedHeightfield::copy_resident_page(const PageKey& key, HeightPage& out) const {
    const HeightPage* page = resident_page(key);
    if (page == nullptr) {
        return false;
    }
    out = *page;
    return true;
}

std::optional<PageInfo> PagedHeightfield::page_info(const PageKey& key) const {
    if (const auto cached = info_cache_.find(key); cached != info_cache_.end()) {
        return cached->second;
    }
    HeightPage page;
    if (!decode_stored(key, page)) {
        return std::nullopt;
    }
    PageInfo info;
    info.key = key;
    info.origin_x = page.origin_x;
    info.origin_z = page.origin_z;
    info.size_meters = page.size_meters;
    info.spacing = page.spacing;
    info.min_height = page.min_height;
    info.max_height = page.max_height;
    info.content_hash = page.content_hash;
    info_cache_[key] = info;
    return info;
}

std::optional<PageInfo> PagedHeightfield::lod_page_info(const PageKey& key) const {
    if (!page_key_in_range(key)) {
        return std::nullopt;
    }
    if (const auto cached = info_cache_.find(key); cached != info_cache_.end()) {
        return cached->second;
    }

    // Synthesise bounds from the key so selection never blocks on a provider read. The height
    // range comes from the nearest resident ancestor, which is the same page a missing sample
    // would fall back to.
    const u32 cells = page_span_at(key.level);
    if (cells == 0u) {
        return std::nullopt;
    }
    f32 low = min_height_;
    f32 high = max_height_;
    for (u32 level = key.level + 1u; level < level_count_; ++level) {
        const u32 shift = level - key.level;
        const PageKey ancestor{level, key.x >> shift, key.z >> shift};
        if (const HeightPage* page = resident_page(ancestor); page != nullptr) {
            low = page->min_height;
            high = page->max_height;
            break;
        }
    }

    PageInfo info;
    info.key = key;
    info.origin_x = origin_.x + static_cast<f32>(key.x * static_cast<i32>(cells)) * spacing_;
    info.origin_z = origin_.z + static_cast<f32>(key.z * static_cast<i32>(cells)) * spacing_;
    info.size_meters = static_cast<f32>(cells) * spacing_;
    info.spacing = spacing_ * static_cast<f32>(1u << key.level);
    info.min_height = low;
    info.max_height = high;
    info.content_hash = 0;
    return info;
}

bool PagedHeightfield::attach_page_provider(std::shared_ptr<PageProvider> provider, bool authoritative) {
    if (width_ < 2 || height_ < 2 || provider == nullptr) {
        return false;
    }
    if (!authoritative) {
        provider_ = std::move(provider);
        return valid();
    }

    // Validate the new root before destroying the current provider or its residency. A corrupt
    // root file must leave the field exactly as it was, not swap in a broken source with all
    // resident pages already dropped.
    HeightPage root;
    bool root_loaded = false;
    {
        std::vector<u8> bytes;
        if (provider->read_page(root_page(), bytes)) {
            const std::optional<HeightPage> decoded = HeightPage::decode(bytes);
            if (!decoded.has_value() || decoded->key != root_page() || !page_key_in_range(decoded->key)) {
                return false;
            }
            root = *decoded;
            root_loaded = true;
        }
    }

    provider_ = std::move(provider);
    store_.clear();
    info_cache_.clear();
    dirty_pages_.clear();
    write_cursor_.reset();
    write_all_done_ = false;
    resident_.clear();
    lru_.clear();
    resident_bytes_ = 0;
    access_clock_ = 0;

    if (!root_loaded) {
        // No page file for the root: keep the field valid with a deterministic zero-height
        // fallback so a misconfigured provider degrades to flat terrain instead of holes.
        root = make_zero_page(root_page());
        store_page(std::move(root));
        dirty_pages_.clear();
        if (!decode_stored(root_page(), root)) {
            return false;
        }
    }
    // A synthesized zero root must not shrink the field's known extents; a real root carries the
    // true propagated minima/maxima (build_mips never derives them from averaged samples).
    if (root_loaded) {
        min_height_ = root.min_height;
        max_height_ = root.max_height;
    }
    if (!install_page(std::move(root), true)) {
        return false;
    }
    return valid() && is_resident(root_page());
}

void PagedHeightfield::detach_page_provider() {
    provider_.reset();
    if (store_.empty()) {
        resident_.clear();
        lru_.clear();
        resident_bytes_ = 0;
    }
}

bool PagedHeightfield::install_page(HeightPage page, bool make_resident) {
    if (!page_key_in_range(page.key)) {
        return false;
    }
    if (page.compute_content_hash() != page.content_hash) {
        return false;
    }
    cache_page_info(page);
    if (!make_resident) {
        return true;
    }

    const auto existing = resident_.find(page.key);
    if (existing != resident_.end()) {
        existing->second.page = std::move(page);
        touch(existing->first);
        return true;
    }

    const usize bytes = kHeightPageEncodedBytes;
    evict_until_fits(bytes, page.key);
    if (resident_bytes_ + bytes > budget_bytes_ && page.key != root_page()) {
        return false;
    }
    ResidentPage entry;
    entry.page = std::move(page);
    entry.last_used = ++access_clock_;
    lru_.push_back(entry.page.key);
    entry.lru = std::prev(lru_.end());
    resident_[entry.page.key] = std::move(entry);
    resident_bytes_ += bytes;
    return true;
}

std::vector<PageKey> PagedHeightfield::dirty_pages() const {
    return std::vector<PageKey>(dirty_pages_.begin(), dirty_pages_.end());
}

u32 PagedHeightfield::write_dirty_pages(PageProvider& provider, u32 budget) {
    u32 written = 0;
    for (auto it = dirty_pages_.begin(); it != dirty_pages_.end() && written < budget;) {
        const auto found = store_.find(*it);
        if (found == store_.end()) {
            it = dirty_pages_.erase(it);
            continue;
        }
        if (!provider.write_page(*it, found->second)) {
            ++it;
            continue;
        }
        it = dirty_pages_.erase(it);
        ++written;
    }
    return written;
}

u32 PagedHeightfield::write_all_pages(PageProvider& provider, u32 budget, bool* failed) {
    if (budget == 0 || write_all_done_) {
        return 0;
    }
    if (failed != nullptr) {
        *failed = false;
    }
    auto it = write_cursor_.has_value() ? store_.upper_bound(*write_cursor_) : store_.begin();
    u32 written = 0;
    while (it != store_.end() && written < budget) {
        if (!provider.write_page(it->first, it->second)) {
            if (failed != nullptr) {
                *failed = true;
            }
            break;
        }
        write_cursor_ = it->first;
        ++written;
        ++it;
    }
    if (it == store_.end()) {
        write_cursor_.reset();
        write_all_done_ = true;
    }
    return written;
}

std::vector<u8> PagedHeightfield::encode_page(const PageKey& key) const {
    const auto found = store_.find(key);
    if (found != store_.end()) {
        return found->second;
    }
    if (provider_ == nullptr) {
        return {};
    }
    std::vector<u8> bytes;
    if (!provider_->read_page(key, bytes)) {
        return {};
    }
    return bytes;
}

bool PagedHeightfield::decode_page(std::span<const u8> bytes, HeightPage& out) const {
    const std::optional<HeightPage> page = HeightPage::decode(bytes);
    if (!page.has_value()) {
        return false;
    }
    out = *page;
    return true;
}

void PagedHeightfield::touch(const PageKey& key) {
    const auto found = resident_.find(key);
    if (found == resident_.end()) {
        return;
    }
    found->second.last_used = ++access_clock_;
    lru_.erase(found->second.lru);
    lru_.push_back(key);
    found->second.lru = std::prev(lru_.end());
}

void PagedHeightfield::evict_until_fits(usize bytes, const PageKey& incoming) {
    while (!lru_.empty() && resident_bytes_ + bytes > budget_bytes_) {
        const PageKey victim = lru_.front();
        if (pin_root_ && victim == root_page()) {
            // Move the root to the back so it is not reconsidered, then stop if it is the only
            // entry. A root page must stay resident for fallback.
            touch(victim);
            if (lru_.front() == victim) {
                break;
            }
            continue;
        }
        if (victim == incoming) {
            break;
        }
        (void)evict_page(victim);
    }
}

bool PagedHeightfield::ensure_resident(const PageKey& key) {
    const auto found = resident_.find(key);
    if (found != resident_.end()) {
        touch(key);
        return true;
    }
    HeightPage page;
    if (!decode_stored(key, page)) {
        return false;
    }
    cache_page_info(page);
    const usize bytes = kHeightPageEncodedBytes;
    evict_until_fits(bytes, key);
    if (resident_bytes_ + bytes > budget_bytes_ && key != root_page()) {
        return false;
    }
    ResidentPage entry;
    entry.page = std::move(page);
    entry.last_used = ++access_clock_;
    lru_.push_back(key);
    entry.lru = std::prev(lru_.end());
    resident_[key] = std::move(entry);
    resident_bytes_ += bytes;
    return true;
}

bool PagedHeightfield::evict_page(const PageKey& key) {
    if (pin_root_ && key == root_page()) {
        return false;
    }
    const auto found = resident_.find(key);
    if (found == resident_.end()) {
        return false;
    }
    lru_.erase(found->second.lru);
    resident_.erase(found);
    resident_bytes_ =
        resident_bytes_ > kHeightPageEncodedBytes ? resident_bytes_ - kHeightPageEncodedBytes : 0;
    ++evictions_;
    return true;
}

void PagedHeightfield::set_page_budget(usize bytes) {
    budget_bytes_ = bytes;
    while (resident_bytes_ > budget_bytes_ && !lru_.empty()) {
        const PageKey victim = lru_.front();
        if (pin_root_ && victim == root_page()) {
            touch(victim);
            if (lru_.front() == victim) {
                break;
            }
            continue;
        }
        (void)evict_page(victim);
    }
}

u32 PagedHeightfield::prefetch(std::span<const PageKey> keys, u32 budget) {
    u32 loaded = 0;
    for (const PageKey& key : keys) {
        if (loaded >= budget) {
            break;
        }
        if (is_resident(key)) {
            touch(key);
            continue;
        }
        if (ensure_resident(key)) {
            ++loaded;
        }
    }
    return loaded;
}

std::vector<f32> PagedHeightfield::dense_samples() const {
    std::vector<f32> samples(static_cast<usize>(width_) * height_, 0.0f);
    if (!valid()) {
        return samples;
    }
    for (u32 pz = 0; pz < page_rows_; ++pz) {
        for (u32 px = 0; px < page_columns_; ++px) {
            HeightPage page;
            if (!decode_stored(PageKey{0, static_cast<i32>(px), static_cast<i32>(pz)}, page)) {
                continue;
            }
            for (u32 j = 0; j < kHeightPageSamplesPerSide; ++j) {
                const u32 z = pz * page_quads_ + j;
                if (z >= height_) {
                    break;
                }
                for (u32 i = 0; i < kHeightPageSamplesPerSide; ++i) {
                    const u32 x = px * page_quads_ + i;
                    if (x >= width_) {
                        break;
                    }
                    samples[static_cast<usize>(z) * width_ + x] = page.at(i, j);
                }
            }
        }
    }
    return samples;
}

std::vector<u8> PagedHeightfield::serialize() const {
    std::vector<u8> bytes;
    Writer writer{bytes};
    writer.put_u32(kSerializedHeightfieldMagic);
    writer.put_u16(kSerializedHeightfieldVersion);
    writer.put_u16(0);
    writer.put_u32(width_);
    writer.put_u32(height_);
    writer.put_f32(spacing_);
    writer.put_f32(height_scale_);
    writer.put_f32(origin_.x);
    writer.put_f32(origin_.y);
    writer.put_f32(origin_.z);
    writer.put_u32(page_quads_);
    writer.put_u32(static_cast<u32>(store_.size()));
    for (const auto& [key, payload] : store_) {
        writer.put_u32(key.level);
        writer.put_i32(key.x);
        writer.put_i32(key.z);
        writer.put_u32(static_cast<u32>(payload.size()));
        bytes.insert(bytes.end(), payload.begin(), payload.end());
    }
    return bytes;
}

bool PagedHeightfield::deserialize(std::span<const u8> bytes) {
    // Deserialization restores page contents, not the streaming policy. Keep the
    // caller's residency budget so an undo does not silently change streaming.
    const usize previous_budget = budget_bytes_;
    Reader reader{bytes};
    if (reader.u32_value() != kSerializedHeightfieldMagic ||
        reader.u16_value() != kSerializedHeightfieldVersion) {
        return false;
    }
    reader.u16_value();
    HeightfieldCreateInfo info;
    info.width = reader.u32_value();
    info.height = reader.u32_value();
    info.spacing = reader.f32_value();
    info.height_scale = reader.f32_value();
    info.origin.x = reader.f32_value();
    info.origin.y = reader.f32_value();
    info.origin.z = reader.f32_value();
    info.page_quads = reader.u32_value();
    const u32 page_count = reader.u32_value();
    if (!reader.ok || info.width < 2 || info.height < 2 || !std::isfinite(info.spacing) ||
        !(info.spacing > 0.0f) || !std::isfinite(info.height_scale) || !std::isfinite(info.origin.x) ||
        !std::isfinite(info.origin.y) || !std::isfinite(info.origin.z) ||
        info.page_quads != kHeightPageQuads || page_count == 0) {
        return false;
    }

    // Validate the hierarchy size before create() so a header claiming a huge
    // width/height with one page cannot allocate a continent-sized store.
    const u32 page_columns = (info.width - 1u + info.page_quads - 1u) / info.page_quads;
    const u32 page_rows = (info.height - 1u + info.page_quads - 1u) / info.page_quads;
    if (page_columns == 0u || page_rows == 0u || page_columns > kMaxHeightfieldBasePages ||
        page_rows > kMaxHeightfieldBasePages ||
        static_cast<u64>(page_columns) * page_rows > kMaxHeightfieldBasePages) {
        return false;
    }
    const u32 max_side = std::max(page_columns, page_rows);
    u32 levels = 1;
    for (u32 span = 1; span < max_side; span <<= 1u) {
        ++levels;
    }
    const auto level_pages = [](u32 base, u32 level) { return (base + (1u << level) - 1u) >> level; };
    u64 expected_pages = 0;
    for (u32 level = 0; level < levels; ++level) {
        expected_pages += static_cast<u64>(level_pages(page_columns, level)) *
                          static_cast<u64>(level_pages(page_rows, level));
    }
    if (expected_pages != page_count) {
        return false;
    }

    // Decode everything before touching the live field, so a bad page at the end
    // does not leave a half-restored terrain.
    std::map<PageKey, std::vector<u8>> decoded;
    for (u32 index = 0; index < page_count; ++index) {
        const u32 level = reader.u32_value();
        const i32 x = reader.i32_value();
        const i32 z = reader.i32_value();
        const u32 size = reader.u32_value();
        if (!reader.ok || size != kHeightPageEncodedBytes || reader.remaining() < size) {
            return false;
        }
        const PageKey key{level, x, z};
        if (key.level >= levels || key.x < 0 || key.z < 0 ||
            static_cast<u32>(key.x) >= level_pages(page_columns, key.level) ||
            static_cast<u32>(key.z) >= level_pages(page_rows, key.level)) {
            return false;
        }
        const std::span<const u8> payload = bytes.subspan(reader.cursor, size);
        const std::optional<HeightPage> page = HeightPage::decode(payload);
        if (!page.has_value() || page->key != key) {
            return false;
        }
        if (!decoded.emplace(key, std::vector<u8>(payload.begin(), payload.end())).second) {
            return false;
        }
        reader.cursor += size;
    }
    if (!reader.ok || reader.remaining() != 0) {
        return false;
    }

    if (!create(info)) {
        return false;
    }
    budget_bytes_ = previous_budget;
    store_ = std::move(decoded);
    invalidate_page_info();
    rebuild_extents();
    resident_.clear();
    lru_.clear();
    resident_bytes_ = 0;
    (void)ensure_resident(root_page());
    prime_residency();
    clear_dirty_pages();
    write_cursor_.reset();
    return valid();
}

std::optional<TerrainRayHit> raycast_heightfield(const PagedHeightfield& field, Vec3 origin, Vec3 direction,
                                                 f32 max_distance) {
    if (!field.valid() || !std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z) ||
        !std::isfinite(direction.x) || !std::isfinite(direction.y) || !std::isfinite(direction.z) ||
        !std::isfinite(max_distance) || !(max_distance > 0.0f)) {
        return std::nullopt;
    }
    const Vec3 dir = normalize(direction);
    if (length_squared(dir) <= 0.0f || !std::isfinite(dir.x) || !std::isfinite(dir.y) ||
        !std::isfinite(dir.z)) {
        return std::nullopt;
    }
    const Vec3 low = field.world_bounds_min();
    const Vec3 high = field.world_bounds_max();
    const f32 origin_values[3] = {origin.x, origin.y, origin.z};
    const f32 low_values[3] = {low.x, low.y, low.z};
    const f32 high_values[3] = {high.x, high.y, high.z};
    const f32 dir_values[3] = {dir.x, dir.y, dir.z};
    f32 near_t = 0.0f;
    f32 far_t = max_distance;
    for (u32 axis = 0; axis < 3; ++axis) {
        if (std::fabs(dir_values[axis]) < 1.0e-8f) {
            if (origin_values[axis] < low_values[axis] || origin_values[axis] > high_values[axis]) {
                return std::nullopt;
            }
            continue;
        }
        const f32 inverse = 1.0f / dir_values[axis];
        f32 axis_near = (low_values[axis] - origin_values[axis]) * inverse;
        f32 axis_far = (high_values[axis] - origin_values[axis]) * inverse;
        if (axis_near > axis_far) {
            std::swap(axis_near, axis_far);
        }
        near_t = std::max(near_t, axis_near);
        far_t = std::min(far_t, axis_far);
        if (near_t > far_t) {
            return std::nullopt;
        }
    }
    if (far_t < 0.0f) {
        return std::nullopt;
    }
    near_t = std::max(near_t, 0.0f);

    const auto diff_at = [&](f32 t) {
        const Vec3 point = origin + dir * t;
        return point.y - field.sample_height(point.x, point.z);
    };
    if (diff_at(near_t) <= 0.0f) {
        const Vec3 point = origin + dir * near_t;
        const TerrainSample sample = field.sample_terrain(point.x, point.z);
        TerrainRayHit hit;
        hit.position = Vec3{point.x, sample.height, point.z};
        hit.normal = sample.normal;
        hit.distance = near_t;
        hit.coarse = sample.coarse;
        hit.u = (point.x - field.origin().x) / field.spacing();
        hit.v = (point.z - field.origin().z) / field.spacing();
        return hit;
    }

    const f32 step = std::max(field.spacing() * 2.0f, 0.25f);
    f32 previous = near_t;
    for (u32 guard = 0; guard < 2000000u; ++guard) {
        const f32 current = std::min(previous + step, far_t);
        if (diff_at(current) <= 0.0f) {
            f32 low_t = previous;
            f32 high_t = current;
            for (u32 iteration = 0; iteration < 32u; ++iteration) {
                const f32 middle = (low_t + high_t) * 0.5f;
                if (diff_at(middle) <= 0.0f) {
                    high_t = middle;
                } else {
                    low_t = middle;
                }
            }
            const Vec3 point = origin + dir * high_t;
            const TerrainSample sample = field.sample_terrain(point.x, point.z);
            TerrainRayHit hit;
            hit.position = Vec3{point.x, sample.height, point.z};
            hit.normal = sample.normal;
            hit.distance = high_t;
            hit.coarse = sample.coarse;
            hit.u = (point.x - field.origin().x) / field.spacing();
            hit.v = (point.z - field.origin().z) / field.spacing();
            return hit;
        }
        if (current >= far_t) {
            break;
        }
        previous = current;
    }
    return std::nullopt;
}

} // namespace whale::terrain
