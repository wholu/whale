#pragma once

// v2 opt-in (OnlineTracingInterface): W3C
// traceparent format/parse. A context is `00-<32 lowercase hex trace id>-<16
// lowercase hex span id>-<2 hex flags>`, exactly 55 chars. Uppercase is
// rejected (not normalized) per W3C. Only the Sampled flag is retained.
//


// (pulled).
// with +; no source copied.

#include "whale/core/Config.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace whale::net {

struct TraceSpanContext {
    std::array<u8, 16> trace_id{};
    std::array<u8, 8> span_id{};
    bool sampled = false;

    [[nodiscard]] bool valid() const noexcept {
        bool any = false;
        for (u8 byte : trace_id) {
            any = any || byte != 0u;
        }
        for (u8 byte : span_id) {
            any = any || byte != 0u;
        }
        return any;
    }
};

[[nodiscard]] inline std::string format_traceparent(const TraceSpanContext& context) {
    if (!context.valid()) {
        return {};
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(55u);
    out += "00-";
    for (u8 byte : context.trace_id) {
        out.push_back(kHex[byte >> 4u]);
        out.push_back(kHex[byte & 0x0Fu]);
    }
    out.push_back('-');
    for (u8 byte : context.span_id) {
        out.push_back(kHex[byte >> 4u]);
        out.push_back(kHex[byte & 0x0Fu]);
    }
    out += context.sampled ? "-01" : "-00";
    return out;
}

[[nodiscard]] inline std::optional<TraceSpanContext> parse_traceparent(std::string_view value) {
    if (value.size() != 55u || value[2] != '-' || value[35] != '-' || value[52] != '-' ||
        value.substr(0u, 2u) != "00") {
        return std::nullopt;
    }
    const auto hex_value = [](char c) -> int {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
        }
        return -1; // uppercase and non-hex rejected
    };
    const auto parse_field = [&](std::string_view field, u8* out, usize count) {
        for (usize i = 0; i < count; ++i) {
            const int hi = hex_value(field[i * 2u]);
            const int lo = hex_value(field[i * 2u + 1u]);
            if (hi < 0 || lo < 0) {
                return false;
            }
            out[i] = static_cast<u8>((hi << 4) | lo);
        }
        return true;
    };
    TraceSpanContext context;
    if (!parse_field(value.substr(3u, 32u), context.trace_id.data(), 16u) ||
        !parse_field(value.substr(36u, 16u), context.span_id.data(), 8u)) {
        return std::nullopt;
    }
    const int flags_hi = hex_value(value[53]);
    const int flags_lo = hex_value(value[54]);
    if (flags_hi < 0 || flags_lo < 0) {
        return std::nullopt;
    }
    const u8 flags = static_cast<u8>((flags_hi << 4) | flags_lo);
    context.sampled = (flags & 0x01u) != 0u; // drop every other bit
    if (!context.valid()) {
        return std::nullopt;
    }
    return context;
}

} // namespace whale::net
