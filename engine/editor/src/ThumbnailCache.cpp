#include "whale/editor/ThumbnailCache.h"
#include "whale/core/FormatMagic.h"
#include "whale/core/Log.h"

#include "whale/core/AtomicFile.h"
#include "whale/editor/UndoStack.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <optional>
#include <system_error>
#include <utility>

namespace whale::editor {
namespace {

constexpr std::array<char, 8> kThumbnailMagic = format::magic_chars<8>(format::kThumbnail);
constexpr u32 kThumbnailVersion = 1;

// Custom-thumbnail sidecar. Its own magic and `.cthumb` extension keep it in a
// dedicated key namespace: it can never be read as a v1 `.thumb` and never shares
// that file. The bytes are magic + version + width + height + straight RGBA8;
// the v1 header and asset meta ABI are not touched.
constexpr std::array<char, 8> kCustomMagic = {'W', 'H', 'L', 'C', 'T', 'H', '1', 0};
constexpr u32 kCustomVersion = 1;
constexpr const char* kCustomExtension = ".cthumb";

struct SwatchBase {
    u8 r = 0;
    u8 g = 0;
    u8 b = 0;
};

SwatchBase base_color(AssetKind kind) {
    switch (kind) {
    case AssetKind::Gltf:
        return {92, 158, 235};
    case AssetKind::Image:
        return {92, 209, 143};
    case AssetKind::Scene:
        return {235, 189, 77};
    case AssetKind::Prefab:
        return {219, 140, 82};
    case AssetKind::Material:
        return {209, 107, 184};
    case AssetKind::Text:
        return {158, 166, 184};
    case AssetKind::Unknown:
        return {115, 120, 133};
    }
    return {115, 120, 133};
}

bool read_u32(std::istream& stream, u32& value) {
    std::array<u8, 4> bytes{};
    stream.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
    if (!stream) {
        return false;
    }
    value = static_cast<u32>(bytes[0]) | (static_cast<u32>(bytes[1]) << 8) |
            (static_cast<u32>(bytes[2]) << 16) | (static_cast<u32>(bytes[3]) << 24);
    return true;
}

void set_error(std::string* error, const char* message) {
    if (error != nullptr) {
        error->assign(message);
    }
}

u8 round_byte(f64 value) {
    return static_cast<u8>(std::clamp<f64>(static_cast<f64>(std::llround(value)), 0.0, 255.0));
}

// Writes the native custom-thumbnail record atomically. Shared by the cache
// sidecar and by export(), so an exported file is a self-contained uncompressed
// RGBA8 record this cache can read back with no PNG/JPEG decode on the UI thread.
// editor core deliberately has no image-codec dependency, hence the native format.
bool write_custom_record_file(const std::filesystem::path& path, const ThumbnailImage& image,
                              std::string* error) {
    if (!image.valid()) {
        set_error(error, "rejected: invalid custom thumbnail image");
        return false;
    }
    return core::write_file_atomic(
        path,
        [&](std::ofstream& file) {
            file.write(kCustomMagic.data(), static_cast<std::streamsize>(kCustomMagic.size()));
            for (const u32 value : {kCustomVersion, image.width, image.height}) {
                const std::array<u8, 4> encoded = {
                    static_cast<u8>(value),
                    static_cast<u8>(value >> 8u),
                    static_cast<u8>(value >> 16u),
                    static_cast<u8>(value >> 24u),
                };
                file.write(reinterpret_cast<const char*>(encoded.data()), 4);
            }
            file.write(reinterpret_cast<const char*>(image.rgba.data()),
                       static_cast<std::streamsize>(image.rgba.size()));
            return static_cast<bool>(file);
        },
        error, /*durable=*/true);
}

} // namespace

ThumbnailCache::ThumbnailCache(std::filesystem::path root) : root_(std::move(root)) {}

void ThumbnailCache::set_root(std::filesystem::path root) {
    root_ = std::move(root);
    clear_memory();
}

void ThumbnailCache::set_limits(const ThumbnailCacheLimits& limits) {
    limits_ = limits;
    (void)prune_memory();
}

std::string ThumbnailCache::key_token(const ThumbnailKey& key) const {
    return asset::to_hex(key.id.hi) + asset::to_hex(key.id.lo) + "-" + key.content_hash.hex() + "-" +
           std::to_string(key.source_size);
}

std::filesystem::path ThumbnailCache::path_for(const ThumbnailKey& key) const {
    return root_ / (key_token(key) + ".thumb");
}

bool ThumbnailCache::load(const ThumbnailKey& key, ThumbnailImage& image) {
    const std::string token = key_token(key);
    const auto cached = memory_index_.find(token);
    if (cached != memory_index_.end()) {
        memory_.splice(memory_.begin(), memory_, cached->second);
        image = cached->second->image;
        ++hits_;
        return true;
    }

    image = ThumbnailImage{};
    std::ifstream file(path_for(key), std::ios::binary);
    if (!file) {
        ++misses_;
        return false;
    }
    std::array<char, 8> magic{};
    file.read(magic.data(), magic.size());
    if (!file || magic != kThumbnailMagic) {
        ++misses_;
        return false;
    }
    u32 version = 0;
    u32 width = 0;
    u32 height = 0;
    if (!read_u32(file, version) || version != kThumbnailVersion || !read_u32(file, width) ||
        !read_u32(file, height)) {
        ++misses_;
        return false;
    }
    if (width == 0 || height == 0 || width > 4096 || height > 4096) {
        ++misses_;
        return false;
    }
    const usize bytes = static_cast<usize>(width) * height * 4;
    image.rgba.resize(bytes);
    file.read(reinterpret_cast<char*>(image.rgba.data()), static_cast<std::streamsize>(bytes));
    if (!file) {
        image = ThumbnailImage{};
        ++misses_;
        return false;
    }
    image.width = width;
    image.height = height;
    touch_memory(key, image);
    ++hits_;
    return true;
}

bool ThumbnailCache::store(const ThumbnailKey& key, const ThumbnailImage& image) {
    if (!image.valid()) {
        return false;
    }
    const std::filesystem::path path = path_for(key);
    // Stream straight into the temporary: building one vector of magic + header
    // + pixels doubled peak memory for every generated thumbnail. The byte layout
    // is unchanged (8-byte magic, three little-endian u32s, then RGBA).
    // Thumbnails are regenerable: publish atomically but skip the durability
    // flush, so bulk generation is not I/O-bound. A power loss may roll a
    // thumbnail back to the previous cache state, which is just a miss.
    const bool stored = whale::core::write_file_atomic(
        path,
        [&](std::ofstream& file) {
            file.write(kThumbnailMagic.data(),
                       static_cast<std::streamsize>(kThumbnailMagic.size()));
            for (const u32 value : {kThumbnailVersion, image.width, image.height}) {
                const std::array<u8, 4> encoded = {
                    static_cast<u8>(value),
                    static_cast<u8>(value >> 8u),
                    static_cast<u8>(value >> 16u),
                    static_cast<u8>(value >> 24u),
                };
                file.write(reinterpret_cast<const char*>(encoded.data()), 4);
            }
            if (!image.rgba.empty()) {
                file.write(reinterpret_cast<const char*>(image.rgba.data()),
                           static_cast<std::streamsize>(image.rgba.size()));
            }
            return static_cast<bool>(file);
        },
        nullptr, /*durable=*/false);
    if (!stored) {
        return false;
    }
    touch_memory(key, image);
    (void)prune_disk(&key);
    return true;
}

void ThumbnailCache::invalidate(const ThumbnailKey& key) {
    const std::string token = key_token(key);
    const auto cached = memory_index_.find(token);
    if (cached != memory_index_.end()) {
        memory_.erase(cached->second);
        memory_index_.erase(cached);
    }
    std::error_code code;
    std::filesystem::remove(path_for(key), code);
}

ThumbnailImage ThumbnailCache::get_or_generate(const ThumbnailKey& key, AssetKind kind, u32 size) {
    ThumbnailImage image;
    if (load(key, image)) {
        return image;
    }
    ++generations_;
    // Opt-in only. A stored custom record replaces the procedural swatch on this
    // miss; the mutation that wrote it already called invalidate(), so the stale
    // v1 file is gone. With the opt-in off this branch is never entered and the
    // v1 swatch bytes, key, path and stats stay byte-for-byte unchanged.
    if (custom_.enabled) {
        ThumbnailImage custom;
        if (load_custom_record(key, custom)) {
            (void)store(key, custom);
            return custom;
        }
    }
    image = make_swatch(kind, key.content_hash, size);
    (void)store(key, image);
    return image;
}

usize ThumbnailCache::memory_size() const {
    usize bytes = 0;
    for (const MemoryEntry& entry : memory_) {
        bytes += entry.image.rgba.size();
    }
    return bytes;
}

void ThumbnailCache::touch_memory(const ThumbnailKey& key, ThumbnailImage image) {
    const std::string token = key_token(key);
    const auto found = memory_index_.find(token);
    if (found != memory_index_.end()) {
        found->second->image = std::move(image);
        memory_.splice(memory_.begin(), memory_, found->second);
    } else {
        memory_.push_front(MemoryEntry{key, std::move(image)});
        memory_index_.emplace(token, memory_.begin());
    }
    (void)prune_memory();
}

usize ThumbnailCache::prune_memory() {
    usize evicted = 0;
    const auto over_budget = [this]() {
        const bool bytes_over = limits_.max_memory_bytes != 0 && memory_size() > limits_.max_memory_bytes;
        const bool entries_over = limits_.max_entries != 0 && memory_.size() > limits_.max_entries;
        return bytes_over || entries_over;
    };
    while (!memory_.empty() && over_budget()) {
        const MemoryEntry& victim = memory_.back();
        memory_index_.erase(key_token(victim.key));
        memory_.pop_back();
        ++evicted;
    }
    memory_evictions_ += evicted;
    return evicted;
}

void ThumbnailCache::clear_memory() {
    memory_.clear();
    memory_index_.clear();
}

u64 ThumbnailCache::disk_usage(u32* files) const {
    u64 bytes = 0;
    u32 count = 0;
    std::error_code code;
    if (!std::filesystem::is_directory(root_, code)) {
        if (files != nullptr) {
            *files = 0;
        }
        return 0;
    }
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(root_, code)) {
        if (code) {
            break;
        }
        if (!entry.is_regular_file(code)) {
            continue;
        }
        if (entry.path().extension() != ".thumb") {
            continue;
        }
        const u64 size = entry.file_size(code);
        if (code) {
            code.clear();
            continue;
        }
        bytes += size;
        ++count;
    }
    if (files != nullptr) {
        *files = count;
    }
    return bytes;
}

u32 ThumbnailCache::prune_disk(const ThumbnailKey* keep) {
    if (limits_.max_disk_bytes == 0 && limits_.max_disk_files == 0) {
        return 0;
    }
    struct Candidate {
        std::filesystem::path path;
        u64 size = 0;
        std::filesystem::file_time_type time;
    };
    std::vector<Candidate> candidates;
    u64 total = 0;
    std::error_code code;
    if (!std::filesystem::is_directory(root_, code)) {
        return 0;
    }
    const std::filesystem::path protected_path = keep != nullptr ? path_for(*keep) : std::filesystem::path{};
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(root_, code)) {
        if (code) {
            break;
        }
        if (!entry.is_regular_file(code) || entry.path().extension() != ".thumb") {
            continue;
        }
        Candidate candidate;
        candidate.path = entry.path();
        candidate.size = entry.file_size(code);
        if (code) {
            code.clear();
            continue;
        }
        candidate.time = entry.last_write_time(code);
        if (code) {
            code.clear();
            candidate.time = {};
        }
        total += candidate.size;
        candidates.push_back(std::move(candidate));
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.time != b.time) {
            return a.time < b.time;
        }
        return a.path.generic_string() < b.path.generic_string();
    });

    u32 evicted = 0;
    u32 remaining = static_cast<u32>(candidates.size());
    for (const Candidate& candidate : candidates) {
        const bool bytes_over = limits_.max_disk_bytes != 0 && total > limits_.max_disk_bytes;
        const bool files_over = limits_.max_disk_files != 0 && remaining > limits_.max_disk_files;
        if (!bytes_over && !files_over) {
            break;
        }
        if (!protected_path.empty() && candidate.path == protected_path) {
            continue;
        }
        std::error_code remove_code;
        if (std::filesystem::remove(candidate.path, remove_code) && !remove_code) {
            total = total >= candidate.size ? total - candidate.size : 0;
            --remaining;
            ++evicted;
        }
    }
    disk_evictions_ += evicted;
    return evicted;
}

ThumbnailCacheStats ThumbnailCache::stats() const {
    ThumbnailCacheStats result;
    result.hits = hits_;
    result.misses = misses_;
    result.generations = generations_;
    result.memory_evictions = memory_evictions_;
    result.disk_evictions = disk_evictions_;
    result.memory_bytes = memory_size();
    result.memory_entries = memory_.size();
    result.disk_bytes = disk_usage(&result.disk_files);
    return result;
}

ThumbnailImage ThumbnailCache::make_swatch(AssetKind kind, const asset::Hash128& seed, u32 size) {
    if (size == 0) {
        size = 64;
    }
    size = std::min(size, 512u);
    ThumbnailImage image;
    image.width = size;
    image.height = size;
    image.rgba.resize(static_cast<usize>(size) * size * 4);

    const SwatchBase base = base_color(kind);
    for (u32 y = 0; y < size; ++y) {
        for (u32 x = 0; x < size; ++x) {
            const usize index = (static_cast<usize>(y) * size + x) * 4;
            const u32 noise = static_cast<u32>((seed.hi >> ((x + y) % 56)) & 0xFFu);
            const u32 noise2 = static_cast<u32>((seed.lo >> ((x * 3 + y) % 56)) & 0xFFu);
            const int checker = ((x / 8 + y / 8) % 2 == 0) ? 12 : -8;
            const int shade = static_cast<int>((noise + noise2) / 24) - 10 + checker;
            const auto clamp_byte = [](int value) -> u8 {
                return static_cast<u8>(std::clamp(value, 0, 255));
            };
            image.rgba[index + 0] = clamp_byte(static_cast<int>(base.r) + shade);
            image.rgba[index + 1] = clamp_byte(static_cast<int>(base.g) + shade);
            image.rgba[index + 2] = clamp_byte(static_cast<int>(base.b) + shade);
            image.rgba[index + 3] = 255;

            const bool border = x < 2 || y < 2 || x + 2 >= size || y + 2 >= size;
            if (border) {
                image.rgba[index + 0] = 26;
                image.rgba[index + 1] = 30;
                image.rgba[index + 2] = 34;
            }
        }
    }
    return image;
}

ThumbnailColor ThumbnailCache::average_color(const ThumbnailImage& image) {
    ThumbnailColor color;
    if (!image.valid()) {
        return color;
    }
    u64 r = 0;
    u64 g = 0;
    u64 b = 0;
    const usize pixels = static_cast<usize>(image.width) * image.height;
    for (usize index = 0; index < pixels; ++index) {
        r += image.rgba[index * 4 + 0];
        g += image.rgba[index * 4 + 1];
        b += image.rgba[index * 4 + 2];
    }
    const f32 scale = 1.0f / (static_cast<f32>(pixels) * 255.0f);
    color.r = static_cast<f32>(r) * scale;
    color.g = static_cast<f32>(g) * scale;
    color.b = static_cast<f32>(b) * scale;
    return color;
}

// ---- Opt-in custom thumbnails (port) ----

const char* custom_thumbnail_result_name(CustomThumbnailResult result) {
    switch (result) {
    case CustomThumbnailResult::Ok:
        return "ok";
    case CustomThumbnailResult::Unavailable:
        return "unavailable";
    case CustomThumbnailResult::Rejected:
        return "rejected";
    case CustomThumbnailResult::NoChange:
        return "no-change";
    case CustomThumbnailResult::Missing:
        return "missing";
    }
    return "unavailable";
}

std::filesystem::path ThumbnailCache::custom_path_for(const ThumbnailKey& key) const {
    // Dedicated namespace: a custom record can never be mistaken for a v1 swatch.
    return root_ / ("custom-" + key_token(key) + kCustomExtension);
}

bool ThumbnailCache::load_custom_record(const ThumbnailKey& key, ThumbnailImage& image) const {
    image = ThumbnailImage{};
    std::ifstream file(custom_path_for(key), std::ios::binary);
    if (!file) {
        return false;
    }
    std::array<char, kCustomMagic.size()> magic{};
    file.read(magic.data(), static_cast<std::streamsize>(magic.size()));
    if (!file || magic != kCustomMagic) {
        return false;
    }
    u32 version = 0;
    u32 width = 0;
    u32 height = 0;
    if (!read_u32(file, version) || version != kCustomVersion || !read_u32(file, width) ||
        !read_u32(file, height)) {
        return false;
    }
    if (width == 0 || height == 0 || width > 4096 || height > 4096) {
        return false;
    }
    const usize bytes = static_cast<usize>(width) * height * 4;
    image.rgba.resize(bytes);
    file.read(reinterpret_cast<char*>(image.rgba.data()), static_cast<std::streamsize>(bytes));
    if (!file) {
        image = ThumbnailImage{};
        return false;
    }
    image.width = width;
    image.height = height;
    return image.valid();
}

bool ThumbnailCache::write_custom_record(const ThumbnailKey& key, const ThumbnailImage& image,
                                         std::string* error) const {
    // Authored content rather than a regenerable swatch: publish durably so a
    // captured thumbnail survives a crash, still through the atomic writer.
    return write_custom_record_file(custom_path_for(key), image, error);
}

bool ThumbnailCache::remove_custom_record(const ThumbnailKey& key, std::string* error) const {
    std::error_code code;
    std::filesystem::remove(custom_path_for(key), code);
    if (code) {
        set_error(error, "rejected: could not remove custom thumbnail record");
        return false;
    }
    return true;
}

// ---- Opt-in retained undo sink (port) ----
//
// The cache outlives any caller's UndoStack: the custom sidecar on disk and the
// in-memory image state stay after the caller's stack is gone. A caller that
// hands this cache an isolated ScopedUndoIsolation buffer would have the
// restore entry discarded while the cache's retained state survives, so the
// cache would hold state no undo entry describes. The retained sink gives that
// entry a home the cache controls.
UndoStack& ThumbnailCache::undo_destination(UndoStack& caller_undo) {
    if (retained_undo_ == nullptr) {
        // v1 default: the caller's stack is the single destination.
        ++caller_entries_;
        return caller_undo;
    }
    ++retained_entries_;
    return *retained_undo_;
}

bool ThumbnailCache::attach_retained_undo(UndoStack& stack) {
    if (retained_undo_ != nullptr) {
        // One sink at a time: nesting silently re-points and an out-of-order
        // release would restore the wrong stack.
        return false;
    }
    if (retained_undo_ == &stack) {
        return false;
    }
    retained_undo_ = &stack;

    // reaction is installed before the first entry is recorded, so the very
    // first entry already has an owner that can react to the stack's reset.
    stack.set_reset_observer([this](usize dropped_entries) { note_retained_reset(dropped_entries); });
    return true;
}

bool ThumbnailCache::detach_retained_undo(UndoStack& stack) noexcept {
    if (retained_undo_ != &stack) {
        // Not the attached sink: the redirection stays in place so an
        // out-of-order release cannot expose the caller's stack by accident.
        return false;
    }
    retained_undo_ = nullptr;
    // The reaction is torn down with the sink: a detached cache must not
    // react to a stack it no longer records into.
    if (stack.has_reset_observer()) {
        stack.set_reset_observer({});
    }
    return true;
}

void ThumbnailCache::note_retained_reset(usize dropped_entries) {
    if (retained_undo_ == nullptr) {
        return;
    }
    ++retained_reset_releases_;
    retained_reset_dropped_ += dropped_entries;
    // Release, not deletion: the sidecar stays and no restore path is claimed
    // for it, and later entries continue to land in the now-empty retained
    // stack.
    WHALE_LOG_WARN("thumbnail.custom",
                   "retained undo stack reset under {} custom entry/entries; "
                   "those changes are kept for good and no longer roll back",
                   dropped_entries);
}

bool ThumbnailCache::apply_custom_state(const ThumbnailKey& key, const ThumbnailImage* image,
                                        std::string* error) {
    const bool ok = image != nullptr ? write_custom_record(key, *image, error)
                                     : remove_custom_record(key, error);
    if (!ok) {
        return false;
    }
    // Drop the stale v1 swatch (memory + disk) on every applied mutation. The
    // next get_or_generate misses once and returns the custom image.
    invalidate(key);
    ++custom_.invalidations;
    return true;
}

bool ThumbnailCache::valid_custom_size(f32 width, f32 height, u32& out_width, u32& out_height) {
    out_width = 0;
    out_height = 0;
    if (!std::isfinite(width) || !std::isfinite(height) || width <= 0.0f || height <= 0.0f) {
        return false;
    }
    const f64 rounded_width = std::floor(static_cast<f64>(width) + 0.5);
    const f64 rounded_height = std::floor(static_cast<f64>(height) + 0.5);
    if (rounded_width < 1.0 || rounded_height < 1.0 || rounded_width > 16384.0 ||
        rounded_height > 16384.0) {
        return false;
    }
    out_width = static_cast<u32>(rounded_width);
    out_height = static_cast<u32>(rounded_height);
    return true;
}

ThumbnailImage ThumbnailCache::cap_custom_rgba(const ThumbnailImage& image, u32 max_side) {
    ThumbnailImage result;
    if (max_side == 0 || !image.valid()) {
        return result;
    }
    // At or below the cap the captured bytes are kept byte-for-byte.
    if (image.width <= max_side && image.height <= max_side) {
        return image;
    }
    const f64 scale = static_cast<f64>(max_side) / static_cast<f64>(std::max(image.width, image.height));
    const u32 out_width = std::max<u32>(
        1, std::min<u32>(max_side, static_cast<u32>(std::floor(static_cast<f64>(image.width) * scale + 1e-9))));
    const u32 out_height = std::max<u32>(
        1, std::min<u32>(max_side, static_cast<u32>(std::floor(static_cast<f64>(image.height) * scale + 1e-9))));
    result.width = out_width;
    result.height = out_height;
    result.rgba.assign(static_cast<usize>(out_width) * out_height * 4, 0);

    for (u32 y = 0; y < out_height; ++y) {
        const u32 y0 = std::min(image.height, static_cast<u32>(std::floor(static_cast<f64>(y) / scale)));
        const u32 y1 = std::min(image.height,
                                static_cast<u32>(std::ceil(static_cast<f64>(y + 1) / scale)));
        for (u32 x = 0; x < out_width; ++x) {
            const u32 x0 = std::min(image.width, static_cast<u32>(std::floor(static_cast<f64>(x) / scale)));
            const u32 x1 = std::min(image.width,
                                    static_cast<u32>(std::ceil(static_cast<f64>(x + 1) / scale)));
            f64 alpha_sum = 0.0;
            f64 red_sum = 0.0;
            f64 green_sum = 0.0;
            f64 blue_sum = 0.0;
            for (u32 source_y = y0; source_y < y1; ++source_y) {
                for (u32 source_x = x0; source_x < x1; ++source_x) {
                    const usize index = (static_cast<usize>(source_y) * image.width + source_x) * 4;
                    const f64 alpha = static_cast<f64>(image.rgba[index + 3]);
                    alpha_sum += alpha;
                    // Premultiplied accumulation: a transparent pixel's colour
                    // cannot bleed into the visible edge of a neighbouring pixel.
                    red_sum += static_cast<f64>(image.rgba[index + 0]) * alpha;
                    green_sum += static_cast<f64>(image.rgba[index + 1]) * alpha;
                    blue_sum += static_cast<f64>(image.rgba[index + 2]) * alpha;
                }
            }
            const usize target = (static_cast<usize>(y) * out_width + x) * 4;
            if (alpha_sum > 0.0) {
                result.rgba[target + 0] = round_byte(red_sum / alpha_sum);
                result.rgba[target + 1] = round_byte(green_sum / alpha_sum);
                result.rgba[target + 2] = round_byte(blue_sum / alpha_sum);
                const f64 samples = static_cast<f64>((x1 - x0) * (y1 - y0));
                result.rgba[target + 3] = round_byte(alpha_sum / samples);
            }
            // alpha_sum == 0 leaves the target at (0,0,0,0); transparent colour
            // is deliberately dropped instead of kept at the edge.
        }
    }
    return result;
}

void ThumbnailCache::set_default_preview_size(f32 width, f32 height) {
    u32 valid_width = 0;
    u32 valid_height = 0;
    if (!valid_custom_size(width, height, valid_width, valid_height)) {
        return;
    }
    custom_.default_preview = ThumbnailSize{valid_width, valid_height};
}

void ThumbnailCache::set_custom_preview_size(f32 width, f32 height) {
    // Store the raw f32 pair so preview_size() applies the fallback rule to
    // missing/zero/non-finite values instead of silently keeping a stale size.
    custom_.has_custom_preview = true;
    custom_.custom_preview_width = width;
    custom_.custom_preview_height = height;
}

void ThumbnailCache::clear_custom_preview_size() noexcept {
    custom_.has_custom_preview = false;
    custom_.custom_preview_width = 0.0f;
    custom_.custom_preview_height = 0.0f;
}

ThumbnailSize ThumbnailCache::preview_size() const {
    if (custom_.has_custom_preview) {
        u32 width = 0;
        u32 height = 0;
        if (valid_custom_size(custom_.custom_preview_width, custom_.custom_preview_height, width,
                              height)) {
            return ThumbnailSize{width, height};
        }
    }
    return custom_.default_preview;
}

CustomThumbnailResult ThumbnailCache::set_custom_thumbnail(const ThumbnailKey& key,
                                                           const ThumbnailImage& image,
                                                           UndoStack& undo, std::string name,
                                                           std::string* error) {
    if (!custom_.enabled) {
        set_error(error, "unavailable: custom thumbnails are disabled");
        return CustomThumbnailResult::Unavailable;
    }
    if (!image.valid()) {
        set_error(error, "rejected: invalid custom thumbnail image");
        return CustomThumbnailResult::Rejected;
    }
    const ThumbnailImage capped = cap_custom_rgba(image);
    if (!capped.valid()) {
        set_error(error, "rejected: invalid custom thumbnail image");
        return CustomThumbnailResult::Rejected;
    }

    ThumbnailImage existing;
    const bool had_existing = load_custom_record(key, existing);
    if (had_existing && existing.width == capped.width && existing.height == capped.height &&
        existing.rgba == capped.rgba) {
        set_error(error, "no-change: custom thumbnail is byte-identical");
        return CustomThumbnailResult::NoChange;
    }
    std::optional<ThumbnailImage> previous;
    if (had_existing) {
        previous = std::move(existing);
    }
    if (!apply_custom_state(key, &capped, error)) {
        return CustomThumbnailResult::Rejected;
    }

    const usize byte_cost =
        capped.rgba.size() * 2 + (previous.has_value() ? previous->rgba.size() : 0);
    undo_destination(undo).record(std::move(name),
                                  [this, key, previous]() {
                                      std::string ignored;
                                      (void)apply_custom_state(key, previous.has_value() ? &*previous : nullptr,
                                                               &ignored);
                                  },
                                  [this, key, capped]() {
                                      std::string ignored;
                                      (void)apply_custom_state(key, &capped, &ignored);
                                  },
                                  byte_cost);
    return CustomThumbnailResult::Ok;
}

CustomThumbnailResult ThumbnailCache::capture_custom_thumbnail(const ThumbnailKey& key, f32 width,
                                                               f32 height, std::span<const u8> rgba,
                                                               UndoStack& undo, std::string name,
                                                               std::string* error) {
    if (!custom_.enabled) {
        set_error(error, "unavailable: custom thumbnails are disabled");
        return CustomThumbnailResult::Unavailable;
    }
    u32 valid_width = 0;
    u32 valid_height = 0;
    if (!valid_custom_size(width, height, valid_width, valid_height)) {
        set_error(error, "rejected: non-positive or non-finite capture size");
        return CustomThumbnailResult::Rejected;
    }
    if (rgba.size() != static_cast<usize>(valid_width) * valid_height * 4) {
        set_error(error, "rejected: capture pixel buffer size mismatch");
        return CustomThumbnailResult::Rejected;
    }
    ThumbnailImage captured;
    captured.width = valid_width;
    captured.height = valid_height;
    captured.rgba.assign(rgba.begin(), rgba.end());
    return set_custom_thumbnail(key, captured, undo, std::move(name), error);
}

CustomThumbnailResult ThumbnailCache::clear_custom_thumbnail(const ThumbnailKey& key,
                                                             UndoStack& undo, std::string name,
                                                             std::string* error) {
    if (!custom_.enabled) {
        set_error(error, "unavailable: custom thumbnails are disabled");
        return CustomThumbnailResult::Unavailable;
    }
    ThumbnailImage existing;
    if (!load_custom_record(key, existing)) {
        set_error(error, "missing: no custom thumbnail to clear");
        return CustomThumbnailResult::Missing;
    }
    const ThumbnailImage previous = std::move(existing);
    if (!apply_custom_state(key, nullptr, error)) {
        return CustomThumbnailResult::Rejected;
    }
    undo_destination(undo).record(std::move(name),
                                  [this, key, previous]() {
                                      std::string ignored;
                                      (void)apply_custom_state(key, &previous, &ignored);
                                  },
                                  [this, key]() {
                                      std::string ignored;
                                      (void)apply_custom_state(key, nullptr, &ignored);
                                  },
                                  previous.rgba.size());
    return CustomThumbnailResult::Ok;
}

CustomThumbnailResult ThumbnailCache::read_custom_thumbnail(const ThumbnailKey& key,
                                                            ThumbnailImage& image) const {
    if (!custom_.enabled) {
        return CustomThumbnailResult::Unavailable;
    }
    if (!load_custom_record(key, image)) {
        return CustomThumbnailResult::Missing;
    }
    return CustomThumbnailResult::Ok;
}

CustomThumbnailResult ThumbnailCache::export_custom_thumbnail(
    const ThumbnailKey& key, const std::filesystem::path& destination_path,
    std::string* error) const {
    if (!custom_.enabled) {
        set_error(error, "unavailable: custom thumbnails are disabled");
        return CustomThumbnailResult::Unavailable;
    }
    ThumbnailImage image;
    const CustomThumbnailResult read = read_custom_thumbnail(key, image);
    if (read != CustomThumbnailResult::Ok) {
        return read;
    }
    // Export the native, uncompressed RGBA8 record. It is self-contained and
    // readable back by this cache without adding an image-codec dependency to
    // editor core; a host that wants PNG can feed image.rgba to its encoder.
    if (!write_custom_record_file(destination_path, image, error)) {
        return CustomThumbnailResult::Rejected;
    }
    return CustomThumbnailResult::Ok;
}

} // namespace whale::editor
