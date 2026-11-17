#pragma once

// The landscape tests' shared helpers, moved out of test_landscape.cpp by the module-layout
// split lane. Every unit includes this header, so a helper is defined once and no unit
// carries a copy it does not call.
//
// The definitions are byte-identical to the ones they came from, modulo the `inline` the
// header adds (proved by build/verify_landscape_split.py); nothing else changed.

#include "whale/math/Frustum.h"
#include "whale/math/Math.h"
#include "whale/math/Mat4.h"
#include "whale/renderer/Foliage.h"
#include "whale/renderer/Landscape.h"
#include "whale/terrain/PageProvider.h"
#include "whale/terrain/PageStreamer.h"
#include "test_framework.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using namespace whale;


inline renderer::LandscapeDesc small_desc() {
    renderer::LandscapeDesc desc = renderer::default_landscape_desc();
    desc.chunks_x = 2;
    desc.chunks_z = 2;
    desc.quads_per_chunk = 8;
    desc.chunk_size = 64.0f;
    desc.height_scale = 6.0f;
    desc.origin = Vec3{-64.0f, 0.0f, -64.0f};
    return desc;
}

inline renderer::Landscape make_landscape(const renderer::LandscapeDesc& desc, u32 seed = 42) {
    renderer::Landscape landscape;
    CHECK(landscape.create(desc));
    landscape.generate_demo(seed);
    return landscape;
}

inline renderer::Landscape make_full_landscape() {
    return make_landscape(renderer::default_landscape_desc(), 1337);
}

inline std::vector<f32> height_copy(const renderer::Landscape& landscape) {
    return landscape.heightfield().dense_samples();
}

inline std::vector<u8> weight_copy(const renderer::Landscape& landscape) {
    return std::vector<u8>(landscape.splat().data().begin(), landscape.splat().data().end());
}

inline Frustum camera_frustum(const Vec3& eye, const Vec3& target, f32 far_plane = 3000.0f) {
    const Vec3 up = std::fabs(normalize(target - eye).y) > 0.95f ? Vec3{0.0f, 0.0f, -1.0f} : Vec3::unit_y();
    const Mat4 view = Mat4::look_at_rh(eye, target, up);
    const Mat4 projection = Mat4::perspective_rh_zo(radians(60.0f), 16.0f / 9.0f, 0.1f, far_plane);
    return Frustum::from_view_projection(projection * view);
}



struct TempPageDirectory {
    std::filesystem::path path;

    TempPageDirectory() = default;
    TempPageDirectory(const TempPageDirectory&) = delete;
    TempPageDirectory& operator=(const TempPageDirectory&) = delete;
    TempPageDirectory(TempPageDirectory&& other) noexcept : path(std::move(other.path)) {
        other.path.clear();
    }
    TempPageDirectory& operator=(TempPageDirectory&& other) noexcept {
        if (this != &other) {
            path = std::move(other.path);
            other.path.clear();
        }
        return *this;
    }
    ~TempPageDirectory() {
        if (!path.empty()) {
            std::error_code code;
            std::filesystem::remove_all(path, code);
        }
    }
};

inline TempPageDirectory make_temp_page_directory(const char* tag) {
    static std::atomic<u64> counter{0};
    const auto stamp = static_cast<u64>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    TempPageDirectory directory;
    directory.path = std::filesystem::temp_directory_path() /
                     (std::string("whale_terrain_") + tag + "_" + std::to_string(stamp) + "_" +
                      std::to_string(counter.fetch_add(1)));
    std::error_code code;
    std::filesystem::create_directories(directory.path, code);
    return directory;
}

// Simple in-memory provider used by the async tests. `write_page` records the encoded bytes so
// a field can be made provider-backed without touching the disk.
class MemoryPageProvider : public terrain::PageProvider {
public:
    [[nodiscard]] bool read_page(const terrain::PageKey& key,
                                 std::vector<u8>& out) override {
        std::lock_guard lock(mutex_);
        const auto found = pages_.find(key);
        if (found == pages_.end()) {
            return false;
        }
        out = found->second;
        return true;
    }

    [[nodiscard]] bool write_page(const terrain::PageKey& key,
                                  std::span<const u8> bytes) override {
        const std::optional<terrain::HeightPage> page = terrain::HeightPage::decode(bytes);
        if (!page.has_value() || page->key != key) {
            return false;
        }
        std::lock_guard lock(mutex_);
        pages_[key] = std::vector<u8>(bytes.begin(), bytes.end());
        return true;
    }

    [[nodiscard]] bool writable() const noexcept override { return true; }

    void erase(const terrain::PageKey& key) {
        std::lock_guard lock(mutex_);
        pages_.erase(key);
    }

    [[nodiscard]] usize size() const {
        std::lock_guard lock(mutex_);
        return pages_.size();
    }

private:
    mutable std::mutex mutex_;
    std::map<terrain::PageKey, std::vector<u8>> pages_;
};

class BarrierPageProvider final : public MemoryPageProvider {
public:
    [[nodiscard]] bool read_page(const terrain::PageKey& key,
                                 std::vector<u8>& out) override {
        if (!MemoryPageProvider::read_page(key, out)) {
            return false;
        }
        if (barrier_ && key.level == 0u) {
            if (key.x == 0) {
                while (arrived_.load(std::memory_order_acquire) < 3u) {
                    std::this_thread::yield();
                }
            } else {
                arrived_.fetch_add(1u, std::memory_order_release);
            }
        }
        if (barrier_) {
            std::lock_guard lock(order_mutex_);
            read_order_.push_back(key);
        }
        return true;
    }

    void enable_barrier() { barrier_ = true; }
    [[nodiscard]] std::vector<terrain::PageKey> read_order() const {
        std::lock_guard lock(order_mutex_);
        return read_order_;
    }

private:
    std::atomic<u32> arrived_{0};
    std::atomic<bool> barrier_{false};
    mutable std::mutex order_mutex_;
    std::vector<terrain::PageKey> read_order_;
};

class GatePageProvider final : public MemoryPageProvider {
public:
    [[nodiscard]] bool read_page(const terrain::PageKey& key,
                                 std::vector<u8>& out) override {
        if (!MemoryPageProvider::read_page(key, out)) {
            return false;
        }
        std::unique_lock lock(gate_mutex_);
        gate_cv_.wait(lock, [this] { return !blocking_ || open_; });
        return true;
    }

    void block() {
        std::lock_guard lock(gate_mutex_);
        blocking_ = true;
        open_ = false;
    }

    void open() {
        {
            std::lock_guard lock(gate_mutex_);
            open_ = true;
        }
        gate_cv_.notify_all();
    }

private:
    std::mutex gate_mutex_;
    std::condition_variable gate_cv_;
    bool blocking_ = false;
    bool open_ = true;
};

inline bool create_pattern_field(terrain::PagedHeightfield& field,
                          const terrain::HeightfieldCreateInfo& info) {
    std::vector<f32> heights(static_cast<usize>(info.width) * info.height);
    for (u32 z = 0; z < info.height; ++z) {
        for (u32 x = 0; x < info.width; ++x) {
            heights[static_cast<usize>(z) * info.width + x] =
                static_cast<f32>((x * 7u + z * 13u) % 97u) * 0.25f;
        }
    }
    return field.create_from_samples(info.width, info.height, info.spacing, info.height_scale,
                                     info.origin, heights);
}

inline u32 write_all(terrain::PagedHeightfield& field, terrain::PageProvider& provider) {
    u32 total = 0;
    for (;;) {
        const u32 written = field.write_all_pages(provider, 4096u);
        total += written;
        if (written == 0) {
            break;
        }
    }
    return total;
}


