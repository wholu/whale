#include "whale/game/SaveIo.h"

#include "whale/core/AtomicFile.h"

#include <atomic>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// (localization UTF-8 default,

// for JSON save slots; no code was copied.
//
// (artifact download manager:
// replace the two-step `.old` swap with one replacing rename
// Whale already ships the atomic-replace seam
// `whale::core::replace_file_atomic()`, so this port reuses it instead of
// introducing a second swap. The Windows long-path portion of that CL is
// already covered by an earlier Whale port (AtomicFile, dc174244b4c37e) and is
// deliberately NOT re-ported here. No host opt-in: the change is at the single
// choke point used by all four live callers.

namespace whale::game::save_io {
namespace {

constexpr std::string_view kUtf8Bom = "\xEF\xBB\xBF";
constexpr std::string_view kUtf16LeBom = "\xFF\xFE";
constexpr std::string_view kUtf16BeBom = "\xFE\xFF";

[[nodiscard]] std::filesystem::path with_suffix(const std::filesystem::path& path, const char* suffix) {
    std::filesystem::path result = path;
    result += suffix;
    return result;
}

[[nodiscard]] std::string_view strip_utf8_bom(std::string_view text) {
    return text.starts_with(kUtf8Bom) ? text.substr(kUtf8Bom.size()) : text;
}

// Appends one Unicode scalar value as UTF-8. Rejects surrogates and out-of-range
// code points, so a malformed pair can never leak into a save document.
[[nodiscard]] bool append_utf8(std::string& out, u32 code_point) {
    if (code_point > 0x10FFFFu || (code_point >= 0xD800u && code_point <= 0xDFFFu)) {
        return false;
    }
    if (code_point <= 0x7Fu) {
        out.push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (code_point >> 6u)));
        out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
    } else if (code_point <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (code_point >> 12u)));
        out.push_back(static_cast<char>(0x80u | ((code_point >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (code_point >> 18u)));
        out.push_back(static_cast<char>(0x80u | ((code_point >> 12u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((code_point >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
    }
    return true;
}

// Decodes strict UTF-8 into UTF-16 code units, emitting surrogate pairs for
// non-BMP scalars. Overlong forms and stray continuation bytes are rejected.
[[nodiscard]] bool decode_utf8(std::string_view text, std::vector<u16>& out) {
    out.clear();
    usize index = 0;
    while (index < text.size()) {
        const u8 lead = static_cast<u8>(text[index]);
        u32 code_point = 0;
        usize trailing = 0;
        if (lead < 0x80u) {
            code_point = lead;
        } else if ((lead & 0xE0u) == 0xC0u) {
            code_point = lead & 0x1Fu;
            trailing = 1;
        } else if ((lead & 0xF0u) == 0xE0u) {
            code_point = lead & 0x0Fu;
            trailing = 2;
        } else if ((lead & 0xF8u) == 0xF0u) {
            code_point = lead & 0x07u;
            trailing = 3;
        } else {
            return false;
        }
        if (trailing + index >= text.size()) {
            return false;
        }
        for (usize step = 1; step <= trailing; ++step) {
            const u8 continuation = static_cast<u8>(text[index + step]);
            if ((continuation & 0xC0u) != 0x80u) {
                return false;
            }
            code_point = (code_point << 6u) | (continuation & 0x3Fu);
        }
        if ((trailing == 1 && code_point < 0x80u) || (trailing == 2 && code_point < 0x800u) ||
            (trailing == 3 && code_point < 0x10000u)) {
            return false;
        }
        if (code_point > 0x10FFFFu || (code_point >= 0xD800u && code_point <= 0xDFFFu)) {
            return false;
        }
        index += trailing + 1u;
        if (code_point <= 0xFFFFu) {
            out.push_back(static_cast<u16>(code_point));
        } else {
            const u32 offset = code_point - 0x10000u;
            out.push_back(static_cast<u16>(0xD800u + (offset >> 10u)));
            out.push_back(static_cast<u16>(0xDC00u + (offset & 0x3FFu)));
        }
    }
    return true;
}

[[nodiscard]] std::string encode_utf16(const std::vector<u16>& units, bool big_endian) {
    std::string bytes;
    bytes.reserve(units.size() * 2u + 2u);
    if (big_endian) {
        bytes.append(kUtf16BeBom);
    } else {
        bytes.append(kUtf16LeBom);
    }
    for (const u16 unit : units) {
        const char high = static_cast<char>(unit >> 8u);
        const char low = static_cast<char>(unit & 0xFFu);
        if (big_endian) {
            bytes.push_back(high);
            bytes.push_back(low);
        } else {
            bytes.push_back(low);
            bytes.push_back(high);
        }
    }
    return bytes;
}

// Decodes UTF-16 code units (BOM already removed) to UTF-8 bytes.
[[nodiscard]] bool decode_utf16(std::string_view bytes, bool big_endian, std::string& out) {
    out.clear();
    if (bytes.size() % 2u != 0u) {
        return false;
    }
    out.reserve(bytes.size());
    const auto unit_at = [big_endian](std::string_view data, usize offset) {
        const u8 first = static_cast<u8>(data[offset]);
        const u8 second = static_cast<u8>(data[offset + 1u]);
        return big_endian ? static_cast<u16>((first << 8u) | second)
                          : static_cast<u16>((second << 8u) | first);
    };
    usize offset = 0;
    while (offset + 1u < bytes.size()) {
        const u16 unit = unit_at(bytes, offset);
        offset += 2u;
        u32 code_point = unit;
        if (unit >= 0xD800u && unit <= 0xDBFFu) {
            if (offset + 1u >= bytes.size()) {
                return false; // high surrogate with no low surrogate
            }
            const u16 low = unit_at(bytes, offset);
            if (low < 0xDC00u || low > 0xDFFFu) {
                return false;
            }
            offset += 2u;
            code_point = 0x10000u + ((static_cast<u32>(unit) - 0xD800u) << 10u) +
                         (static_cast<u32>(low) - 0xDC00u);
        } else if (unit >= 0xDC00u && unit <= 0xDFFFu) {
            return false; // unpaired low surrogate
        }
        if (!append_utf8(out, code_point)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool write_text_file(const std::filesystem::path& path, std::string_view text,
                                    std::string* error) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot write '" + path.string() + "'";
        }
        return false;
    }
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    file.flush();
    if (!file.good()) {
        if (error != nullptr) {
            *error = "write failed for '" + path.string() + "'";
        }
        return false;
    }
    // Closing flushes the C++ buffer; the rename below orders the visibility of
    // the complete temporary file for other readers.
    file.close();
    if (!file.good()) {
        if (error != nullptr) {
            *error = "close failed for '" + path.string() + "'";
        }
        return false;
    }
    return true;
}

std::atomic<u64> g_publish_attempts{0};
std::atomic<u64> g_publish_failures{0};
std::atomic<u64> g_sidecar_writes{0};
std::atomic<u64> g_target_in_use{0};
std::atomic<ReplaceFunction> g_replace_function{nullptr};
std::atomic<SidecarObserver> g_sidecar_observer{nullptr};

void bump(std::atomic<u64>& counter) noexcept {
    counter.fetch_add(1u, std::memory_order_relaxed);
}

// RAW bytes, not read_text(): a UTF-16 slot's `.bak` must stay byte-identical.
[[nodiscard]] bool read_raw_bytes(const std::filesystem::path& path, std::string& out) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return !file.bad();
}

// The one Primary publish seam. Production always uses Whale's existing
// replace-in-place primitive; the hook only substitutes an observer/injector.
[[nodiscard]] bool publish(const std::filesystem::path& temporary,
                           const std::filesystem::path& destination, std::string* error) {
    const ReplaceFunction hook = g_replace_function.load(std::memory_order_relaxed);
    return hook != nullptr ? hook(temporary, destination, error)
                           : whale::core::replace_file_atomic(temporary, destination, error);
}

#if defined(_WIN32)
// ERROR_ACCESS_DENIED (and its sharing/lock siblings) on an EXISTING target is
// the held-open case: no replacing rename can succeed while another handle owns
// it. The probe is made before any temp/backup write so a refusal leaves every
// file byte-identical. Full share mirrors what the replacing rename needs, so

[[nodiscard]] bool windows_target_in_use(const std::filesystem::path& target) noexcept {
    std::error_code code;
    if (!std::filesystem::exists(target, code) || code) {
        return false;
    }
    HANDLE handle = ::CreateFileW(target.c_str(), GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
        ::CloseHandle(handle);
        return false;
    }
    const DWORD error = ::GetLastError();
    return error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION ||
           error == ERROR_LOCK_VIOLATION;
}

// `replace_file_atomic` reports Win32 failures as "failed to replace <p> (error N)".
// Parsing that additive suffix classifies races the preflight probe cannot see.
[[nodiscard]] bool replace_error_is_target_in_use(const std::string& error) noexcept {
    const std::string_view text(error);
    // Do not misclassify a temp flush/open failure, which carries the same
    // "(error N)" suffix but says nothing about the destination.
    if (!text.starts_with("failed to replace ")) {
        return false;
    }
    const usize marker = text.rfind("(error ");
    if (marker == std::string_view::npos) {
        return false;
    }
    u64 value = 0;
    usize index = marker + 7u;
    for (; index < text.size() && text[index] >= '0' && text[index] <= '9'; ++index) {
        value = value * 10u + static_cast<u64>(text[index] - '0');
    }
    if (index == marker + 7u) {
        return false;
    }
    return value == ERROR_ACCESS_DENIED || value == ERROR_SHARING_VIOLATION ||
           value == ERROR_LOCK_VIOLATION;
}
#endif

[[nodiscard]] bool target_in_use(const std::filesystem::path& target,
                                 const std::string& replace_error) noexcept {
#if defined(_WIN32)
    return windows_target_in_use(target) || replace_error_is_target_in_use(replace_error);
#else
    (void)target;
    (void)replace_error;
    return false;
#endif
}

} // namespace

std::filesystem::path temporary_path(const std::filesystem::path& path) {
    return with_suffix(path, ".tmp");
}

std::filesystem::path backup_path(const std::filesystem::path& path) {
    return with_suffix(path, ".bak");
}

std::filesystem::path corrupt_path(const std::filesystem::path& path) {
    return with_suffix(path, ".corrupt");
}

TextEncoding encoding_for_destination(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        std::error_code code;
        const auto status = std::filesystem::status(path, code);
        const bool missing = status.type() == std::filesystem::file_type::not_found;
        // Some standard libraries attach ENOENT here, others only report the
        // file type. A missing destination is a fresh UTF-8 file; everything
        // else (including a status error) is unreadable and must not convert.
        if (missing) {
            code.clear();
        }
        return (!missing || static_cast<bool>(code)) ? TextEncoding::Utf16LE
                                                     : TextEncoding::Utf8NoBom;
    }

    char header[3] = {};
    file.read(header, static_cast<std::streamsize>(sizeof(header)));
    if (file.bad()) {
        return TextEncoding::Utf16LE;
    }
    const auto count = file.gcount();
    const std::string_view bytes(header, count > 0 ? static_cast<usize>(count) : 0u);
    if (bytes.size() >= 2u) {
        if (bytes.substr(0u, 2u) == kUtf16LeBom) {
            return TextEncoding::Utf16LE;
        }
        if (bytes.substr(0u, 2u) == kUtf16BeBom) {
            return TextEncoding::Utf16BE;
        }
    }
    // A UTF-8 BOM is normalized away on write; short/no BOM means plain UTF-8.
    return TextEncoding::Utf8NoBom;
}

bool read_text(const std::filesystem::path& path, std::string& out, std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open '" + path.string() + "'";
        }
        return false;
    }
    std::error_code code;
    const auto size = std::filesystem::file_size(path, code);
    out.clear();
    if (!code) {
        out.reserve(static_cast<std::size_t>(size));
    }
    out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    if (!file.good() && !file.eof()) {
        if (error != nullptr) {
            *error = "read failed for '" + path.string() + "'";
        }
        return false;
    }

    // A BOM is an encoding declaration, not document text. Decode UTF-16 to
    // the UTF-8 bytes the JSON parser expects; short/other files pass through.
    const std::string_view encoded = out;
    if (encoded.starts_with(kUtf16LeBom) || encoded.starts_with(kUtf16BeBom)) {
        const bool big_endian = encoded.starts_with(kUtf16BeBom);
        std::string decoded;
        bool ok = false;
        try {
            ok = decode_utf16(encoded.substr(2u), big_endian, decoded);
        } catch (...) {
            ok = false;
        }
        if (!ok) {
            out.clear();
            if (error != nullptr) {
                *error = std::string("invalid UTF-16") + (big_endian ? "BE" : "LE") + " in '" +
                         path.string() + "'";
            }
            return false;
        }
        out = std::move(decoded);
    } else if (encoded.starts_with(kUtf8Bom)) {
        out.erase(0u, kUtf8Bom.size());
    }
    return true;
}

bool write_atomic(const std::filesystem::path& path, std::string_view text, std::string* error,
                   bool keep_backup) {
    return write_atomic(path, text, encoding_for_destination(path), error, keep_backup);
}

bool write_atomic(const std::filesystem::path& path, std::string_view text, TextEncoding encoding,
                   std::string* error, bool keep_backup) {
    // The caller's text is UTF-8; the on-disk encoding belongs to the payload,
    // never to the temporary file name.
    std::string encoded;
    std::string_view payload = strip_utf8_bom(text);
    switch (encoding) {
    case TextEncoding::Utf8NoBom:
        break;
    case TextEncoding::Utf16LE:
    case TextEncoding::Utf16BE: {
        std::vector<u16> units;
        if (!decode_utf8(payload, units)) {
            if (error != nullptr) {
                *error = "invalid UTF-8 in text for '" + path.string() + "'";
            }
            return false;
        }
        encoded = encode_utf16(units, encoding == TextEncoding::Utf16BE);
        payload = encoded;
        break;
    }
    default:
        if (error != nullptr) {
            *error = "unknown text encoding for '" + path.string() + "'";
        }
        return false;
    }

    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty()) {
        std::error_code code;
        std::filesystem::create_directories(parent, code);
        if (code) {
            if (error != nullptr) {
                *error = "cannot create '" + parent.string() + "': " + code.message();
            }
            return false;
        }
    }

    // A held-open Windows target is refused BEFORE any file is touched, so the
    // primary, the previous backup and any stale temp stay byte-identical.
#if defined(_WIN32)
    if (windows_target_in_use(path)) {
        bump(g_target_in_use);
        if (error != nullptr) {
            *error = "target_in_use: '" + path.string() + "' is open or locked";
        }
        return false;
    }
#endif

    // Pre-copy the old document into memory. It is committed to `.bak` only

    // bytes are captured here because publishing destroys the primary's name.
    std::string previous;
    bool has_previous = false;
    if (keep_backup) {
        std::error_code code;
        if (std::filesystem::exists(path, code) && !code && read_raw_bytes(path, previous)) {
            has_previous = true;
        }
    }

    const std::filesystem::path temporary = temporary_path(path);
    // `trunc` overwrites a stale `.tmp` left by a previous process: a temp is
    // never a valid target. Remember its old bytes so a refused publish can
    // leave it exactly as it was instead of substituting a half-written save.
    std::string previous_temp;
    bool had_previous_temp = false;
    {
        std::error_code code;
        if (std::filesystem::exists(temporary, code) && !code &&
            read_raw_bytes(temporary, previous_temp)) {
            had_previous_temp = true;
        }
    }
    if (!write_text_file(temporary, payload, error)) {
        return false;
    }

    bump(g_publish_attempts);
    std::string replace_error;
    if (!publish(temporary, path, &replace_error)) {
        bump(g_publish_failures);
        std::string failure = replace_error.empty() ? "failed to publish '" + path.string() + "'"
                                                    : std::move(replace_error);
        if (target_in_use(path, failure)) {
            bump(g_target_in_use);
            failure = "target_in_use: " + failure;
        }
        if (error != nullptr) {
            *error = std::move(failure);
        }
        // The primary was never vacated, so there is no primary rollback. Keep
        // the temp file itself (never delete it); if it held stale bytes from a
        // previous process, put those exact bytes back so nothing changed.
        if (had_previous_temp) {
            std::string restore_error;
            (void)write_text_file(temporary, previous_temp, &restore_error);
        }
        return false;
    }

    // Sidecar LAST: the `.bak` is committed only after the primary publish
    // succeeds, from the snapshot taken above. Final bytes are unchanged; the
    // temp is reused as the staging file so the backup stays atomic too.
    if (has_previous) {
        const std::filesystem::path backup = backup_path(path);
        std::string backup_error;
        const bool backed_up =
            write_text_file(temporary, previous, &backup_error) &&
            whale::core::replace_file_atomic(temporary, backup, &backup_error);
        if (backed_up) {
            bump(g_sidecar_writes);
            const SidecarObserver observer = g_sidecar_observer.load(std::memory_order_relaxed);
            if (observer != nullptr) {
                observer(backup);
            }
        } else if (error != nullptr) {
            // The primary is already valid; a stale backup is only a warning.
            *error = "primary saved but backup refresh failed: " + backup_error;
        }
    }
    return true;
}

void set_replace_function(ReplaceFunction function) noexcept {
    g_replace_function.store(function, std::memory_order_relaxed);
}

void set_sidecar_observer(SidecarObserver observer) noexcept {
    g_sidecar_observer.store(observer, std::memory_order_relaxed);
}

AtomicReplaceStats atomic_replace_stats() noexcept {
    AtomicReplaceStats stats;
    stats.publish_attempts = g_publish_attempts.load(std::memory_order_relaxed);
    stats.publish_failures = g_publish_failures.load(std::memory_order_relaxed);
    stats.sidecar_writes = g_sidecar_writes.load(std::memory_order_relaxed);
    stats.target_in_use = g_target_in_use.load(std::memory_order_relaxed);
    return stats;
}

void reset_atomic_replace_stats() noexcept {
    g_publish_attempts.store(0u, std::memory_order_relaxed);
    g_publish_failures.store(0u, std::memory_order_relaxed);
    g_sidecar_writes.store(0u, std::memory_order_relaxed);
    g_target_in_use.store(0u, std::memory_order_relaxed);
}

} // namespace whale::game::save_io
