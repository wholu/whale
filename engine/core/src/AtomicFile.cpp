#include "whale/core/AtomicFile.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <fstream>
#include <random>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace whale::core {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] unsigned long process_id() noexcept {
#if defined(_WIN32)
    return ::GetCurrentProcessId();
#else
    return static_cast<unsigned long>(::getpid());
#endif
}

// Opt-in switch backing set_long_path_prefix_enabled / long_path_prefix_enabled. Default off so
// no existing caller's path resolution changes until a host explicitly enables the new rules.
std::atomic<bool> g_long_path_prefix_enabled{false};

} // namespace

void set_long_path_prefix_enabled(bool enabled) noexcept {
    g_long_path_prefix_enabled.store(enabled, std::memory_order_relaxed);
}

bool long_path_prefix_enabled() noexcept {
    return g_long_path_prefix_enabled.load(std::memory_order_relaxed);
}

std::filesystem::path extended_path(const std::filesystem::path& path) {
#if defined(_WIN32)
    const std::wstring native = path.wstring();
    if (native.rfind(L"\\\\?\\", 0) == 0 || native.rfind(L"\\\\.\\", 0) == 0) {
        return path;
    }
    const std::filesystem::path absolute =
        path.is_absolute() ? path : std::filesystem::absolute(path);
    // Only use the extended form when the path can approach MAX_PATH. Prefixing every short path
    // changed Win32/STL behaviour for normal saves; keep those on the original path.
    std::wstring text = absolute.wstring();
    if (text.size() < 230) {
        return path;
    }
    std::replace(text.begin(), text.end(), L'/', L'\\');
    if (text.rfind(L"\\\\", 0) == 0) {
        return std::filesystem::path(std::wstring(L"\\\\?\\UNC\\") + text.substr(2));
    }
    return std::filesystem::path(std::wstring(L"\\\\?\\") + text);
#else
    return path;
#endif
}

namespace {

// (long-path prefix for 248-259-character

// than copied. The extended prefix stops Win32 from trimming trailing dots/spaces, so paths that
// rely on that trimming must stay on the classic form.
#if defined(_WIN32)
[[nodiscard]] bool has_trailing_dot_or_space(const std::wstring& text) noexcept {
    usize start = 0;
    while (start <= text.size()) {
        const usize separator = text.find_first_of(L"\\/", start);
        const usize stop = (separator == std::wstring::npos) ? text.size() : separator;
        if (stop > start) {
            const wchar_t last = text[stop - 1u];
            if (last == L'.' || last == L' ') {
                return true;
            }
        }
        if (separator == std::wstring::npos) {
            break;
        }
        start = separator + 1u;
    }
    return false;
}
#endif

} // namespace

std::filesystem::path extended_path(const std::filesystem::path& path, bool is_filename) {
#if defined(_WIN32)
    const std::wstring native = path.wstring();
    if (native.rfind(L"\\\\?\\", 0) == 0 || native.rfind(L"\\\\.\\", 0) == 0) {
        return path;
    }
    const std::filesystem::path absolute =
        path.is_absolute() ? path : std::filesystem::absolute(path);
    std::wstring text = absolute.wstring();

    constexpr usize kFileThreshold = 260;
    constexpr usize kDirectoryThreshold = 248; // MAX_PATH - 12
    const usize threshold = is_filename ? kFileThreshold : kDirectoryThreshold;
    if (text.size() < threshold) {
        return path;
    }
    if (!is_filename && text.size() < kFileThreshold) {
        // A directory in [248, 259] is prefixed only when the caller's path carries a drive or is
        // UNC. Prefixing a root-relative path with `\\?\` would silently change which drive it
        // names, because the prefix form has no concept of the current drive.
        if (!path.has_root_name()) {
            return path;
        }
    }
    if (has_trailing_dot_or_space(text)) {
        return path;
    }

    std::replace(text.begin(), text.end(), L'/', L'\\');
    if (text.rfind(L"\\\\", 0) == 0) {
        return std::filesystem::path(std::wstring(L"\\\\?\\UNC\\") + text.substr(2));
    }
    return std::filesystem::path(std::wstring(L"\\\\?\\") + text);
#else
    (void)is_filename;
    return path;
#endif
}

namespace {

// The one place writers resolve a path: with the opt-in off this is exactly the historical
// `extended_path(path)`, so every disabled caller is byte-for-byte unchanged. `is_filename`
// selects the file/directory rule set only once the opt-in is on.
[[nodiscard]] std::filesystem::path resolved_extended_path(const std::filesystem::path& path,
                                                           bool is_filename) {
    return long_path_prefix_enabled() ? extended_path(path, is_filename) : extended_path(path);
}

// A per-process random token makes the temporary name unique across hosts that share a network
// volume; pid + counter alone can collide between machines (both may be pid 1234, counter 0).
[[nodiscard]] u64 temporary_token() noexcept {
    static const u64 token = [] {
        std::random_device device;
        u64 value = (static_cast<u64>(device()) << 32u) ^ static_cast<u64>(device());
        value ^= static_cast<u64>(process_id()) << 16u;
        value ^= static_cast<u64>(std::chrono::steady_clock::now().time_since_epoch().count());
        return value != 0 ? value : 1;
    }();
    return token;
}

[[nodiscard]] std::string hex_u64(u64 value) {
    constexpr char kDigits[] = "0123456789abcdef";
    std::string text(16, '0');
    for (usize index = 0; index < 16; ++index) {
        text[15 - index] = kDigits[(value >> (index * 4u)) & 0xFu];
    }
    return text;
}

// Removes the temporary on every early return, including an exception from the file stream.
struct TempGuard {
    std::filesystem::path path;
    bool armed = true;

    explicit TempGuard(std::filesystem::path temporary) : path(std::move(temporary)) {}
    ~TempGuard() {
        if (armed) {
            std::error_code ignored;
            std::filesystem::remove(resolved_extended_path(path, /*is_filename=*/true), ignored);
        }
    }
    TempGuard(const TempGuard&) = delete;
    TempGuard& operator=(const TempGuard&) = delete;
    void release() noexcept { armed = false; }
};

} // namespace

std::filesystem::path unique_sibling_path(const std::filesystem::path& destination) {
    static std::atomic<u64> counter{0};
    const u64 token =
        temporary_token() ^ counter.fetch_add(1, std::memory_order_relaxed);
    std::filesystem::path path = destination;
    path += ".whaletmp" + hex_u64(token);
    return path;
}

bool is_atomic_temp(const std::filesystem::path& path) {
    // Match both the current suffix and the legacy `<name>.tmp` siblings. Compare the full file
    // name because `path.extension()` of `a.whaletmp<token>` is not `.whaletmp`.
    const std::string name = path.filename().string();
    return name.find(".whaletmp") != std::string::npos || path.extension() == ".tmp";
}

bool replace_file_atomic(const std::filesystem::path& temporary,
                         const std::filesystem::path& destination, std::string* error,
                         bool durable) {
#if defined(_WIN32)
    // Flush the temp file's data before the metadata rename; MoveFileExW with WRITE_THROUGH then
    // makes the replacement durable and atomic with respect to a crash. A non-durable publish
    // skips both: the rename alone still swaps the name in one step, so readers never see a
    // partial file.
    // Both operands are files, so the 260-character file threshold applies when opted in.
    const std::filesystem::path temporary_extended =
        resolved_extended_path(temporary, /*is_filename=*/true);
    const std::filesystem::path destination_extended =
        resolved_extended_path(destination, /*is_filename=*/true);
    if (durable) {
        HANDLE handle = ::CreateFileW(temporary_extended.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            set_error(error, "failed to open " + temporary.string() + " for flush (error " +
                                 std::to_string(GetLastError()) + ")");
            return false;
        }
        const BOOL flushed = ::FlushFileBuffers(handle);
        const DWORD flush_error = flushed ? ERROR_SUCCESS : ::GetLastError();
        ::CloseHandle(handle);
        if (!flushed && flush_error != ERROR_INVALID_FUNCTION && flush_error != ERROR_NOT_SUPPORTED) {
            set_error(error, "failed to flush " + temporary.string() + " (error " +
                                 std::to_string(flush_error) + ")");
            return false;
        }
    }
    const DWORD move_flags = durable ? (MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
                                     : MOVEFILE_REPLACE_EXISTING;
    if (::MoveFileExW(temporary_extended.c_str(), destination_extended.c_str(), move_flags) == 0) {
        const DWORD move_error = ::GetLastError();
        // Some SMB/NAS shares reject write-through; still publish atomically, just without the
        // durability guarantee rather than turning every save into an error.
        if ((move_error == ERROR_INVALID_FUNCTION || move_error == ERROR_NOT_SUPPORTED) &&
            ::MoveFileExW(temporary_extended.c_str(), destination_extended.c_str(),
                          MOVEFILE_REPLACE_EXISTING) != 0) {
            return true;
        }
        set_error(error, "failed to replace " + destination.string() + " (error " +
                             std::to_string(move_error) + ")");
        return false;
    }
    return true;
#else
    if (durable) {
        const int descriptor = ::open(temporary.c_str(), O_WRONLY);
        if (descriptor < 0) {
            set_error(error, "failed to open " + temporary.string() + " for fsync");
            return false;
        }
        const int synced = ::fsync(descriptor);
        ::close(descriptor);
        if (synced != 0) {
            set_error(error, "failed to fsync " + temporary.string());
            return false;
        }
    }
    std::error_code code;
    std::filesystem::rename(temporary, destination, code);
    if (code) {
        set_error(error, "failed to replace " + destination.string() + ": " + code.message());
        return false;
    }
    // Make the rename durable as well; a crash after the rename but before the directory entry is
    // flushed can otherwise lose the new name. Some filesystems reject fsync on a directory with
    // EINVAL/ENOTSUP, which means there is no directory entry to flush rather than a lost rename.
    if (!durable) {
        return true;
    }
    const std::filesystem::path parent = destination.parent_path();
    const char* directory = parent.empty() ? "." : parent.c_str();
    const int directory_descriptor = ::open(directory, O_RDONLY);
    if (directory_descriptor < 0) {
        set_error(error, "failed to open " + std::string(directory) + " for fsync");
        return false;
    }
    errno = 0;
    const int directory_synced = ::fsync(directory_descriptor);
    const int directory_error = errno;
    ::close(directory_descriptor);
    if (directory_synced != 0 && directory_error != EINVAL && directory_error != ENOTSUP) {
        set_error(error, "failed to fsync " + std::string(directory) + ": " +
                             std::system_category().message(directory_error));
        return false;
    }
    return true;
#endif
}

bool write_file_atomic(const std::filesystem::path& path, std::span<const u8> bytes,
                       std::string* error, bool durable) {
    std::error_code code;
    if (path.has_parent_path()) {
        // Parent is a directory: 248-character threshold when opted in.
        std::filesystem::create_directories(
            resolved_extended_path(path.parent_path(), /*is_filename=*/false), code);
        if (code) {
            set_error(error, "failed to create " + path.parent_path().string() + ": " +
                                 code.message());
            return false;
        }
    }
    const std::filesystem::path temporary = unique_sibling_path(path);
    TempGuard guard(temporary);
    {
        // The temporary is a file: 260-character threshold when opted in.
        std::ofstream file(resolved_extended_path(temporary, /*is_filename=*/true),
                           std::ios::binary | std::ios::trunc);
        if (!file) {
            set_error(error, "failed to open " + temporary.string());
            return false;
        }
        if (!bytes.empty()) {
            file.write(reinterpret_cast<const char*>(bytes.data()),
                       static_cast<std::streamsize>(bytes.size()));
        }
        // close() also flushes buffers; on a network volume it can fail after a successful
        // flush(), so check the stream again and never publish an unflushed file.
        file.close();
        if (!file) {
            set_error(error, "failed to write " + temporary.string());
            return false;
        }
    }
    if (!replace_file_atomic(temporary, path, error, durable)) {
        return false;
    }
    guard.release();
    return true;
}

bool write_file_atomic(const std::filesystem::path& path,
                       const std::function<bool(std::ofstream&)>& write, std::string* error,
                       bool durable) {
    std::error_code code;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(
            resolved_extended_path(path.parent_path(), /*is_filename=*/false), code);
        if (code) {
            set_error(error, "failed to create " + path.parent_path().string() + ": " +
                                 code.message());
            return false;
        }
    }
    const std::filesystem::path temporary = unique_sibling_path(path);
    TempGuard guard(temporary);
    {
        std::ofstream file(resolved_extended_path(temporary, /*is_filename=*/true),
                           std::ios::binary | std::ios::trunc);
        if (!file) {
            set_error(error, "failed to open " + temporary.string());
            return false;
        }
        if (!write(file)) {
            set_error(error, "failed to stream " + temporary.string());
            return false;
        }
        file.close();
        if (!file) {
            set_error(error, "failed to write " + temporary.string());
            return false;
        }
    }
    if (!replace_file_atomic(temporary, path, error, durable)) {
        return false;
    }
    guard.release();
    return true;
}

} // namespace whale::core
