#pragma once

#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "whale/core/Config.h"

namespace whale::diagnostics {

enum class MetricKind : u8 {
    Counter = 0,
    Gauge = 1,
};

struct TelemetryMetric {
    std::string name;
    MetricKind kind = MetricKind::Gauge;
    f64 value = 0.0;
    u64 samples = 0;
};

// Immutable copy of every metric at one instant. JSON export is deterministic:
// custom metrics are sorted by name and no wall-clock timestamp is embedded.
struct TelemetrySnapshot {
    std::string session;
    u64 frame_index = 0;
    f64 frame_ms = 0.0;
    f64 cpu_ms = 0.0;
    f64 gpu_ms = 0.0;
    u64 cpu_memory_bytes = 0;
    u64 gpu_memory_bytes = 0;
    u64 entity_count = 0;
    u64 draw_calls = 0;
    std::vector<TelemetryMetric> metrics;
};

// Optional consumer of published snapshots. whale ships no network sink; the
// interface exists so tests and future offline exporters can observe counters.
class TelemetrySink {
public:
    virtual ~TelemetrySink() = default;
    virtual void on_snapshot(const TelemetrySnapshot& snapshot) = 0;
};

// No-op sink for tests and shipping builds that want publish() to have a
// concrete consumer without doing any work.
class NullTelemetrySink final : public TelemetrySink {
public:
    void on_snapshot(const TelemetrySnapshot& snapshot) override;
};

// Thread-safe counters and gauges. Every method may be called from any thread.
// The class never performs I/O; snapshot() and to_json() are the export paths.
class Telemetry {
public:
    explicit Telemetry(std::string session = "whale");
    Telemetry(const Telemetry&) = delete;
    Telemetry& operator=(const Telemetry&) = delete;
    Telemetry(Telemetry&&) = delete;
    Telemetry& operator=(Telemetry&&) = delete;
    ~Telemetry() = default;

    // Built-in frame metrics. set_frame advances frame_index.
    void set_frame(f64 frame_ms, f64 cpu_ms, f64 gpu_ms);
    // Usually driven by frame code, but diagnostics::process_memory_stats()
    // also mirrors its real used_physical reading here so publish() and sinks
    // observe process data without any new metric schema.
    void set_cpu_memory_estimate(u64 bytes);
    void set_gpu_memory_estimate(u64 bytes);
    void set_entity_count(u64 count);
    void set_draw_calls(u64 count);

    // Custom metrics. Gauges keep the last value; counters accumulate deltas.
    void set_gauge(std::string_view name, f64 value);
    void add_counter(std::string_view name, f64 delta);
    void set_counter(std::string_view name, f64 value);

    [[nodiscard]] TelemetrySnapshot snapshot() const;
    // snapshot() plus one sink callback. Sinks run outside the internal lock.
    [[nodiscard]] TelemetrySnapshot publish();

    // Clears all metrics and the frame index. The sink stays installed.
    void reset();

    // Non-owning. Pass nullptr to stop publishing. Safe to call concurrently.
    void set_sink(TelemetrySink* sink) noexcept;

    [[nodiscard]] std::string to_json() const;
    [[nodiscard]] static std::string to_json(const TelemetrySnapshot& snapshot);
    // Parses the same schema emitted by to_json. Returns false on malformed
    // input or an unsupported schema number.
    [[nodiscard]] static bool from_json(std::string_view json, TelemetrySnapshot& out);

private:
    TelemetryMetric* find_metric_locked(std::string_view name);

    mutable std::mutex mutex_;
    std::string session_;
    u64 frame_index_ = 0;
    f64 frame_ms_ = 0.0;
    f64 cpu_ms_ = 0.0;
    f64 gpu_ms_ = 0.0;
    u64 cpu_memory_bytes_ = 0;
    u64 gpu_memory_bytes_ = 0;
    u64 entity_count_ = 0;
    u64 draw_calls_ = 0;
    std::vector<TelemetryMetric> metrics_;
    TelemetrySink* sink_ = nullptr;
};

// Process-wide instance used by samples and, later, the editor/game host.
[[nodiscard]] Telemetry& global_telemetry();

} // namespace whale::diagnostics
