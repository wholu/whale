#pragma once

#include "whale/core/Config.h"
#include "whale/rhi/Device.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace whale::renderer {

struct ProfilerDesc {
    bool enabled = true;
    std::filesystem::path csv_path;
};

// Per-pass CPU and GPU timing.
//
// GPU timestamps are copied by the RHI into a per-slot staging buffer at end_frame(); reading
// them therefore never waits for the GPU. Timings are resolved 2+ frames later, when the slot
// fence retires, and kept in a 1024-sample ring per pass (p50 / p95 / p99 / max).
class Profiler {
public:
    Profiler();
    ~Profiler();

    Profiler(const Profiler&) = delete;
    Profiler& operator=(const Profiler&) = delete;
    Profiler(Profiler&&) = delete;
    Profiler& operator=(Profiler&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const ProfilerDesc& desc);
    [[nodiscard]] bool enabled() const { return enabled_; }
    [[nodiscard]] bool gpu_timing() const { return gpu_timing_; }

    // Resolves the most recently completed frame. Call after Device::begin_frame().
    void begin_frame(rhi::Device& device, u64 frame_index);
    void begin_scope(std::string_view name, rhi::CommandList& commands);
    void end_scope(rhi::CommandList& commands);
    // FrameGraph pass hooks; nested scopes are supported and flushed LIFO.
    void begin_pass(std::string_view name, rhi::CommandList& commands);
    void end_pass(rhi::CommandList& commands);
    // Restrict the per-pass statistics ring to a frame window (inclusive). Resolution happens
    // late, so a benchmark sets this before recording its first measured frame to keep warm-up
    // frames out of p50/p95/p99. The default window accepts every frame.
    void set_collection_window(u64 first, u64 last);
    // Stores the frame record and prints periodic summaries. Call before Device::end_frame().
    void end_frame();

    [[nodiscard]] f64 last_total_gpu_ms() const { return last_total_gpu_ms_; }
    [[nodiscard]] f64 last_total_cpu_ms() const { return last_total_cpu_ms_; }
    // Frame that produced the most recently resolved results, and its top-level graph time.
    // Benchmark harnesses join these to the frame that recorded the scopes; the result arrives
    // two or more frames late, never on the recording frame.
    [[nodiscard]] u64 last_resolved_frame() const { return last_resolved_frame_; }
    [[nodiscard]] f64 last_graph_gpu_ms() const { return last_graph_gpu_ms_; }

    struct PassSummary {
        std::string name;
        f32 gpu_p50 = 0.0f;
        f32 gpu_p95 = 0.0f;
        f32 gpu_p99 = 0.0f;
        f32 gpu_max = 0.0f;
        f32 cpu_p50 = 0.0f;
        f32 cpu_p95 = 0.0f;
        f32 cpu_p99 = 0.0f;
        f32 cpu_max = 0.0f;
    };
    [[nodiscard]] std::vector<PassSummary> summaries() const;

private:
    static constexpr usize kRingSize = 8;
    // 600-frame benchmark runs need at least 600 samples before p99 is meaningful; 1024 keeps
    // the 120-frame report cheap while giving the harness headroom.
    static constexpr usize kSampleCount = 1024;

    struct Sample {
        u32 begin_query = 0;
        u32 end_query = 0;
    };
    struct Scope {
        std::string name;
        Sample sample{};
        f64 cpu_ms = 0.0;
        f64 gpu_ms = 0.0;
        bool has_gpu = false;
    };
    struct FrameRecord {
        u64 frame = 0;
        bool valid = false;
        std::vector<Scope> scopes;
    };
    struct PassStats {
        std::array<f32, kSampleCount> gpu{};
        std::array<f32, kSampleCount> cpu{};
        u32 count = 0;
        u32 cursor = 0;
        void push(f32 gpu_ms, f32 cpu_ms);
    };

    void resolve_completed(rhi::Device& device);
    void report();
    void write_csv_record(u64 frame, const Scope& scope);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::QueryPool> pool_;
    bool enabled_ = false;
    bool gpu_timing_ = false;
    f32 tick_ns_ = 0.0f;
    u32 next_query_ = 0;
    u64 last_result_frame_ = ~0ull;

    std::array<FrameRecord, kRingSize> records_;
    std::vector<Scope> open_;
    std::vector<std::chrono::steady_clock::time_point> open_cpu_;
    u64 current_frame_ = 0;

    std::unordered_map<std::string, PassStats> stats_;
    u32 frames_since_report_ = 0;
    f64 last_total_gpu_ms_ = 0.0;
    f64 last_total_cpu_ms_ = 0.0;
    f64 last_graph_gpu_ms_ = 0.0;
    u64 last_resolved_frame_ = ~0ull;
    u64 collection_first_ = 0;
    u64 collection_last_ = ~0ull;

    std::ofstream csv_;
};

} // namespace whale::renderer
