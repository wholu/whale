#pragma once

#include "whale/core/Config.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace whale::editor {

struct FileFilter {
    std::string label;   // "Images"
    std::string pattern; // "*.png;*.jpg"
};

struct FileDialogRequest {
    std::string title = "Open File";
    std::vector<FileFilter> filters;
    bool allow_multiple = true;
    std::filesystem::path default_path;
    // Native window handle (HWND on Windows); ignored by the fallback path field.
    void* parent = nullptr;
};

// Thin seam around the OS picker. The editor always keeps the textual path field
// usable, so platforms without a native implementation are not blocked.
class IFileDialogService {
public:
    virtual ~IFileDialogService() = default;
    // Returns true when the user confirmed at least one file. A cancelled dialog
    // returns false with an empty error so the caller can distinguish it from a
    // platform failure.
    virtual bool open_files(const FileDialogRequest& request, std::vector<std::filesystem::path>& out,
                            std::string* error = nullptr) = 0;
    [[nodiscard]] virtual bool native() const = 0;
};

[[nodiscard]] std::unique_ptr<IFileDialogService> make_native_file_dialog_service();

// Headless/test service: returns the queued paths once, then behaves like Cancel.
class ScriptedFileDialogService final : public IFileDialogService {
public:
    explicit ScriptedFileDialogService(std::vector<std::filesystem::path> paths)
        : paths_(std::move(paths)) {}

    bool open_files(const FileDialogRequest&, std::vector<std::filesystem::path>& out,
                    std::string*) override {
        if (paths_.empty()) {
            out.clear();
            return false;
        }
        out = std::move(paths_);
        paths_.clear();
        return true;
    }
    [[nodiscard]] bool native() const override { return false; }

private:
    std::vector<std::filesystem::path> paths_;
};

} // namespace whale::editor
