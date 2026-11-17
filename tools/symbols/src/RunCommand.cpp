#include "whale/symbols/RunCommand.h"

#include "whale/core/Config.h"

#include <array>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <cstdlib>
#include <sys/wait.h>
#endif

namespace whale::symbols {
namespace {

#if defined(_WIN32)

[[nodiscard]] std::wstring to_wide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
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

[[nodiscard]] std::wstring quote_argument(std::string_view argument) {
    std::wstring wide = to_wide(argument);
    if (wide.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return wide;
    }
    std::wstring result = L"\"";
    for (usize index = 0; index < wide.size(); ++index) {
        usize backslashes = 0;
        while (index < wide.size() && wide[index] == L'\\') {
            ++backslashes;
            ++index;
        }
        if (index == wide.size()) {
            result.append(backslashes * 2, L'\\');
            break;
        }
        if (wide[index] == L'"') {
            result.append(backslashes * 2 + 1, L'\\');
            result.push_back(L'"');
        } else {
            result.append(backslashes, L'\\');
            result.push_back(wide[index]);
        }
    }
    result.push_back(L'"');
    return result;
}

#else

[[nodiscard]] std::string shell_quote(std::string_view argument) {
    std::string result = "'";
    for (const char character : argument) {
        if (character == '\'') {
            result += "'\\''";
        } else {
            result.push_back(character);
        }
    }
    result.push_back('\'');
    return result;
}

#endif

} // namespace

bool run_process(const std::string& executable,
                 const std::vector<std::string>& arguments,
                 std::string& output,
                 std::string& error) {
    output.clear();
    error.clear();

#if defined(_WIN32)
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.bInheritHandle = TRUE;

    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (CreatePipe(&read_pipe, &write_pipe, &attributes, 0) == FALSE) {
        error = "CreatePipe failed";
        return false;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdOutput = write_pipe;
    startup.StartupInfo.hStdError = write_pipe;
    // A NUL input handle keeps stdin valid without inheriting the host's console
    // handle. The handle list below then restricts inheritance to exactly these
    // two handles, so llvm-pdbutil does not receive every inheritable handle in
    // the engine process.
    HANDLE null_input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    &attributes, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    startup.StartupInfo.hStdInput = null_input;
    HANDLE inherited[2] = {write_pipe, null_input};
    const DWORD inherited_count = null_input == INVALID_HANDLE_VALUE ? 1u : 2u;
    std::vector<u8> attribute_storage;
    SIZE_T attribute_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
    bool restricted = false;
    if (attribute_size != 0) {
        attribute_storage.assign(attribute_size, 0);
        auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_storage.data());
        if (InitializeProcThreadAttributeList(list, 1, 0, &attribute_size)) {
            if (UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                                          inherited_count * sizeof(HANDLE), nullptr, nullptr)) {
                startup.lpAttributeList = list;
                restricted = true;
            } else {
                DeleteProcThreadAttributeList(list);
            }
        }
    }
    DWORD create_flags = CREATE_NO_WINDOW;
    if (restricted) {
        create_flags |= EXTENDED_STARTUPINFO_PRESENT;
    }

    PROCESS_INFORMATION process{};
    std::wstring command_line = quote_argument(executable);
    for (const std::string& argument : arguments) {
        command_line += L" ";
        command_line += quote_argument(argument);
    }

    const BOOL started = CreateProcessW(nullptr,
                                        command_line.data(),
                                        nullptr,
                                        nullptr,
                                        TRUE,
                                        create_flags,
                                        nullptr,
                                        nullptr,
                                        &startup.StartupInfo,
                                        &process);
    if (startup.lpAttributeList != nullptr) {
        DeleteProcThreadAttributeList(startup.lpAttributeList);
    }
    if (null_input != INVALID_HANDLE_VALUE) {
        CloseHandle(null_input);
    }
    CloseHandle(write_pipe);
    if (started == FALSE) {
        CloseHandle(read_pipe);
        error = "failed to start " + executable;
        return false;
    }

    std::array<char, 64 * 1024> buffer{};
    while (true) {
        DWORD read = 0;
        if (ReadFile(read_pipe, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) ==
                FALSE ||
            read == 0) {
            break;
        }
        output.append(buffer.data(), read);
    }
    CloseHandle(read_pipe);

    const DWORD wait = WaitForSingleObject(process.hProcess, 10 * 60 * 1000);
    DWORD exit_code = 1;
    if (wait == WAIT_TIMEOUT) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
        error = executable + " timed out";
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return false;
    }
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    if (exit_code != 0) {
        error = executable + " exited with code " + std::to_string(exit_code);
        return false;
    }
    return true;
#else
    std::string command = shell_quote(executable);
    for (const std::string& argument : arguments) {
        command += " ";
        command += shell_quote(argument);
    }
    command += " 2>&1";
    std::FILE* pipe = popen(command.c_str(), "r");
    if (pipe == nullptr) {
        error = "failed to start " + executable;
        return false;
    }
    std::array<char, 64 * 1024> buffer{};
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
        output += buffer.data();
    }
    const int status = pclose(pipe);
    if (status == -1 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        error = executable + " failed";
        return false;
    }
    return true;
#endif
}

} // namespace whale::symbols
