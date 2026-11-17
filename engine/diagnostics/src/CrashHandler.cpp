// dladdr and Dl_info are GNU extensions on glibc.
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "whale/diagnostics/CrashHandler.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "whale/core/Log.h"

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>
#include <winver.h>
#else
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <sys/types.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#if defined(__linux__) || defined(__APPLE__)
#include <ucontext.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#endif
#endif

namespace whale::diagnostics {
namespace {

constexpr u32 kMaxModules = 64;
constexpr u32 kMaxLogTail = kLogRecentDefaultCapacity;

std::atomic<bool> g_installed{false};
std::atomic_flag g_handling = ATOMIC_FLAG_INIT;

// Copied at install time. The fault path only reads these.
std::string g_crash_directory;
std::string g_application;
std::string g_version;
std::string g_build_id;
std::string g_build_commit;
u32 g_max_log_lines = 200;
bool g_write_minidump = true;

const auto g_process_start = std::chrono::steady_clock::now();

#if defined(_WIN32)
std::wstring g_crash_directory_wide;
LPTOP_LEVEL_EXCEPTION_FILTER g_previous_filter = nullptr;
#else
constexpr usize kAltStackSize = 64 * 1024;
alignas(16) std::array<unsigned char, kAltStackSize> g_alt_stack{};
stack_t g_previous_stack{};
struct SavedAction {
    int signal_number = 0;
    struct sigaction action {};
};
std::array<SavedAction, 6> g_saved_actions{};
u32 g_saved_action_count = 0;
#endif

[[nodiscard]] const char* platform_name() noexcept {
#if defined(_WIN32)
#if defined(_M_ARM64)
    return "windows-arm64";
#else
    return "windows-x64";
#endif
#elif defined(__APPLE__)
#if defined(__aarch64__)
    return "macos-arm64";
#else
    return "macos-x64";
#endif
#elif defined(__linux__)
#if defined(__aarch64__)
    return "linux-arm64";
#else
    return "linux-x64";
#endif
#else
    return "unknown";
#endif
}

[[nodiscard]] std::string utc_timestamp_now(bool filename_safe) {
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    std::array<char, 32> buffer{};
    std::strftime(buffer.data(),
                  buffer.size(),
                  filename_safe ? "%Y%m%d-%H%M%S" : "%Y-%m-%dT%H:%M:%SZ",
                  &utc);
    return std::string(buffer.data());
}

[[nodiscard]] u64 uptime_ms() noexcept {
    const auto elapsed = std::chrono::steady_clock::now() - g_process_start;
    return static_cast<u64>(
        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
}

[[nodiscard]] std::string sanitize_component(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    for (const char character : value) {
        const bool safe = (character >= 'a' && character <= 'z') ||
                          (character >= 'A' && character <= 'Z') ||
                          (character >= '0' && character <= '9') || character == '-' ||
                          character == '_' || character == '.';
        result.push_back(safe ? character : '_');
    }
    if (result.empty()) {
        result = "whale";
    }
    return result;
}

#if defined(_WIN32)

[[nodiscard]] std::string wide_to_utf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8,
                                         0,
                                         text.data(),
                                         static_cast<int>(text.size()),
                                         nullptr,
                                         0,
                                         nullptr,
                                         nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<usize>(size), '\0');
    WideCharToMultiByte(CP_UTF8,
                        0,
                        text.data(),
                        static_cast<int>(text.size()),
                        result.data(),
                        size,
                        nullptr,
                        nullptr);
    return result;
}

[[nodiscard]] std::wstring utf8_to_wide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8,
                                         0,
                                         text.data(),
                                         static_cast<int>(text.size()),
                                         nullptr,
                                         0);
    if (size <= 0) {
        return {};
    }
    std::wstring result(static_cast<usize>(size), L'\0');
    MultiByteToWideChar(CP_UTF8,
                        0,
                        text.data(),
                        static_cast<int>(text.size()),
                        result.data(),
                        size);
    return result;
}

[[nodiscard]] std::string module_version(const std::wstring& path) {
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (size == 0) {
        return {};
    }
    std::vector<unsigned char> data(size);
    if (GetFileVersionInfoW(path.c_str(), 0, size, data.data()) == FALSE) {
        return {};
    }
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) == FALSE ||
        info == nullptr) {
        return {};
    }
    return std::format("{}.{}.{}.{}",
                       HIWORD(info->dwFileVersionMS),
                       LOWORD(info->dwFileVersionMS),
                       HIWORD(info->dwFileVersionLS),
                       LOWORD(info->dwFileVersionLS));
}

[[nodiscard]] std::string exception_name(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "EXCEPTION_ACCESS_VIOLATION";
    case EXCEPTION_STACK_OVERFLOW: return "EXCEPTION_STACK_OVERFLOW";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "EXCEPTION_ILLEGAL_INSTRUCTION";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "EXCEPTION_INT_DIVIDE_BY_ZERO";
    case EXCEPTION_BREAKPOINT: return "EXCEPTION_BREAKPOINT";
    case EXCEPTION_PRIV_INSTRUCTION: return "EXCEPTION_PRIV_INSTRUCTION";
    case EXCEPTION_IN_PAGE_ERROR: return "EXCEPTION_IN_PAGE_ERROR";
#if defined(EXCEPTION_STACK_BUFFER_OVERRUN)
    case EXCEPTION_STACK_BUFFER_OVERRUN: return "EXCEPTION_STACK_BUFFER_OVERRUN";
#endif
    default: return "UNKNOWN_EXCEPTION";
    }
}

void collect_registers(const CONTEXT& context, std::vector<std::pair<std::string, u64>>& out) {
#if defined(_M_X64) || defined(__x86_64__)
    out.emplace_back("rip", static_cast<u64>(context.Rip));
    out.emplace_back("rsp", static_cast<u64>(context.Rsp));
    out.emplace_back("rbp", static_cast<u64>(context.Rbp));
    out.emplace_back("rax", static_cast<u64>(context.Rax));
    out.emplace_back("rbx", static_cast<u64>(context.Rbx));
    out.emplace_back("rcx", static_cast<u64>(context.Rcx));
    out.emplace_back("rdx", static_cast<u64>(context.Rdx));
    out.emplace_back("rsi", static_cast<u64>(context.Rsi));
    out.emplace_back("rdi", static_cast<u64>(context.Rdi));
    out.emplace_back("r8", static_cast<u64>(context.R8));
    out.emplace_back("r9", static_cast<u64>(context.R9));
    out.emplace_back("r10", static_cast<u64>(context.R10));
    out.emplace_back("r11", static_cast<u64>(context.R11));
    out.emplace_back("r12", static_cast<u64>(context.R12));
    out.emplace_back("r13", static_cast<u64>(context.R13));
    out.emplace_back("r14", static_cast<u64>(context.R14));
    out.emplace_back("r15", static_cast<u64>(context.R15));
    out.emplace_back("eflags", static_cast<u64>(context.EFlags));
#elif defined(_M_ARM64) || defined(__aarch64__)
    out.emplace_back("pc", static_cast<u64>(context.Pc));
    out.emplace_back("sp", static_cast<u64>(context.Sp));
    out.emplace_back("lr", static_cast<u64>(context.Lr));
    out.emplace_back("fp", static_cast<u64>(context.Fp));
    for (int index = 0; index < 8; ++index) {
        out.emplace_back(std::format("x{}", index),
                         static_cast<u64>(context.X[index]));
    }
#else
    (void)context;
    (void)out;
#endif
}

void collect_modules(std::vector<CrashModule>& out) {
    HMODULE modules[kMaxModules]{};
    DWORD needed = 0;
    const HANDLE process = GetCurrentProcess();
    if (EnumProcessModules(process, modules, sizeof(modules), &needed) == FALSE) {
        return;
    }
    u32 count = needed / sizeof(HMODULE);
    if (count > kMaxModules) {
        count = kMaxModules;
    }
    out.reserve(count);
    for (u32 index = 0; index < count; ++index) {
        std::array<wchar_t, 512> path{};
        const DWORD length = GetModuleFileNameW(
            modules[index], path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) {
            continue;
        }
        const std::wstring module_path(path.data(), length);
        CrashModule module;
        module.path = wide_to_utf8(module_path);
        module.version = module_version(module_path);
        MODULEINFO information{};
        if (GetModuleInformation(process, modules[index], &information, sizeof(information)) !=
            FALSE) {
            module.base = reinterpret_cast<u64>(information.lpBaseOfDll);
            module.size = static_cast<u64>(information.SizeOfImage);
        }
        out.push_back(std::move(module));
    }
}

bool write_minidump_file(const std::wstring& path,
                         EXCEPTION_POINTERS* pointers,
                         std::string& error) {
    const HANDLE file = CreateFileW(path.c_str(),
                                    GENERIC_WRITE,
                                    0,
                                    nullptr,
                                    CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL,
                                    nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = "CreateFileW failed";
        return false;
    }

    MINIDUMP_EXCEPTION_INFORMATION exception_info{};
    exception_info.ThreadId = GetCurrentThreadId();
    exception_info.ExceptionPointers = pointers;
    exception_info.ClientPointers = FALSE;

    MINIDUMP_TYPE type = static_cast<MINIDUMP_TYPE>(
        MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules |
        MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithDataSegs);

    const BOOL result = MiniDumpWriteDump(GetCurrentProcess(),
                                          GetCurrentProcessId(),
                                          file,
                                          type,
                                          pointers != nullptr ? &exception_info : nullptr,
                                          nullptr,
                                          nullptr);
    CloseHandle(file);

    if (result != TRUE) {
        // A truncated dump is worse than none; never leave it in the artifact dir.
        DeleteFileW(path.c_str());
        error = "MiniDumpWriteDump failed";
        return false;
    }
    return true;
}

void fill_faulting_module(DWORD code,
                          u64 fault_address,
                          CrashReport& report) {
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(static_cast<ULONG_PTR>(fault_address)),
                           &module) == FALSE ||
        module == nullptr) {
        // Access violations often report address 0; fall back to this module.
        module = GetModuleHandleW(nullptr);
    }
    if (module == nullptr) {
        return;
    }

    std::array<wchar_t, 512> path{};
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (length > 0) {
        const std::wstring wide_path(path.data(), length);
        report.faulting_module_path = wide_to_utf8(wide_path);
        const usize slash = report.faulting_module_path.find_last_of("\\/");
        report.faulting_module = slash == std::string::npos
                                     ? report.faulting_module_path
                                     : report.faulting_module_path.substr(slash + 1);
        report.faulting_module_version = module_version(wide_path);
    }
    if (module != nullptr) {
        MODULEINFO information{};
        if (GetModuleInformation(
                GetCurrentProcess(), module, &information, sizeof(information)) != FALSE) {
            report.faulting_module_base = reinterpret_cast<u64>(information.lpBaseOfDll);
            report.faulting_module_size = static_cast<u64>(information.SizeOfImage);
        }
    }
    (void)code;
}

void capture_and_write(EXCEPTION_POINTERS* pointers) {
    log_flush();

    const DWORD code = pointers != nullptr && pointers->ExceptionRecord != nullptr
                           ? pointers->ExceptionRecord->ExceptionCode
                           : 0;
    u64 fault_address = 0;
    if (pointers != nullptr && pointers->ExceptionRecord != nullptr &&
        pointers->ExceptionRecord->NumberParameters >= 2) {
        fault_address = static_cast<u64>(pointers->ExceptionRecord->ExceptionInformation[1]);
    }
    if (fault_address == 0 && pointers != nullptr && pointers->ContextRecord != nullptr) {
#if defined(_M_X64) || defined(__x86_64__)
        fault_address = static_cast<u64>(pointers->ContextRecord->Rip);
#elif defined(_M_ARM64) || defined(__aarch64__)
        fault_address = static_cast<u64>(pointers->ContextRecord->Pc);
#endif
    }

    const std::string stem = std::format("{}-{}-{}",
                                         sanitize_component(g_application),
                                         static_cast<unsigned long>(GetCurrentProcessId()),
                                         utc_timestamp_now(true));
    const std::wstring wide_stem = utf8_to_wide(stem);
    const std::wstring dump_path = g_crash_directory_wide + L"\\" + wide_stem + L".dmp";
    const std::wstring report_path = g_crash_directory_wide + L"\\" + wide_stem + L".txt";

    CrashReport report;
    report.timestamp_utc = utc_timestamp_now(false);
    report.application = g_application;
    report.version = g_version;
    report.build_id = g_build_id;
    report.build_commit = g_build_commit;
    report.platform = platform_name();
    report.crash_kind = "windows-seh";
    report.exception_name = exception_name(code);
    report.exception_code_text = std::format("0x{:08X}", static_cast<unsigned long>(code));
    report.fault_address = fault_address;
    report.uptime_ms = uptime_ms();
    report.thread_id = static_cast<u32>(GetCurrentThreadId());
    fill_faulting_module(code, fault_address, report);
    if (pointers != nullptr && pointers->ContextRecord != nullptr) {
        collect_registers(*pointers->ContextRecord, report.registers);
    }
    collect_modules(report.modules);
    report.log_tail = log_recent_lines(g_max_log_lines);

    std::string dump_error;
    if (g_write_minidump) {
        if (write_minidump_file(dump_path, pointers, dump_error)) {
            report.dump_path = wide_to_utf8(dump_path);
        } else {
            report.dump_path = std::format("unavailable ({})", dump_error);
        }
    } else {
        report.dump_path = "disabled";
    }

    const std::string text = format_crash_report(report);
    const HANDLE report_file = CreateFileW(report_path.c_str(),
                                           GENERIC_WRITE,
                                           0,
                                           nullptr,
                                           CREATE_ALWAYS,
                                           FILE_ATTRIBUTE_NORMAL,
                                           nullptr);
    if (report_file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(report_file,
                  text.data(),
                  static_cast<DWORD>(text.size()),
                  &written,
                  nullptr);
        FlushFileBuffers(report_file);
        CloseHandle(report_file);
    }
}

LONG WINAPI unhandled_exception_filter(EXCEPTION_POINTERS* pointers) {
    if (!detail::begin_crash_handling()) {
        // A nested fault while artifacts are being written. Terminate without a
        // second dump or report; this is the recursion guard.
        TerminateProcess(GetCurrentProcess(), 70);
        return EXCEPTION_EXECUTE_HANDLER;
    }

    try {
        capture_and_write(pointers);
    } catch (...) {
        // Never let an exception escape an unhandled-exception filter.
    }

    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_EXECUTE_HANDLER;
}

#else // POSIX

[[nodiscard]] std::string signal_name(int signal_number) {
    switch (signal_number) {
    case SIGSEGV: return "SIGSEGV";
    case SIGABRT: return "SIGABRT";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
#if defined(SIGBUS)
    case SIGBUS: return "SIGBUS";
#endif
    default: return "UNKNOWN_SIGNAL";
    }
}

[[nodiscard]] u32 current_thread_id() noexcept {
#if defined(__linux__) && defined(SYS_gettid)
    return static_cast<u32>(syscall(SYS_gettid));
#else
    return static_cast<u32>(reinterpret_cast<std::uintptr_t>(pthread_self()));
#endif
}

void fill_faulting_module(u64 fault_address, CrashReport& report) {
    Dl_info info{};
    if (fault_address != 0 &&
        dladdr(reinterpret_cast<void*>(static_cast<std::uintptr_t>(fault_address)), &info) != 0) {
        if (info.dli_fname != nullptr) {
            report.faulting_module_path = info.dli_fname;
            const usize slash = report.faulting_module_path.find_last_of('/');
            report.faulting_module = slash == std::string::npos
                                         ? report.faulting_module_path
                                         : report.faulting_module_path.substr(slash + 1);
        }
        if (info.dli_sname != nullptr) {
            report.faulting_module_version = info.dli_sname;
        }
        report.faulting_module_base = reinterpret_cast<u64>(info.dli_fbase);
    }
}

void collect_registers(void* context, std::vector<std::pair<std::string, u64>>& out) {
#if defined(__linux__) && defined(__x86_64__)
    const auto* uc = static_cast<ucontext_t*>(context);
    if (uc == nullptr) {
        return;
    }
    out.emplace_back("rip", static_cast<u64>(uc->uc_mcontext.gregs[REG_RIP]));
    out.emplace_back("rsp", static_cast<u64>(uc->uc_mcontext.gregs[REG_RSP]));
    out.emplace_back("rbp", static_cast<u64>(uc->uc_mcontext.gregs[REG_RBP]));
    out.emplace_back("rax", static_cast<u64>(uc->uc_mcontext.gregs[REG_RAX]));
    out.emplace_back("rbx", static_cast<u64>(uc->uc_mcontext.gregs[REG_RBX]));
    out.emplace_back("rcx", static_cast<u64>(uc->uc_mcontext.gregs[REG_RCX]));
    out.emplace_back("rdx", static_cast<u64>(uc->uc_mcontext.gregs[REG_RDX]));
    out.emplace_back("rsi", static_cast<u64>(uc->uc_mcontext.gregs[REG_RSI]));
    out.emplace_back("rdi", static_cast<u64>(uc->uc_mcontext.gregs[REG_RDI]));
#elif defined(__linux__) && defined(__aarch64__)
    const auto* uc = static_cast<ucontext_t*>(context);
    if (uc == nullptr) {
        return;
    }
    out.emplace_back("pc", static_cast<u64>(uc->uc_mcontext.pc));
    out.emplace_back("sp", static_cast<u64>(uc->uc_mcontext.sp));
    for (int index = 0; index < 8; ++index) {
        out.emplace_back(std::format("x{}", index),
                         static_cast<u64>(uc->uc_mcontext.regs[index]));
    }
#elif defined(__APPLE__) && defined(__x86_64__)
    const auto* uc = static_cast<ucontext_t*>(context);
    if (uc == nullptr || uc->uc_mcontext == nullptr) {
        return;
    }
    out.emplace_back("rip", static_cast<u64>(uc->uc_mcontext->__ss.__rip));
    out.emplace_back("rsp", static_cast<u64>(uc->uc_mcontext->__ss.__rsp));
    out.emplace_back("rbp", static_cast<u64>(uc->uc_mcontext->__ss.__rbp));
    out.emplace_back("rax", static_cast<u64>(uc->uc_mcontext->__ss.__rax));
    out.emplace_back("rbx", static_cast<u64>(uc->uc_mcontext->__ss.__rbx));
#elif defined(__APPLE__) && defined(__aarch64__)
    const auto* uc = static_cast<ucontext_t*>(context);
    if (uc == nullptr || uc->uc_mcontext == nullptr) {
        return;
    }
    out.emplace_back("pc", static_cast<u64>(uc->uc_mcontext->__ss.__pc));
    out.emplace_back("sp", static_cast<u64>(uc->uc_mcontext->__ss.__sp));
    out.emplace_back("lr", static_cast<u64>(uc->uc_mcontext->__ss.__lr));
#else
    (void)context;
    (void)out;
#endif
}

void collect_modules(std::vector<CrashModule>& out) {
#if defined(__linux__)
    std::FILE* maps = std::fopen("/proc/self/maps", "rb");
    if (maps == nullptr) {
        return;
    }
    std::array<char, 1024> line{};
    while (std::fgets(line.data(), static_cast<int>(line.size()), maps) != nullptr &&
           out.size() < kMaxModules) {
        const char* path = std::strchr(line.data(), '/');
        if (path == nullptr) {
            continue;
        }
        const char* dash = std::strchr(line.data(), '-');
        if (dash == nullptr) {
            continue;
        }
        char* end = nullptr;
        const u64 start = std::strtoull(line.data(), &end, 16);
        if (end != dash) {
            continue;
        }
        const u64 stop = std::strtoull(dash + 1, nullptr, 16);
        if (stop <= start) {
            continue;
        }
        std::string entry(path);
        while (!entry.empty() && (entry.back() == '\n' || entry.back() == '\r')) {
            entry.pop_back();
        }
        // Merge every mapping of the same file into one module range.
        auto existing = std::find_if(out.begin(), out.end(), [&](const CrashModule& module) {
            return module.path == entry;
        });
        if (existing == out.end()) {
            CrashModule module;
            module.base = start;
            module.size = stop - start;
            module.path = std::move(entry);
            out.push_back(std::move(module));
        } else {
            const u64 module_end = std::max(existing->base + existing->size, stop);
            if (start < existing->base) {
                existing->base = start;
            }
            existing->size = module_end - existing->base;
        }
    }
    std::fclose(maps);
#elif defined(__APPLE__)
    const u32 image_count = _dyld_image_count();
    for (u32 index = 0; index < image_count && out.size() < kMaxModules; ++index) {
        const char* name = _dyld_get_image_name(index);
        const auto* header = reinterpret_cast<const mach_header*>(_dyld_get_image_header(index));
        if (name == nullptr || header == nullptr) {
            continue;
        }
        CrashModule module;
        module.path = name;
        module.base = reinterpret_cast<u64>(header);
        if (header->magic == MH_MAGIC_64) {
            const auto* header64 = reinterpret_cast<const mach_header_64*>(header);
            const auto* command = reinterpret_cast<const load_command*>(
                reinterpret_cast<const unsigned char*>(header64) + sizeof(mach_header_64));
            u64 lowest = ~u64{0};
            u64 highest = 0;
            for (u32 command_index = 0; command_index < header64->ncmds; ++command_index) {
                if (command->cmd == LC_SEGMENT_64) {
                    const auto* segment =
                        reinterpret_cast<const segment_command_64*>(command);
                    lowest = std::min(lowest, segment->vmaddr);
                    highest = std::max(highest, segment->vmaddr + segment->vmsize);
                }
                command = reinterpret_cast<const load_command*>(
                    reinterpret_cast<const unsigned char*>(command) + command->cmdsize);
            }
            if (highest > lowest) {
                module.size = highest - lowest;
            }
        }
        out.push_back(std::move(module));
    }
#else
    (void)out;
#endif
}

void capture_and_write(int signal_number, siginfo_t* info, void* context) {
    log_flush();

    const u64 fault_address =
        info != nullptr ? reinterpret_cast<u64>(info->si_addr) : 0;

    const std::string stem = std::format("{}-{}-{}",
                                         sanitize_component(g_application),
                                         static_cast<unsigned long>(getpid()),
                                         utc_timestamp_now(true));
    const std::string report_path = std::format("{}/{}.txt", g_crash_directory, stem);

    CrashReport report;
    report.timestamp_utc = utc_timestamp_now(false);
    report.application = g_application;
    report.version = g_version;
    report.build_id = g_build_id;
    report.build_commit = g_build_commit;
    report.platform = platform_name();
    report.crash_kind = "posix-signal";
    report.exception_name = signal_name(signal_number);
    report.exception_code_text = std::format("{}", signal_number);
    report.fault_address = fault_address;
    report.uptime_ms = uptime_ms();
    report.thread_id = current_thread_id();
    fill_faulting_module(fault_address, report);
    collect_registers(context, report.registers);
    collect_modules(report.modules);
    report.log_tail = log_recent_lines(g_max_log_lines);
    report.dump_path = "unavailable (POSIX: use coredumpctl or the system core pattern)";

    const std::string text = format_crash_report(report);
    std::FILE* file = std::fopen(report_path.c_str(), "wb");
    if (file != nullptr) {
        std::fwrite(text.data(), 1, text.size(), file);
        std::fflush(file);
        std::fclose(file);
    }
}

void posix_signal_handler(int signal_number, siginfo_t* info, void* context) {
    if (!detail::begin_crash_handling()) {
        // Nested fault or handler already owns the report. Exit immediately.
        _exit(70);
    }

    try {
        capture_and_write(signal_number, info, context);
    } catch (...) {
    }

    _exit(3);
}

#endif

} // namespace

std::string default_crash_directory() {
#if defined(_WIN32)
    const DWORD needed = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (needed > 1) {
        std::wstring value(needed, L'\0');
        const DWORD written = GetEnvironmentVariableW(L"LOCALAPPDATA", value.data(), needed);
        if (written > 0 && written < needed) {
            value.resize(written);
            return wide_to_utf8(value) + "\\whale\\crashes";
        }
    }
    std::array<wchar_t, 1024> module_path{};
    const DWORD length =
        GetModuleFileNameW(nullptr, module_path.data(), static_cast<DWORD>(module_path.size()));
    if (length > 0) {
        const std::filesystem::path exe(std::wstring(module_path.data(), length));
        return wide_to_utf8((exe.parent_path() / L"crashes").wstring());
    }
    return "crashes";
#else
    const char* state_home = std::getenv("XDG_STATE_HOME");
    if (state_home != nullptr && state_home[0] != '\0') {
        return std::format("{}/whale/crashes", state_home);
    }
    const char* home = std::getenv("HOME");
    if (home != nullptr && home[0] != '\0') {
        return std::format("{}/.local/state/whale/crashes", home);
    }
    const char* temp = std::getenv("TMPDIR");
    if (temp != nullptr && temp[0] != '\0') {
        return std::format("{}/whale-crashes", temp);
    }
    return "/tmp/whale-crashes";
#endif
}

std::string default_build_version() {
    return std::string(kBuildVersion);
}

std::string default_build_commit() {
    return std::string(kBuildCommit);
}

std::string default_build_id() {
    return std::string(kBuildId);
}

std::string format_crash_report(const CrashReport& report) {
    std::string text;
    text += "=== whale crash report ===\n";
    text += std::format("timestamp_utc: {}\n", report.timestamp_utc);
    text += std::format("application: {}\n", report.application);
    text += std::format("version: {}\n", report.version);
    text += std::format("build_id: {}\n", report.build_id);
    text += std::format("build_commit: {}\n", report.build_commit);
    text += std::format("platform: {}\n", report.platform);
    text += std::format("crash_kind: {}\n", report.crash_kind);
    text += std::format("exception: {} ({})\n", report.exception_name, report.exception_code_text);
    text += std::format("fault_address: 0x{:016X}\n", report.fault_address);
    text += std::format("thread_id: {}\n", report.thread_id);
    text += std::format("uptime_ms: {}\n", report.uptime_ms);
    text += std::format("faulting_module: {}\n",
                        report.faulting_module.empty() ? "unknown" : report.faulting_module);
    text += std::format("faulting_module_base: 0x{:016X}\n", report.faulting_module_base);
    text += std::format("faulting_module_size: 0x{:016X}\n", report.faulting_module_size);
    text += std::format("faulting_module_path: {}\n",
                        report.faulting_module_path.empty() ? "unknown"
                                                           : report.faulting_module_path);
    text += std::format("faulting_module_version: {}\n",
                        report.faulting_module_version.empty() ? "unknown"
                                                              : report.faulting_module_version);
    text += std::format("dump: {}\n",
                        report.dump_path.empty() ? "not written" : report.dump_path);

    text += "\n--- registers ---\n";
    if (report.registers.empty()) {
        text += "unavailable\n";
    } else {
        for (const auto& [name, value] : report.registers) {
            text += std::format("{}: 0x{:016X}\n", name, value);
        }
    }

    text += std::format("\n--- modules ({}) ---\n", report.modules.size());
    if (report.modules.empty()) {
        text += "unavailable\n";
    } else {
        for (const CrashModule& module : report.modules) {
            text += std::format("  0x{:016X} 0x{:016X} {} {}\n",
                                module.base,
                                module.size,
                                module.version.empty() ? "-" : module.version,
                                module.path);
        }
    }

    text += std::format("\n--- log tail ({} lines) ---\n", report.log_tail.size());
    for (const std::string& line : report.log_tail) {
        text += std::format("  {}\n", line);
    }
    text += "=== end crash report ===\n";
    return text;
}

bool install_crash_handler(const CrashHandlerConfig& config) {
    if (!crash_handler_supported()) {
        return false;
    }
    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return false;
    }

    g_crash_directory = config.crash_directory.empty()
                            ? default_crash_directory()
                            : std::string(config.crash_directory);
    g_application = config.application_name.empty() ? std::string("whale")
                                                    : std::string(config.application_name);
    g_version = config.version.empty() ? default_build_version() : std::string(config.version);
    g_build_id = config.build_id.empty() ? default_build_id() : std::string(config.build_id);
    g_build_commit = config.build_commit.empty() ? default_build_commit()
                                                 : std::string(config.build_commit);
    g_max_log_lines = config.max_log_lines == 0 ? 1 : config.max_log_lines;
    if (g_max_log_lines > kMaxLogTail) {
        g_max_log_lines = kMaxLogTail;
    }
    g_write_minidump = config.write_minidump;

    std::error_code error;
#if defined(_WIN32)
    g_crash_directory_wide = utf8_to_wide(g_crash_directory);
    std::filesystem::create_directories(std::filesystem::path(g_crash_directory_wide), error);
#else
    std::filesystem::create_directories(std::filesystem::path(g_crash_directory), error);
#endif
    if (error) {
        g_installed.store(false);
        return false;
    }

    detail::end_crash_handling_for_test();

#if defined(_WIN32)
    g_previous_filter = SetUnhandledExceptionFilter(unhandled_exception_filter);
#else
    stack_t alt_stack{};
    alt_stack.ss_sp = g_alt_stack.data();
    alt_stack.ss_size = g_alt_stack.size();
    alt_stack.ss_flags = 0;
    sigaltstack(&alt_stack, &g_previous_stack);

    std::array<int, 6> signals{SIGSEGV, SIGABRT, SIGILL, SIGFPE,
#if defined(SIGBUS)
                               SIGBUS,
#else
                               0,
#endif
                               0};
    g_saved_action_count = 0;
    for (const int signal_number : signals) {
        if (signal_number == 0) {
            continue;
        }
        struct sigaction action {};
        action.sa_sigaction = posix_signal_handler;
        action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
        sigemptyset(&action.sa_mask);
        struct sigaction previous {};
        if (sigaction(signal_number, &action, &previous) == 0) {
            g_saved_actions[g_saved_action_count++] = {signal_number, previous};
        }
    }
#endif

    return true;
}

bool uninstall_crash_handler() {
    bool expected = true;
    if (!g_installed.compare_exchange_strong(expected, false)) {
        return false;
    }

#if defined(_WIN32)
    SetUnhandledExceptionFilter(g_previous_filter);
    g_previous_filter = nullptr;
#else
    for (u32 index = 0; index < g_saved_action_count; ++index) {
        sigaction(g_saved_actions[index].signal_number, &g_saved_actions[index].action, nullptr);
    }
    g_saved_action_count = 0;
    sigaltstack(&g_previous_stack, nullptr);
#endif

    detail::end_crash_handling_for_test();
    return true;
}

bool crash_handler_installed() {
    return g_installed.load();
}

bool crash_handler_supported() {
#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
    return true;
#else
    return false;
#endif
}

std::string crash_handler_directory() {
    return g_crash_directory;
}

namespace detail {

bool begin_crash_handling() noexcept {
    return !g_handling.test_and_set(std::memory_order_acquire);
}

void end_crash_handling_for_test() noexcept {
    g_handling.clear(std::memory_order_release);
}

} // namespace detail

} // namespace whale::diagnostics
