#include "HostFxr.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

namespace whale::scripting {
namespace {

#if defined(_WIN32)
constexpr const char* kPathListSeparator = ";";
#else
constexpr const char* kPathListSeparator = ":";
#endif

[[nodiscard]] const char* hostfxr_file_name() noexcept {
#if defined(_WIN32)
    return "hostfxr.dll";
#elif defined(__APPLE__)
    return "libhostfxr.dylib";
#else
    return "libhostfxr.so";
#endif
}

[[nodiscard]] const char* runtime_identifier() noexcept {
#if defined(_WIN32)
#if defined(_M_ARM64) || defined(__aarch64__)
    return "win-arm64";
#else
    return "win-x64";
#endif
#elif defined(__APPLE__)
#if defined(__aarch64__)
    return "osx-arm64";
#else
    return "osx-x64";
#endif
#else
#if defined(__aarch64__)
    return "linux-arm64";
#else
    return "linux-x64";
#endif
#endif
}

#if defined(_WIN32)
[[nodiscard]] std::string lower_ascii(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}
#endif

[[nodiscard]] std::string environment_value(const char* name) {
#if defined(_WIN32)
    char* value = nullptr;
    std::size_t length = 0;
    if (::_dupenv_s(&value, &length, name) != 0 || value == nullptr) {
        return {};
    }
    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string{};
#endif
}

void add_root(std::vector<std::filesystem::path>& roots, std::set<std::string>& seen,
              const std::filesystem::path& candidate) {
    if (candidate.empty()) {
        return;
    }

    std::filesystem::path normalized = candidate.lexically_normal();
#if defined(_WIN32)
    std::string key = lower_ascii(path_to_utf8(normalized));
#else
    std::string key = path_to_utf8(normalized);
#endif
    if (key.empty() || !seen.insert(key).second) {
        return;
    }
    roots.push_back(std::move(normalized));
}

[[nodiscard]] std::vector<std::uint64_t> parse_version(std::string_view text) {
    std::vector<std::uint64_t> parts;
    std::size_t position = 0;
    while (position <= text.size()) {
        const std::size_t dot = text.find('.', position);
        const std::string_view component =
            text.substr(position, dot == std::string_view::npos ? std::string_view::npos : dot - position);

        std::uint64_t value = 0;
        for (const char c : component) {
            if (c < '0' || c > '9') {
                break;
            }
            value = value * 10u + static_cast<std::uint64_t>(c - '0');
        }
        parts.push_back(value);

        if (dot == std::string_view::npos) {
            break;
        }
        position = dot + 1;
    }
    return parts;
}

[[nodiscard]] int compare_versions(const std::vector<std::uint64_t>& left,
                                   const std::vector<std::uint64_t>& right) {
    const std::size_t count = std::max(left.size(), right.size());
    for (std::size_t index = 0; index < count; ++index) {
        const std::uint64_t l = index < left.size() ? left[index] : 0;
        const std::uint64_t r = index < right.size() ? right[index] : 0;
        if (l < r) {
            return -1;
        }
        if (l > r) {
            return 1;
        }
    }
    return 0;
}

void* load_shared_library(const std::filesystem::path& path) {
#if defined(_WIN32)
    return static_cast<void*>(::LoadLibraryW(path.wstring().c_str()));
#else
    return ::dlopen(path.string().c_str(), RTLD_LAZY | RTLD_LOCAL);
#endif
}

template<typename Function> [[nodiscard]] Function load_symbol(void* library, const char* name) {
#if defined(_WIN32)
    return reinterpret_cast<Function>(::GetProcAddress(static_cast<HMODULE>(library), name));
#else
    return reinterpret_cast<Function>(::dlsym(library, name));
#endif
}

} // namespace

std::basic_string<host_char_t> to_host_string(std::string_view utf8) {
#if defined(_WIN32)
    if (utf8.empty()) {
        return {};
    }
    const int size = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                           static_cast<int>(utf8.size()), nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    (void)::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()),
                                result.data(), size);
    return result;
#else
    return std::string(utf8);
#endif
}

std::basic_string<host_char_t> to_host_string(const std::filesystem::path& path) {
#if defined(_WIN32)
    return path.wstring();
#else
    return path.string();
#endif
}

std::filesystem::path utf8_to_path(std::string_view utf8) {
#if defined(_WIN32)
    return std::filesystem::path(to_host_string(utf8));
#else
    return std::filesystem::path(std::string(utf8));
#endif
}

std::string path_to_utf8(const std::filesystem::path& path) {
#if defined(_WIN32)
    const std::u8string value = path.u8string();
    return std::string(reinterpret_cast<const char*>(value.data()), value.size());
#else
    return path.string();
#endif
}

std::filesystem::path current_process_path() {
#if defined(_WIN32)
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return {};
        }
        if (length < buffer.size()) {
            buffer.resize(static_cast<std::size_t>(length));
            return std::filesystem::path(buffer);
        }
        if (buffer.size() > 32768) {
            return {};
        }
        buffer.resize(buffer.size() * 2);
    }
#elif defined(__linux__)
    std::array<char, 4096> buffer{};
    const ssize_t length = ::readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
    if (length <= 0) {
        return {};
    }
    return std::filesystem::path(std::string(buffer.data(), static_cast<std::size_t>(length)));
#elif defined(__APPLE__)
    std::uint32_t size = 0;
    (void)::_NSGetExecutablePath(nullptr, &size);
    std::vector<char> buffer(static_cast<std::size_t>(size) + 1, '\0');
    if (::_NSGetExecutablePath(buffer.data(), &size) != 0) {
        return {};
    }
    std::error_code error;
    const std::filesystem::path resolved =
        std::filesystem::weakly_canonical(std::filesystem::path(buffer.data()), error);
    return error ? std::filesystem::path(buffer.data()) : resolved;
#else
    return {};
#endif
}

bool discover_hostfxr(const std::filesystem::path& explicit_dotnet_root, HostFxrLocation& out,
                      std::string& error) {
    out = {};
    error.clear();

    std::vector<std::filesystem::path> roots;
    std::set<std::string> seen;

    // 1. Explicit developer override, highest precedence even if older.
    add_root(roots, seen, explicit_dotnet_root);

    // 2. Standard environment overrides.
    add_root(roots, seen, utf8_to_path(environment_value("DOTNET_ROOT")));
#if defined(_WIN32)
    add_root(roots, seen, utf8_to_path(environment_value("DOTNET_ROOT(x86)")));
#endif

    // 3. App-local runtime shipped beside the executable.
    const std::filesystem::path executable = current_process_path();
    if (!executable.empty()) {
        const std::filesystem::path executable_dir = executable.parent_path();
        add_root(roots, seen, executable_dir / "runtime" / runtime_identifier());
        add_root(roots, seen, executable_dir / "runtime");
        add_root(roots, seen, executable_dir / "dotnet");
    }

    // 4. The dotnet host on PATH / DOTNET_HOST_PATH (developer machines).
    const std::filesystem::path host_path = utf8_to_path(environment_value("DOTNET_HOST_PATH"));
    if (!host_path.empty()) {
        add_root(roots, seen, host_path.parent_path());
    }

    const std::string path_list = environment_value("PATH");
    std::size_t position = 0;
    while (position <= path_list.size()) {
        const std::size_t separator = path_list.find(kPathListSeparator, position);
        const std::string entry = path_list.substr(
            position, separator == std::string::npos ? std::string::npos : separator - position);
        if (!entry.empty()) {
            const std::filesystem::path directory = utf8_to_path(entry);
#if defined(_WIN32)
            std::error_code probe_error;
            if (std::filesystem::is_regular_file(directory / "dotnet.exe", probe_error) && !probe_error) {
                add_root(roots, seen, directory);
            }
#else
            std::error_code probe_error;
            if (std::filesystem::is_regular_file(directory / "dotnet", probe_error) && !probe_error) {
                add_root(roots, seen, directory);
            }
#endif
        }
        if (separator == std::string::npos) {
            break;
        }
        position = separator + 1;
    }

    // 5. Machine-wide install locations.
#if defined(_WIN32)
    const std::string program_files = environment_value("ProgramFiles");
    add_root(roots, seen,
             utf8_to_path(program_files.empty() ? "C:\\Program Files" : program_files) / "dotnet");

    const std::string program_files_x86 = environment_value("ProgramFiles(x86)");
    if (!program_files_x86.empty()) {
        add_root(roots, seen, utf8_to_path(program_files_x86) / "dotnet");
    } else {
        add_root(roots, seen, utf8_to_path("C:\\Program Files (x86)") / "dotnet");
    }
#else
    add_root(roots, seen, std::filesystem::path("/usr/share/dotnet"));
    add_root(roots, seen, std::filesystem::path("/usr/lib/dotnet"));
    add_root(roots, seen, std::filesystem::path("/usr/local/share/dotnet"));
    add_root(roots, seen, std::filesystem::path("/opt/dotnet"));

    const std::string home = environment_value("HOME");
    if (!home.empty()) {
        add_root(roots, seen, utf8_to_path(home) / ".dotnet");
    }
#endif

    std::vector<std::string> searched;
    for (const std::filesystem::path& root : roots) {
        const std::filesystem::path fxr_root = root / "host" / "fxr";
        searched.push_back(path_to_utf8(fxr_root));

        std::error_code directory_error;
        if (!std::filesystem::is_directory(fxr_root, directory_error) || directory_error) {
            continue;
        }

        std::filesystem::path best;
        std::vector<std::uint64_t> best_version;
        std::error_code iteration_error;
        std::filesystem::directory_iterator iterator(
            fxr_root, std::filesystem::directory_options::skip_permission_denied, iteration_error);
        const std::filesystem::directory_iterator end;
        for (; !iteration_error && iterator != end; iterator.increment(iteration_error)) {
            std::error_code entry_error;
            if (!iterator->is_directory(entry_error) || entry_error) {
                continue;
            }

            const std::filesystem::path candidate = iterator->path() / hostfxr_file_name();
            entry_error.clear();
            if (!std::filesystem::is_regular_file(candidate, entry_error) || entry_error) {
                continue;
            }

            const std::vector<std::uint64_t> version =
                parse_version(path_to_utf8(iterator->path().filename()));
            if (best.empty() || compare_versions(version, best_version) > 0) {
                best = candidate;
                best_version = version;
            }
        }

        if (!best.empty()) {
            out.dotnet_root = root;
            out.hostfxr_path = best;
            return true;
        }
    }

    error = "hostfxr not found. Searched:";
    for (const std::string& path : searched) {
        error += " [";
        error += path;
        error += "]";
    }
    return false;
}

bool load_hostfxr(const HostFxrLocation& location, HostFxrApi& out, std::string& error) {
    out = {};
    out.location = location;
    error.clear();

    void* library = load_shared_library(location.hostfxr_path);
    if (library == nullptr) {
        error = std::format("failed to load hostfxr at '{}'", path_to_utf8(location.hostfxr_path));
        return false;
    }

    out.initialize_for_runtime_config =
        load_symbol<HostFxrInitializeForRuntimeConfigFn>(library, "hostfxr_initialize_for_runtime_config");
    out.get_runtime_delegate =
        load_symbol<HostFxrGetRuntimeDelegateFn>(library, "hostfxr_get_runtime_delegate");
    out.close = load_symbol<HostFxrCloseFn>(library, "hostfxr_close");

    if (out.initialize_for_runtime_config == nullptr || out.get_runtime_delegate == nullptr ||
        out.close == nullptr) {
        error =
            std::format("hostfxr at '{}' is missing expected exports", path_to_utf8(location.hostfxr_path));
        return false;
    }

    // The library stays loaded for the process lifetime: CoreCLR cannot be
    // unloaded safely, and unloading hostfxr under it would be worse.
    return true;
}

bool initialize_hostfxr_runtime(const HostFxrApi& api, const std::filesystem::path& runtime_config,
                                const std::filesystem::path& host_path,
                                LoadAssemblyAndGetFunctionPointerFn& out_loader, std::string& error) {
    out_loader = nullptr;
    error.clear();

    const std::basic_string<host_char_t> config = to_host_string(runtime_config);
    const std::basic_string<host_char_t> root = to_host_string(api.location.dotnet_root);
    const std::basic_string<host_char_t> host = to_host_string(host_path);

    HostFxrInitializeParameters parameters{};
    parameters.size = sizeof(parameters);
    parameters.host_path = host.empty() ? nullptr : host.c_str();
    parameters.dotnet_root = root.empty() ? nullptr : root.c_str();

    HostFxrHandle context = nullptr;
    const std::int32_t initialize_result =
        api.initialize_for_runtime_config(config.c_str(), &parameters, &context);
    if (initialize_result < 0 || context == nullptr) {
        error = std::format("hostfxr_initialize_for_runtime_config failed (0x{:08X}) for '{}'",
                            static_cast<std::uint32_t>(initialize_result), path_to_utf8(runtime_config));
        if (context != nullptr) {
            (void)api.close(context);
        }
        return false;
    }

    void* loader = nullptr;
    const std::int32_t delegate_result =
        api.get_runtime_delegate(context, HostFxrDelegateType::LoadAssemblyAndGetFunctionPointer, &loader);
    (void)api.close(context);

    if (delegate_result != 0 || loader == nullptr) {
        error = std::format("hostfxr_get_runtime_delegate failed (0x{:08X})",
                            static_cast<std::uint32_t>(delegate_result));
        return false;
    }

    out_loader = reinterpret_cast<LoadAssemblyAndGetFunctionPointerFn>(loader);
    return true;
}

} // namespace whale::scripting
