#pragma once

#include "whale/core/Config.h"

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace whale::core::json {

// JSON text scanning shared by the engine's JSON readers.
//
// The `game` and `automation` modules each carried their own copy of these three
// routines - `append_utf8`, a four-hex-digit escape reader and the JSON string
// scanner - and the copies had drifted: the `automation` one rejects a lone low
// surrogate, the `game` one accepts it and emits it as a code point. Merging them
// here keeps both behaviours selectable at the call site instead of forcing one
// engine's policy on the other, and keeps the two scanners from drifting further.
//
// Both call sites pass their own failure reporter, so each module keeps its own
// error wording and its own "record the first failure" rule. Nothing in this
// header decides what an error message says.

// Appends `code_point` to `out` as UTF-8. A lone surrogate is encoded as a
// three-byte sequence; whether that is legal is the caller's decision (see
// reject_lone_low_surrogate below), because Whale's own JSON policy and the
// module's existing policy differ.
inline void append_utf8(std::string& out, u32 code_point) {
    if (code_point <= 0x7Fu) {
        out.push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (code_point >> 6)));
        out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
    } else if (code_point <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (code_point >> 12)));
        out.push_back(static_cast<char>(0x80u | ((code_point >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (code_point >> 18)));
        out.push_back(static_cast<char>(0x80u | ((code_point >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((code_point >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
    }
}

// Reads exactly four hex digits from `text` at `offset`, advancing `offset` past
// them. Returns false after calling `fail` when fewer than four characters remain
// or a character is not a hex digit; `offset` is left past whatever was consumed
// so a caller's reported byte position matches the byte it failed on.
inline bool scan_hex4(std::string_view text, usize& offset, u32& value,
                      const std::function<void(std::string_view)>& fail) {
    if (offset + 4 > text.size()) {
        fail("truncated unicode escape");
        return false;
    }
    value = 0;
    for (int digit = 0; digit < 4; ++digit) {
        const char character = text[offset++];
        u32 nibble = 0;
        if (character >= '0' && character <= '9') {
            nibble = static_cast<u32>(character - '0');
        } else if (character >= 'a' && character <= 'f') {
            nibble = static_cast<u32>(character - 'a' + 10);
        } else if (character >= 'A' && character <= 'F') {
            nibble = static_cast<u32>(character - 'A' + 10);
        } else {
            fail("invalid unicode escape");
            return false;
        }
        value = (value << 4u) | nibble;
    }
    return true;
}

// Scans the JSON string starting at `offset` (which must name the opening quote)
// into `out`, advancing `offset` past the closing quote. Returns false after
// calling `fail` on any malformed input.
//
// `reject_lone_low_surrogate` decides the one place the two callers' policies
// genuinely differ: a `\uDC00`-`\uDFFF` escape that does not follow a high
// surrogate. When true it is rejected, as JSON requires; when false it is encoded
// as a code point, which is what the `game` reader has always done.
inline bool scan_string(std::string_view text, usize& offset, std::string& out,
                        const std::function<void(std::string_view)>& fail,
                        bool reject_lone_low_surrogate) {
    if (offset >= text.size() || text[offset] != '"') {
        fail("expected a JSON string");
        return false;
    }
    ++offset;
    out.clear();
    while (offset < text.size()) {
        const char character = text[offset++];
        if (character == '"') {
            return true;
        }
        if (static_cast<unsigned char>(character) < 0x20u) {
            fail("control character in JSON string");
            return false;
        }
        if (character != '\\') {
            out.push_back(character);
            continue;
        }
        if (offset >= text.size()) {
            fail("truncated unicode escape");
            return false;
        }
        const char escape = text[offset++];
        switch (escape) {
        case '"':
        case '\\':
        case '/':
            out.push_back(escape);
            break;
        case 'b':
            out.push_back('\b');
            break;
        case 'f':
            out.push_back('\f');
            break;
        case 'n':
            out.push_back('\n');
            break;
        case 'r':
            out.push_back('\r');
            break;
        case 't':
            out.push_back('\t');
            break;
        case 'u': {
            u32 first = 0;
            if (!scan_hex4(text, offset, first, fail)) {
                return false;
            }
            u32 code_point = first;
            if (first >= 0xD800u && first <= 0xDBFFu) {
                if (offset + 2 > text.size() || text[offset] != '\\' || text[offset + 1] != 'u') {
                    fail("missing low surrogate in JSON string");
                    return false;
                }
                offset += 2;
                u32 second = 0;
                if (!scan_hex4(text, offset, second, fail)) {
                    return false;
                }
                if (second < 0xDC00u || second > 0xDFFFu) {
                    fail("invalid low surrogate in JSON string");
                    return false;
                }
                code_point = 0x10000u + ((first - 0xD800u) << 10u) + (second - 0xDC00u);
            } else if (reject_lone_low_surrogate && first >= 0xDC00u && first <= 0xDFFFu) {
                fail("unexpected low surrogate in JSON string");
                return false;
            }
            append_utf8(out, code_point);
            break;
        }
        default:
            fail("invalid JSON escape");
            return false;
        }
    }
    fail("unterminated JSON string");
    return false;
}

} // namespace whale::core::json