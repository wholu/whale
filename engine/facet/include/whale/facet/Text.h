#pragma once

#include "whale/facet/Types.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace whale::facet {

struct TextMetrics {
    Vec2 size{};
    f32 line_height = 0.0f;
    f32 baseline = 0.0f;
};

// The core has no font rasterizer. Hosts inject measurement so layout is
// deterministic in tests and pixel-accurate in the demo (which measures with
// the same baked font atlas it draws with).
class TextMeasurer {
public:
    virtual ~TextMeasurer() = default;

    [[nodiscard]] virtual TextMetrics measure(std::string_view font, f32 size,
                                              std::string_view text) const = 0;
    [[nodiscard]] virtual f32 line_height(std::string_view font, f32 size) const = 0;
};

// Deterministic fallback: monospaced advance, independent of the host. It is
// intentionally conservative (wide glyphs) so wrapping tests are stable.
class MonospaceTextMeasurer final : public TextMeasurer {
public:
    [[nodiscard]] TextMetrics measure(std::string_view font, f32 size,
                                      std::string_view text) const override {
        (void)font;
        const f32 line_height_value = std::max(1.0f, size * 1.25f);
        f32 widest = 0.0f;
        f32 current = 0.0f;
        u32 lines = 1;
        for (char character : text) {
            if (character == '\n') {
                widest = std::max(widest, current);
                current = 0.0f;
                ++lines;
                continue;
            }
            current += advance(character, size);
        }
        widest = std::max(widest, current);
        return {{widest, line_height_value * static_cast<f32>(lines)},
                line_height_value, size * 0.95f};
    }

    [[nodiscard]] f32 line_height(std::string_view font, f32 size) const override {
        (void)font;
        return std::max(1.0f, size * 1.25f);
    }

private:
    [[nodiscard]] static f32 advance(char character, f32 size) {
        if (character == ' ') {
            return size * 0.33f;
        }
        if (character == '\t') {
            return size * 1.32f;
        }
        if (character == 'i' || character == 'l' || character == 'I' || character == '.' ||
            character == ',' || character == '!' || character == '|') {
            return size * 0.32f;
        }
        if (character == 'm' || character == 'w' || character == 'M' || character == 'W') {
            return size * 0.86f;
        }
        return size * 0.58f;
    }
};

struct WrappedText {
    std::vector<std::string> lines;
    Vec2 size{};
};


// last logical character (opt-in process-wide switch, default OFF) ---------

// Whale has no HarfBuzz/UObject runs or per-line direction, so R1 is the last
// non-whitespace code point and R2 is a tiny script classifier; no RTL glyph
// reordering is emulated.
enum class WrappedWhitespaceSide : u8 { None, Left, Right };

struct WrappedLineMetrics {
    WrappedWhitespaceSide side = WrappedWhitespaceSide::None;
    bool last_logical_ltr = true;
    f32 visible_width = 0.0f;
};

namespace detail {

[[nodiscard]] constexpr bool wrapped_is_space(u32 code_point) {
    return code_point == 0x20u || code_point == 0x09u || code_point == 0x0Au ||
           code_point == 0x0Bu || code_point == 0x0Cu || code_point == 0x0Du;
}

// Tiny script classifier: Hebrew, Arabic and Arabic presentation forms are
// RTL; everything else defaults to LTR. No shaping or reordering is done.
[[nodiscard]] constexpr bool wrapped_is_rtl(u32 code_point) {
    return (code_point >= 0x0590u && code_point <= 0x05FFu) ||
           (code_point >= 0x0600u && code_point <= 0x06FFu) ||
           (code_point >= 0xFB1Du && code_point <= 0xFDFFu);
}

// Minimal UTF-8 reader; malformed bytes are treated as single-byte code points
// so a degenerate line can never make the metrics non-finite.
[[nodiscard]] inline u32 wrapped_decode(std::string_view text, usize offset, usize& length) {
    const u8 first = static_cast<u8>(text[offset]);
    if (first < 0x80u) {
        length = 1;
        return first;
    }
    usize count = 0;
    u32 value = 0;
    if ((first & 0xE0u) == 0xC0u) {
        count = 2;
        value = first & 0x1Fu;
    } else if ((first & 0xF0u) == 0xE0u) {
        count = 3;
        value = first & 0x0Fu;
    } else if ((first & 0xF8u) == 0xF0u) {
        count = 4;
        value = first & 0x07u;
    } else {
        length = 1;
        return first;
    }
    if (offset + count > text.size()) {
        length = 1;
        return first;
    }
    for (usize index = 1; index < count; ++index) {
        const u8 byte = static_cast<u8>(text[offset + index]);
        if ((byte & 0xC0u) != 0x80u) {
            length = 1;
            return first;
        }
        value = (value << 6) | (byte & 0x3Fu);
    }
    length = count;
    return value;
}

} // namespace detail

// Pure helper (no counters, no allocation): R1 scans to the last logical
// code point, R2 classifies that code point, R3 is expressed by
// `wrapped_whitespace_uses_full_width`. Layout and painting share this result.
[[nodiscard]] inline WrappedLineMetrics wrapped_line_metrics(std::string_view line,
                                                            f32 measured_width,
                                                            f32 trailing_whitespace_width) {
    WrappedLineMetrics metrics;
    u32 last_logical = 0;
    usize last_logical_end = 0;
    for (usize offset = 0; offset < line.size();) {
        usize length = 1;
        const u32 code_point = detail::wrapped_decode(line, offset, length);
        if (!detail::wrapped_is_space(code_point)) {
            last_logical = code_point;
            last_logical_end = offset + length;
        }
        offset += length;
    }
    const f32 measured = std::isfinite(measured_width) ? std::max(0.0f, measured_width) : 0.0f;
    const f32 trailing =
        std::isfinite(trailing_whitespace_width) ? std::max(0.0f, trailing_whitespace_width) : 0.0f;
    metrics.visible_width = std::max(0.0f, measured - trailing);
    // Empty-vs-nonempty tie-break: with no logical code point there is no block.
    if (last_logical_end == 0) {
        metrics.side = WrappedWhitespaceSide::None;
        metrics.last_logical_ltr = true;
        return metrics;
    }
    metrics.last_logical_ltr = !detail::wrapped_is_rtl(last_logical);
    if (last_logical_end >= line.size()) {
        metrics.side = WrappedWhitespaceSide::None;
        return metrics;
    }
    metrics.side = metrics.last_logical_ltr ? WrappedWhitespaceSide::Right
                                            : WrappedWhitespaceSide::Left;
    return metrics;
}

// R3: full measured width when the whitespace side keeps the anchor, otherwise
// omit the trailing whitespace width. Center alignment is unchanged.
[[nodiscard]] inline bool wrapped_whitespace_uses_full_width(TextAlign align,
                                                            WrappedWhitespaceSide side) {
    if (align == TextAlign::Center) {
        return true;
    }
    return (align == TextAlign::Right && side != WrappedWhitespaceSide::Right) ||
           (align == TextAlign::Left && side == WrappedWhitespaceSide::Right);
}

struct WrappedWhitespaceCounters {
    u64 wrapped_lines_adjusted = 0;
    u64 trailing_spaces_detected = 0;
    u64 rtl_last_logical = 0;
};

namespace detail {

inline bool& wrapped_whitespace_gate_ref() {
    static bool enabled = false;
    return enabled;
}

inline WrappedWhitespaceCounters& wrapped_whitespace_counters_ref() {
    static WrappedWhitespaceCounters counters{};
    return counters;
}

} // namespace detail

inline void set_wrapped_whitespace_gate(bool enabled) {
    detail::wrapped_whitespace_gate_ref() = enabled;
}
[[nodiscard]] inline bool wrapped_whitespace_gate() {
    return detail::wrapped_whitespace_gate_ref();
}
[[nodiscard]] inline WrappedWhitespaceCounters& wrapped_whitespace_counters() {
    return detail::wrapped_whitespace_counters_ref();
}
[[nodiscard]] inline u64 wrapped_lines_adjusted() {
    return detail::wrapped_whitespace_counters_ref().wrapped_lines_adjusted;
}
[[nodiscard]] inline u64 trailing_spaces_detected() {
    return detail::wrapped_whitespace_counters_ref().trailing_spaces_detected;
}
[[nodiscard]] inline u64 rtl_last_logical() {
    return detail::wrapped_whitespace_counters_ref().rtl_last_logical;
}
inline void reset_wrapped_whitespace_counters() { detail::wrapped_whitespace_counters_ref() = {}; }

// Greedy word wrap. Explicit '\n' always starts a new line. Long words are
// broken at the last character that fits. A non-positive width disables wrap.
[[nodiscard]] inline WrappedText wrap_text(const TextMeasurer& measurer, std::string_view font,
                                           f32 size, std::string_view text, f32 max_width,
                                           f32 line_spacing = 1.15f) {
    WrappedText result;
    const f32 line_height = measurer.line_height(font, size) * std::max(0.1f, line_spacing);
    const bool can_wrap = max_width > 0.0f;
    f32 widest = 0.0f;

    std::size_t line_start = 0;
    while (line_start <= text.size()) {
        const std::size_t hard_break = text.find('\n', line_start);
        const std::size_t line_end = hard_break == std::string_view::npos ? text.size() : hard_break;
        const std::string_view paragraph = text.substr(line_start, line_end - line_start);

        if (!can_wrap || paragraph.empty()) {
            result.lines.emplace_back(paragraph);
            widest = std::max(widest, measurer.measure(font, size, paragraph).size.x);
        } else {
            std::size_t cursor = 0;
            while (cursor < paragraph.size()) {
                std::size_t best = cursor;
                std::size_t scan = cursor;
                f32 last_fit_width = 0.0f;
                while (scan < paragraph.size()) {
                    const std::size_t next_space = paragraph.find(' ', scan);
                    const std::size_t token_end =
                        next_space == std::string_view::npos ? paragraph.size() : next_space;
                    const std::string_view candidate =
                        paragraph.substr(cursor, token_end - cursor);
                    const f32 candidate_width = measurer.measure(font, size, candidate).size.x;
                    if (candidate_width > max_width && best == cursor) {
                        // A single token is too long: break by character.
                        std::size_t fit_end = cursor + 1;
                        while (fit_end < token_end) {
                            const f32 width =
                                measurer.measure(font, size, paragraph.substr(cursor, fit_end + 1 - cursor)).size.x;
                            if (width > max_width) {
                                break;
                            }
                            ++fit_end;
                        }
                        best = fit_end;
                        last_fit_width = measurer.measure(font, size, paragraph.substr(cursor, best - cursor)).size.x;
                        break;
                    }
                    if (candidate_width > max_width) {
                        break;
                    }
                    best = token_end;
                    last_fit_width = candidate_width;
                    if (next_space == std::string_view::npos) {
                        break;
                    }
                    scan = next_space + 1;
                }
                if (best == cursor) {
                    best = std::min(paragraph.size(), cursor + 1);
                    last_fit_width = measurer.measure(font, size, paragraph.substr(cursor, best - cursor)).size.x;
                }
                result.lines.emplace_back(paragraph.substr(cursor, best - cursor));
                widest = std::max(widest, last_fit_width);
                cursor = best;
                while (cursor < paragraph.size() && paragraph[cursor] == ' ') {
                    ++cursor;
                }
            }
        }

        if (hard_break == std::string_view::npos) {
            break;
        }
        line_start = hard_break + 1;
    }

    if (result.lines.empty()) {
        result.lines.emplace_back();
    }
    result.size = {widest, line_height * static_cast<f32>(result.lines.size())};
    return result;
}

} // namespace whale::facet
