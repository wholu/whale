#include "whale/editor/ImportSettingsSession.h"

#include "whale/core/AtomicFile.h"
#include "whale/editor/ImportPipeline.h"

#include <algorithm>
#include <exception>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace whale::editor {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

bool read_all(const std::filesystem::path& path, std::vector<u8>& bytes) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return file.good() || file.eof();
}

bool write_all_atomic(const std::filesystem::path& path, const std::vector<u8>& bytes, std::string* error) {
    return whale::core::write_file_atomic(path, bytes, error);
}

} // namespace

ImportSettingsSession::ImportSettingsSession(ImportPipeline& pipeline, UndoStack& undo)
    : pipeline_(pipeline), undo_(undo) {}

std::filesystem::path ImportSettingsSession::resolve(const std::string& relative) const {
    if (relative.empty()) {
        return {};
    }
    const std::filesystem::path path(relative);
    if (path.is_absolute() || path.has_root_name()) {
        return path;
    }
    return pipeline_.root() / path;
}

bool ImportSettingsSession::open(const std::filesystem::path& meta_path, std::string* error) {
    meta_path_ = meta_path;
    opened_ = false;
    if (!load_asset_meta(meta_path_, meta_, error)) {
        return false;
    }
    opened_ = true;
    return true;
}

std::vector<ImportSettingsSession::FileSnapshot> ImportSettingsSession::snapshot_files() const {
    std::vector<std::filesystem::path> paths;
    for (const AssetProduct& product : meta_.products) {
        paths.push_back(resolve(product.path));
    }
    paths.push_back(resolve(meta_.staged_path));
    paths.push_back(meta_path_);

    std::vector<FileSnapshot> snapshots;
    std::vector<std::filesystem::path> seen;
    for (const std::filesystem::path& raw : paths) {
        if (raw.empty()) {
            continue;
        }
        const std::filesystem::path path = raw.lexically_normal();
        if (std::find(seen.begin(), seen.end(), path) != seen.end()) {
            continue;
        }
        seen.push_back(path);
        FileSnapshot snapshot;
        snapshot.path = path;
        if (std::filesystem::is_regular_file(path)) {
            snapshot.existed = read_all(path, snapshot.bytes);
        }
        snapshots.push_back(std::move(snapshot));
    }
    return snapshots;
}

bool ImportSettingsSession::restore_files(const std::vector<FileSnapshot>& snapshots,
                                          std::string* error) const {
    bool ok = true;
    for (const FileSnapshot& snapshot : snapshots) {
        std::error_code code;
        if (!snapshot.existed) {
            std::filesystem::remove(snapshot.path, code);
            continue;
        }
        std::string write_error;
        if (!write_all_atomic(snapshot.path, snapshot.bytes, &write_error)) {
            ok = false;
            if (error != nullptr) {
                if (!error->empty()) {
                    *error += "; ";
                }
                *error += write_error;
            }
        }
    }
    return ok;
}

bool ImportSettingsSession::apply(const ImportOptions& options, std::string* error) {
    return apply_impl(options, true, error);
}

bool ImportSettingsSession::apply_impl(const ImportOptions& options, bool record_history,
                                       std::string* error) {
    if (!opened_) {
        set_error(error, "no import settings session is open");
        return false;
    }
    if (options == meta_.options) {
        return true;
    }

    const ImportOptions previous = meta_.options;
    const std::vector<FileSnapshot> snapshots = snapshot_files();
    ImportResult result;
    std::string local_error;
    bool ok = false;
    try {
        ok = pipeline_.reimport_meta(meta_path_, options, result, &local_error);
    } catch (const std::exception& exception) {
        ok = false;
        local_error = std::string("import threw: ") + exception.what();
    } catch (...) {
        ok = false;
        local_error = "import threw an unknown exception";
    }

    if (!ok) {
        std::string restore_error;
        (void)restore_files(snapshots, &restore_error);
        AssetMeta restored;
        if (load_asset_meta(meta_path_, restored, nullptr)) {
            meta_ = restored;
        }
        if (!restore_error.empty()) {
            local_error += "; rollback: " + restore_error;
        }
        set_error(error, local_error.empty() ? "import failed" : local_error);
        return false;
    }

    meta_ = result.meta;
    ++apply_count_;
    if (record_history && !undo_.applying()) {
        undo_.record(
            "Import Settings",
            [this, previous]() {
                std::string ignored;
                (void)apply_impl(previous, false, &ignored);
            },
            [this, options]() {
                std::string ignored;
                (void)apply_impl(options, false, &ignored);
            });
    }
    return true;
}

bool ImportSettingsSession::set_material_class(MaterialClass material_class, std::string* error) {
    ImportOptions next = meta_.options;
    next.material.material_class = material_class;
    return apply(next, error);
}

bool ImportSettingsSession::set_mesh_scale(f32 scale, std::string* error) {
    ImportOptions next = meta_.options;
    next.mesh.scale = scale;
    return apply(next, error);
}

bool ImportSettingsSession::set_lod_bias(f32 lod_bias, std::string* error) {
    ImportOptions next = meta_.options;
    next.mesh.lod_bias = lod_bias;
    return apply(next, error);
}

bool ImportSettingsSession::undo() {
    return undo_.undo();
}

bool ImportSettingsSession::redo() {
    return undo_.redo();
}

} // namespace whale::editor
