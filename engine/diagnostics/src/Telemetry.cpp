#include "whale/diagnostics/Telemetry.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace whale::diagnostics {
namespace {

// Bounds both the parser recursion and the document itself. Snapshots are a flat object with one
// array of flat metric objects; an unknown key is skipped, but a hostile or truncated document
// must not be able to recurse until the stack overflows.
constexpr usize kMaxJsonDepth = 32;

[[nodiscard]] std::string json_number(f64 value) {
    if (!std::isfinite(value)) {
        value = 0.0;
    }
    return std::format("{}", value);
}

void write_escaped(std::string& out, std::string_view value) {
    out.push_back('"');
    for (const char character : value) {
        const unsigned char byte = static_cast<unsigned char>(character);
        switch (character) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (byte < 0x20) {
                out += std::format("\\u{:04x}", static_cast<unsigned int>(byte));
            } else {
                out.push_back(character);
            }
            break;
        }
    }
    out.push_back('"');
}

[[nodiscard]] const char* metric_kind_name(MetricKind kind) noexcept {
    return kind == MetricKind::Counter ? "counter" : "gauge";
}

class JsonReader {
public:
    explicit JsonReader(std::string_view text) : text_(text) {}

    bool parse(TelemetrySnapshot& out) {
        out = TelemetrySnapshot{};
        if (!consume('{')) {
            return false;
        }

        bool has_schema = false;
        u64 schema = 0;
        while (true) {
            skip_whitespace();
            if (consume('}')) {
                break;
            }

            std::string key;
            if (!parse_string(key) || !consume(':')) {
                return false;
            }

            bool ok = true;
            if (key == "schema") {
                has_schema = true;
                ok = parse_u64(schema);
            } else if (key == "session") {
                ok = parse_string(out.session);
            } else if (key == "frame_index") {
                ok = parse_u64(out.frame_index);
            } else if (key == "frame_ms") {
                ok = parse_f64(out.frame_ms);
            } else if (key == "cpu_ms") {
                ok = parse_f64(out.cpu_ms);
            } else if (key == "gpu_ms") {
                ok = parse_f64(out.gpu_ms);
            } else if (key == "cpu_memory_bytes") {
                ok = parse_u64(out.cpu_memory_bytes);
            } else if (key == "gpu_memory_bytes") {
                ok = parse_u64(out.gpu_memory_bytes);
            } else if (key == "entity_count") {
                ok = parse_u64(out.entity_count);
            } else if (key == "draw_calls") {
                ok = parse_u64(out.draw_calls);
            } else if (key == "metrics") {
                ok = parse_metrics(out.metrics);
            } else {
                ok = skip_value(0);
            }
            if (!ok) {
                return false;
            }

            if (consume(',')) {
                continue;
            }
            if (consume('}')) {
                break;
            }
            return false;
        }

        // A snapshot is one object and nothing else. Accepting trailing content made a
        // concatenated or partially overwritten file look like a valid snapshot.
        skip_whitespace();
        return position_ == text_.size() && has_schema && schema == 1;
    }

private:
    void skip_whitespace() {
        while (position_ < text_.size()) {
            const char character = text_[position_];
            if (character != ' ' && character != '\t' && character != '\n' &&
                character != '\r') {
                break;
            }
            ++position_;
        }
    }

    bool consume(char expected) {
        skip_whitespace();
        if (position_ >= text_.size() || text_[position_] != expected) {
            return false;
        }
        ++position_;
        return true;
    }

    bool parse_string(std::string& out) {
        skip_whitespace();
        if (position_ >= text_.size() || text_[position_] != '"') {
            return false;
        }
        ++position_;
        out.clear();

        while (position_ < text_.size()) {
            const char character = text_[position_++];
            if (character == '"') {
                return true;
            }
            if (character != '\\') {
                out.push_back(character);
                continue;
            }
            if (position_ >= text_.size()) {
                return false;
            }
            const char escape = text_[position_++];
            switch (escape) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                u32 code = 0;
                if (!parse_hex4(code)) {
                    return false;
                }
                if (code < 0x80) {
                    out.push_back(static_cast<char>(code));
                } else if (code < 0x800) {
                    out.push_back(static_cast<char>(0xC0 | (code >> 6)));
                    out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                } else {
                    out.push_back(static_cast<char>(0xE0 | (code >> 12)));
                    out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                }
                break;
            }
            default: return false;
            }
        }
        return false;
    }

    bool parse_hex4(u32& value) {
        if (position_ + 4 > text_.size()) {
            return false;
        }
        value = 0;
        for (int index = 0; index < 4; ++index) {
            const char character = text_[position_++];
            value <<= 4;
            if (character >= '0' && character <= '9') {
                value |= static_cast<u32>(character - '0');
            } else if (character >= 'a' && character <= 'f') {
                value |= static_cast<u32>(character - 'a' + 10);
            } else if (character >= 'A' && character <= 'F') {
                value |= static_cast<u32>(character - 'A' + 10);
            } else {
                return false;
            }
        }
        return true;
    }

    bool parse_u64(u64& value) {
        skip_whitespace();
        if (position_ >= text_.size()) {
            return false;
        }
        const char* begin = text_.data() + position_;
        const char* end = text_.data() + text_.size();
        const auto result = std::from_chars(begin, end, value);
        if (result.ec != std::errc{}) {
            return false;
        }
        position_ += static_cast<usize>(result.ptr - begin);
        return true;
    }

    bool parse_f64(f64& value) {
        skip_whitespace();
        if (position_ >= text_.size()) {
            return false;
        }
        const char* begin = text_.data() + position_;
        const char* end = text_.data() + text_.size();
        const auto result = std::from_chars(begin, end, value);
        if (result.ec != std::errc{}) {
            return false;
        }
        position_ += static_cast<usize>(result.ptr - begin);
        return true;
    }

    bool skip_literal(std::string_view literal) {
        skip_whitespace();
        if (text_.substr(position_, literal.size()) != literal) {
            return false;
        }
        position_ += literal.size();
        return true;
    }

    bool skip_value(usize depth) {
        if (depth > kMaxJsonDepth) {
            return false;
        }
        skip_whitespace();
        if (position_ >= text_.size()) {
            return false;
        }
        const char character = text_[position_];
        if (character == '"') {
            std::string ignored;
            return parse_string(ignored);
        }
        if (character == '{' || character == '[') {
            const char close = character == '{' ? '}' : ']';
            ++position_;
            skip_whitespace();
            if (position_ < text_.size() && text_[position_] == close) {
                ++position_;
                return true;
            }
            while (true) {
                if (character == '{') {
                    std::string key;
                    if (!parse_string(key) || !consume(':') || !skip_value(depth + 1)) {
                        return false;
                    }
                } else if (!skip_value(depth + 1)) {
                    return false;
                }
                if (consume(',')) {
                    continue;
                }
                if (consume(close)) {
                    return true;
                }
                return false;
            }
        }
        if (skip_literal("true") || skip_literal("false") || skip_literal("null")) {
            return true;
        }
        f64 ignored = 0.0;
        return parse_f64(ignored);
    }

    bool parse_metrics(std::vector<TelemetryMetric>& out) {
        if (!consume('[')) {
            return false;
        }
        skip_whitespace();
        if (consume(']')) {
            return true;
        }

        while (true) {
            if (!consume('{')) {
                return false;
            }
            TelemetryMetric metric;
            while (true) {
                std::string key;
                if (!parse_string(key) || !consume(':')) {
                    return false;
                }
                bool ok = true;
                if (key == "name") {
                    ok = parse_string(metric.name);
                } else if (key == "kind") {
                    std::string kind;
                    ok = parse_string(kind);
                    if (ok) {
                        metric.kind = kind == "counter" ? MetricKind::Counter : MetricKind::Gauge;
                    }
                } else if (key == "value") {
                    ok = parse_f64(metric.value);
                } else if (key == "samples") {
                    ok = parse_u64(metric.samples);
                } else {
                    ok = skip_value(1);
                }
                if (!ok) {
                    return false;
                }
                if (consume(',')) {
                    continue;
                }
                if (consume('}')) {
                    break;
                }
                return false;
            }
            out.push_back(std::move(metric));

            if (consume(',')) {
                continue;
            }
            if (consume(']')) {
                return true;
            }
            return false;
        }
    }

    std::string_view text_;
    usize position_ = 0;
};

} // namespace

void NullTelemetrySink::on_snapshot(const TelemetrySnapshot&) {}

Telemetry::Telemetry(std::string session) : session_(std::move(session)) {}

TelemetryMetric* Telemetry::find_metric_locked(std::string_view name) {
    for (TelemetryMetric& metric : metrics_) {
        if (metric.name == name) {
            return &metric;
        }
    }
    return nullptr;
}

void Telemetry::set_frame(f64 frame_ms, f64 cpu_ms, f64 gpu_ms) {
    std::lock_guard lock(mutex_);
    frame_ms_ = frame_ms;
    cpu_ms_ = cpu_ms;
    gpu_ms_ = gpu_ms;
    ++frame_index_;
}

// The process-memory diagnostics bridge writes real used_physical samples here;
// see ProcessMemory.cpp. This setter itself stays a plain gauge assignment so
// default telemetry behavior is unchanged.
void Telemetry::set_cpu_memory_estimate(u64 bytes) {
    std::lock_guard lock(mutex_);
    cpu_memory_bytes_ = bytes;
}

void Telemetry::set_gpu_memory_estimate(u64 bytes) {
    std::lock_guard lock(mutex_);
    gpu_memory_bytes_ = bytes;
}

void Telemetry::set_entity_count(u64 count) {
    std::lock_guard lock(mutex_);
    entity_count_ = count;
}

void Telemetry::set_draw_calls(u64 count) {
    std::lock_guard lock(mutex_);
    draw_calls_ = count;
}

void Telemetry::set_gauge(std::string_view name, f64 value) {
    std::lock_guard lock(mutex_);
    if (TelemetryMetric* metric = find_metric_locked(name)) {
        metric->kind = MetricKind::Gauge;
        metric->value = value;
        metric->samples = 1;
        return;
    }
    metrics_.push_back(TelemetryMetric{std::string(name), MetricKind::Gauge, value, 1});
}

void Telemetry::add_counter(std::string_view name, f64 delta) {
    std::lock_guard lock(mutex_);
    if (TelemetryMetric* metric = find_metric_locked(name)) {
        metric->kind = MetricKind::Counter;
        metric->value += delta;
        ++metric->samples;
        return;
    }
    metrics_.push_back(TelemetryMetric{std::string(name), MetricKind::Counter, delta, 1});
}

void Telemetry::set_counter(std::string_view name, f64 value) {
    std::lock_guard lock(mutex_);
    if (TelemetryMetric* metric = find_metric_locked(name)) {
        metric->kind = MetricKind::Counter;
        metric->value = value;
        metric->samples = 1;
        return;
    }
    metrics_.push_back(TelemetryMetric{std::string(name), MetricKind::Counter, value, 1});
}

TelemetrySnapshot Telemetry::snapshot() const {
    std::lock_guard lock(mutex_);
    TelemetrySnapshot out;
    out.session = session_;
    out.frame_index = frame_index_;
    out.frame_ms = frame_ms_;
    out.cpu_ms = cpu_ms_;
    out.gpu_ms = gpu_ms_;
    out.cpu_memory_bytes = cpu_memory_bytes_;
    out.gpu_memory_bytes = gpu_memory_bytes_;
    out.entity_count = entity_count_;
    out.draw_calls = draw_calls_;
    out.metrics = metrics_;
    std::sort(out.metrics.begin(), out.metrics.end(), [](const TelemetryMetric& left,
                                                         const TelemetryMetric& right) {
        return left.name < right.name;
    });
    return out;
}

TelemetrySnapshot Telemetry::publish() {
    TelemetrySnapshot out = snapshot();
    TelemetrySink* sink = nullptr;
    {
        std::lock_guard lock(mutex_);
        sink = sink_;
    }
    if (sink != nullptr) {
        sink->on_snapshot(out);
    }
    return out;
}

void Telemetry::reset() {
    std::lock_guard lock(mutex_);
    frame_index_ = 0;
    frame_ms_ = 0.0;
    cpu_ms_ = 0.0;
    gpu_ms_ = 0.0;
    cpu_memory_bytes_ = 0;
    gpu_memory_bytes_ = 0;
    entity_count_ = 0;
    draw_calls_ = 0;
    metrics_.clear();
}

void Telemetry::set_sink(TelemetrySink* sink) noexcept {
    std::lock_guard lock(mutex_);
    sink_ = sink;
}

std::string Telemetry::to_json() const {
    return to_json(snapshot());
}

std::string Telemetry::to_json(const TelemetrySnapshot& snapshot) {
    std::vector<TelemetryMetric> metrics = snapshot.metrics;
    std::sort(metrics.begin(), metrics.end(), [](const TelemetryMetric& left,
                                                 const TelemetryMetric& right) {
        return left.name < right.name;
    });

    std::string out;
    out.reserve(256 + metrics.size() * 64);
    out += "{\"schema\":1,\"session\":";
    write_escaped(out, snapshot.session);
    out += std::format(",\"frame_index\":{},\"frame_ms\":{},\"cpu_ms\":{},\"gpu_ms\":{}",
                       snapshot.frame_index,
                       json_number(snapshot.frame_ms),
                       json_number(snapshot.cpu_ms),
                       json_number(snapshot.gpu_ms));
    out += std::format(",\"cpu_memory_bytes\":{},\"gpu_memory_bytes\":{}",
                       snapshot.cpu_memory_bytes,
                       snapshot.gpu_memory_bytes);
    out += std::format(",\"entity_count\":{},\"draw_calls\":{}",
                       snapshot.entity_count,
                       snapshot.draw_calls);
    out += ",\"metrics\":[";
    for (usize index = 0; index < metrics.size(); ++index) {
        if (index > 0) {
            out.push_back(',');
        }
        const TelemetryMetric& metric = metrics[index];
        out += "{\"name\":";
        write_escaped(out, metric.name);
        out += std::format(",\"kind\":\"{}\",\"value\":{},\"samples\":{}}}",
                           metric_kind_name(metric.kind),
                           json_number(metric.value),
                           metric.samples);
    }
    out += "]}";
    return out;
}

bool Telemetry::from_json(std::string_view json, TelemetrySnapshot& out) {
    JsonReader reader(json);
    return reader.parse(out);
}

Telemetry& global_telemetry() {
    static Telemetry instance("whale");
    return instance;
}

} // namespace whale::diagnostics
