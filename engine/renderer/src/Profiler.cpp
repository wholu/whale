#include "whale/renderer/Profiler.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

template <usize N>
f32 percentile(const std::array<f32, N>& samples, u32 count, f32 fraction) {
    if (count == 0) {
        return 0.0f;
    }
    // Before the ring wraps the first `count` entries are the valid ones; once it is full every
    // entry is valid. Copying the first `count` after wrapping would report stale slots.
    const u32 valid = count >= N ? static_cast<u32>(N) : count;
    std::array<f32, N> sorted{};
    std::copy_n(samples.begin(), valid, sorted.begin());
    std::sort(sorted.begin(), sorted.begin() + valid);
    const auto index = static_cast<usize>(std::clamp(fraction, 0.0f, 1.0f) * static_cast<f32>(valid - 1));
    return sorted[index];
}

} // namespace

Profiler::Profiler() = default;

Profiler::~Profiler() = default;

bool Profiler::create(rhi::Device& device, const ProfilerDesc& desc) {
    device_ = &device;
    enabled_ = desc.enabled;
    if (!enabled_) {
        return true;
    }

    if (device.timestamps_enabled()) {
        pool_ = device.create_query_pool(1024);
        gpu_timing_ = pool_ != nullptr;
        tick_ns_ = device.timestamp_period_ns();
    }
    if (!gpu_timing_) {
        WHALE_LOG_WARN("profiler", "GPU timestamps are unavailable; reporting CPU pass timings only");
    }

    if (!desc.csv_path.empty()) {
        csv_.open(desc.csv_path, std::ios::binary | std::ios::trunc);
        if (!csv_) {
            WHALE_LOG_WARN("profiler", "could not open '{}' for CSV output", desc.csv_path.string());
        } else {
            csv_ << "frame,pass,cpu_ms,gpu_ms\n";
        }
    }

    WHALE_LOG_INFO("profiler", "enabled (gpu timestamps={})", gpu_timing_);
    return true;
}

void Profiler::begin_frame(rhi::Device& device, u64 frame_index) {
    if (!enabled_) {
        return;
    }
    resolve_completed(device);

    current_frame_ = frame_index;
    next_query_ = 0;
    open_.clear();
    open_cpu_.clear();

    FrameRecord& record = records_[static_cast<usize>(frame_index % kRingSize)];
    record.scopes.clear();
    record.frame = frame_index;
    record.valid = true;
}

void Profiler::begin_scope(std::string_view name, rhi::CommandList& commands) {
    if (!enabled_) {
        return;
    }
    Scope scope;
    scope.name = std::string(name);
    // Bound by the frame slot's slice, not the whole pool: the device slices the pool across
    // frames in flight so concurrent submissions never share query indices.
    if (gpu_timing_ && next_query_ + 1 < pool_->slot_capacity()) {
        scope.sample.begin_query = next_query_++;
        scope.sample.end_query = next_query_++;
        commands.write_timestamp(*pool_, scope.sample.begin_query);
    } else {
        scope.sample.begin_query = 0xFFFFFFFFu;
        scope.sample.end_query = 0xFFFFFFFFu;
    }
    open_.push_back(std::move(scope));
    open_cpu_.push_back(std::chrono::steady_clock::now());
}

void Profiler::end_scope(rhi::CommandList& commands) {
    if (!enabled_ || open_.empty()) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    Scope scope = std::move(open_.back());
    const auto cpu_begin = open_cpu_.back();
    open_.pop_back();
    open_cpu_.pop_back();

    scope.cpu_ms = std::chrono::duration<f64, std::milli>(now - cpu_begin).count();
    if (gpu_timing_ && scope.sample.end_query != 0xFFFFFFFFu) {
        commands.write_timestamp(*pool_, scope.sample.end_query);
        scope.has_gpu = true;
    }

    FrameRecord& record = records_[static_cast<usize>(current_frame_ % kRingSize)];
    record.scopes.push_back(std::move(scope));
}

void Profiler::begin_pass(std::string_view name, rhi::CommandList& commands) {
    begin_scope(name, commands);
}

void Profiler::end_pass(rhi::CommandList& commands) {
    end_scope(commands);
}

void Profiler::set_collection_window(u64 first, u64 last) {
    collection_first_ = first;
    collection_last_ = last;
}

void Profiler::end_frame() {
    if (!enabled_) {
        return;
    }
    // Scopes are balanced by FrameGraph; anything left open is a caller bug in profiling only,
    // so close it rather than corrupting the next frame's record.
    while (!open_.empty()) {
        open_.pop_back();
        open_cpu_.pop_back();
    }

    ++frames_since_report_;
        if (frames_since_report_ >= 120) {
        report();
        frames_since_report_ = 0;
        if (csv_) {
            csv_.flush();
        }
    }
}

void Profiler::resolve_completed(rhi::Device& device) {
    if (!gpu_timing_ || pool_ == nullptr) {
        return;
    }
    const u64 result_frame = device.query_pool_result_frame(*pool_);
    if (result_frame == ~0ull || result_frame == last_result_frame_) {
        return;
    }

    std::vector<u64> timestamps(pool_->count(), 0);
    if (!device.query_pool_results(*pool_, timestamps)) {
        return;
    }
    last_result_frame_ = result_frame;

    FrameRecord& record = records_[static_cast<usize>(result_frame % kRingSize)];
    if (!record.valid || record.frame != result_frame) {
        return;
    }

    f64 total_gpu = 0.0;
    f64 total_cpu = 0.0;
    f64 graph_gpu = -1.0;
    for (Scope& scope : record.scopes) {
        if (scope.has_gpu && scope.sample.begin_query < timestamps.size() &&
            scope.sample.end_query < timestamps.size()) {
            const u64 begin = timestamps[scope.sample.begin_query];
            const u64 end = timestamps[scope.sample.end_query];
            if (end > begin) {
                const f64 ms = static_cast<f64>(end - begin) * static_cast<f64>(tick_ns_) / 1.0e6;
                // TBDR parts can report a bogus first timestamp when nothing was rasterized.
                scope.gpu_ms = ms < 1000.0 ? ms : 0.0;
            }
        }
        if (scope.name == "graph") {
            graph_gpu = scope.gpu_ms;
        }
        total_gpu += scope.gpu_ms;
        total_cpu += scope.cpu_ms;
        if (result_frame >= collection_first_ && result_frame <= collection_last_ &&
            (scope.gpu_ms > 0.0 || scope.cpu_ms > 0.0)) {
            stats_[scope.name].push(static_cast<f32>(scope.gpu_ms), static_cast<f32>(scope.cpu_ms));
        }
        write_csv_record(record.frame, scope);
    }
    // The graph scope brackets every pass, so summing scopes would count pass time twice. Prefer
    // the graph scope when present; otherwise fall back to the flat sum.
    last_graph_gpu_ms_ = graph_gpu >= 0.0 ? graph_gpu : total_gpu;
    last_total_gpu_ms_ = last_graph_gpu_ms_;
    last_total_cpu_ms_ = total_cpu;
    last_resolved_frame_ = result_frame;

    record.valid = false;
    record.scopes.clear();
}

void Profiler::write_csv_record(u64 frame, const Scope& scope) {
    if (!csv_) {
        return;
    }
    csv_ << frame << ',' << scope.name << ',' << scope.cpu_ms << ',' << scope.gpu_ms << '\n';
}

void Profiler::report() {
    if (stats_.empty()) {
        return;
    }
    std::vector<PassSummary> all = summaries();
    std::sort(all.begin(), all.end(), [](const PassSummary& a, const PassSummary& b) {
        return a.gpu_p50 > b.gpu_p50;
    });

    f64 gpu_sum = 0.0;
    f64 cpu_sum = 0.0;
    for (const PassSummary& pass : all) {
        // Graph/pass scopes nest, so only report leaves and the top-level graph as a budget hint.
        gpu_sum += pass.gpu_p50;
        cpu_sum += pass.cpu_p50;
        WHALE_LOG_INFO("profiler", "{:<24} cpu p50 {:>7.3f} p95 {:>7.3f} max {:>7.3f} ms | gpu p50 {:>7.3f} "
                                "p95 {:>7.3f} max {:>7.3f} ms",
                     pass.name, pass.cpu_p50, pass.cpu_p95, pass.cpu_max, pass.gpu_p50, pass.gpu_p95,
                     pass.gpu_max);
    }
    WHALE_LOG_INFO("profiler", "sum of per-scope p50: cpu {:.3f} ms, gpu {:.3f} ms", cpu_sum, gpu_sum);
}

std::vector<Profiler::PassSummary> Profiler::summaries() const {
    std::vector<PassSummary> result;
    result.reserve(stats_.size());
    for (const auto& [name, stats] : stats_) {
        PassSummary summary;
        summary.name = name;
        summary.gpu_p50 = percentile(stats.gpu, stats.count, 0.50f);
        summary.gpu_p95 = percentile(stats.gpu, stats.count, 0.95f);
        summary.gpu_p99 = percentile(stats.gpu, stats.count, 0.99f);
        summary.gpu_max = percentile(stats.gpu, stats.count, 1.0f);
        summary.cpu_p50 = percentile(stats.cpu, stats.count, 0.50f);
        summary.cpu_p95 = percentile(stats.cpu, stats.count, 0.95f);
        summary.cpu_p99 = percentile(stats.cpu, stats.count, 0.99f);
        summary.cpu_max = percentile(stats.cpu, stats.count, 1.0f);
        result.push_back(std::move(summary));
    }
    return result;
}

void Profiler::PassStats::push(f32 gpu_ms, f32 cpu_ms) {
    gpu[cursor] = gpu_ms;
    cpu[cursor] = cpu_ms;
    cursor = (cursor + 1) % kSampleCount;
    ++count;
}

} // namespace whale::renderer
