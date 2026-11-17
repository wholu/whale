#include "whale/editor/FileDialog.h"

#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <shobjidl.h>
#endif

namespace whale::editor {
namespace {

#if defined(_WIN32)

std::wstring to_wide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring wide(static_cast<usize>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}

std::string to_utf8(const wchar_t* text) {
    if (text == nullptr || *text == L'\0') {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) {
        return {};
    }
    std::string utf8(static_cast<usize>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8.data(), size, nullptr, nullptr);
    utf8.resize(static_cast<usize>(size - 1));
    return utf8;
}

class ComScope {
public:
    ComScope() {
        result_ = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        if (result_ == RPC_E_CHANGED_MODE) {
            // Another component already initialized COM with a different model.
            result_ = S_OK;
            owned_ = false;
            return;
        }
        owned_ = SUCCEEDED(result_);
    }
    ~ComScope() {
        if (owned_) {
            CoUninitialize();
        }
    }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

    [[nodiscard]] bool ok() const { return SUCCEEDED(result_); }

private:
    HRESULT result_ = E_FAIL;
    bool owned_ = false;
};

class WindowsFileDialogService final : public IFileDialogService {
public:
    bool open_files(const FileDialogRequest& request, std::vector<std::filesystem::path>& out,
                    std::string* error) override {
        out.clear();
        ComScope com;
        if (!com.ok()) {
            set_error(error, "COM initialization failed for the Windows file dialog");
            return false;
        }

        IFileOpenDialog* dialog = nullptr;
        HRESULT result = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                          IID_IFileOpenDialog,
                                          reinterpret_cast<void**>(&dialog));
        if (FAILED(result) || dialog == nullptr) {
            set_error(error, "failed to create the Windows file dialog");
            return false;
        }

        DWORD options = 0;
        if (SUCCEEDED(dialog->GetOptions(&options))) {
            options |= FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR;
            if (request.allow_multiple) {
                options |= FOS_ALLOWMULTISELECT;
            }
            (void)dialog->SetOptions(options);
        }
        if (!request.title.empty()) {
            const std::wstring title = to_wide(request.title);
            (void)dialog->SetTitle(title.c_str());
        }

        std::vector<std::wstring> filter_labels;
        std::vector<std::wstring> filter_patterns;
        std::vector<COMDLG_FILTERSPEC> specs;
        filter_labels.reserve(request.filters.size());
        filter_patterns.reserve(request.filters.size());
        specs.reserve(request.filters.size());
        for (const FileFilter& filter : request.filters) {
            filter_labels.push_back(to_wide(filter.label));
            filter_patterns.push_back(to_wide(filter.pattern));
        }
        for (usize index = 0; index < filter_labels.size(); ++index) {
            specs.push_back(COMDLG_FILTERSPEC{filter_labels[index].c_str(),
                                             filter_patterns[index].c_str()});
        }
        if (!specs.empty()) {
            (void)dialog->SetFileTypes(static_cast<UINT>(specs.size()), specs.data());
            (void)dialog->SetFileTypeIndex(1);
        }

        if (!request.default_path.empty()) {
            const std::wstring default_path = request.default_path.wstring();
            IShellItem* item = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(default_path.c_str(), nullptr, IID_IShellItem,
                                                      reinterpret_cast<void**>(&item))) &&
                item != nullptr) {
                if (std::filesystem::is_directory(request.default_path)) {
                    (void)dialog->SetFolder(item);
                } else {
                    (void)dialog->SetFileName(request.default_path.filename().c_str());
                    (void)dialog->SetFolder(item);
                }
                item->Release();
            }
        }

        result = dialog->Show(static_cast<HWND>(request.parent));
        if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            dialog->Release();
            return false;
        }
        if (FAILED(result)) {
            dialog->Release();
            set_error(error, "the Windows file dialog failed");
            return false;
        }

        IShellItemArray* results = nullptr;
        result = dialog->GetResults(&results);
        if (FAILED(result) || results == nullptr) {
            dialog->Release();
            set_error(error, "the Windows file dialog returned no result set");
            return false;
        }

        DWORD count = 0;
        (void)results->GetCount(&count);
        for (DWORD index = 0; index < count; ++index) {
            IShellItem* item = nullptr;
            if (FAILED(results->GetItemAt(index, &item)) || item == nullptr) {
                continue;
            }
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path != nullptr) {
                out.emplace_back(to_utf8(path));
                CoTaskMemFree(path);
            }
            item->Release();
        }
        results->Release();
        dialog->Release();
        return !out.empty();
    }

    [[nodiscard]] bool native() const override { return true; }

private:
    static void set_error(std::string* error, const char* message) {
        if (error != nullptr) {
            *error = message;
        }
    }
};

#else

class UnavailableFileDialogService final : public IFileDialogService {
public:
    bool open_files(const FileDialogRequest&, std::vector<std::filesystem::path>& out,
                    std::string* error) override {
        out.clear();
        if (error != nullptr) {
            *error = "a native file dialog is not available on this platform; type the path instead";
        }
        return false;
    }
    [[nodiscard]] bool native() const override { return false; }
};

#endif

} // namespace

std::unique_ptr<IFileDialogService> make_native_file_dialog_service() {
#if defined(_WIN32)
    return std::make_unique<WindowsFileDialogService>();
#else
    return std::make_unique<UnavailableFileDialogService>();
#endif
}

} // namespace whale::editor
