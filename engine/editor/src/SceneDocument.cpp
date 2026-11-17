#include "whale/editor/SceneDocument.h"

#include "whale/core/AtomicFile.h"
#include "whale/core/Log.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"

#include <fstream>
#include <iterator>
#include <span>
#include <system_error>
#include <utility>

namespace whale::editor {

bool UnsavedPrompt::request(UnsavedAction action, bool dirty) {
    if (action == UnsavedAction::None) {
        return false;
    }
    last_choice_ = UnsavedChoice::None;
    if (!dirty) {
        pending_ = false;
        action_ = UnsavedAction::None;
        return false;
    }
    // a decision already resolved for this action
    // is still travelling to its downstream step. Do not prompt twice; a
    // different action is unaffected and starts a fresh prompt.
    if (carried_choice_enabled_ && carry_action_ == action &&
        (carry_choice_ == UnsavedChoice::Save || carry_choice_ == UnsavedChoice::Discard)) {
        return false;
    }
    pending_ = true;
    action_ = action;
    ++prompt_count_;
    return true;
}

void UnsavedPrompt::resolve(UnsavedChoice choice) {
    if (!pending_) {
        return;
    }
    const UnsavedAction resolved_action = action_;
    last_choice_ = choice;
    if (choice == UnsavedChoice::None) {
        // Still waiting on the user; no carry is created or altered.
        return;
    }
    pending_ = false;
    action_ = UnsavedAction::None;
    if (!carried_choice_enabled_) {
        return;
    }
    if (choice == UnsavedChoice::Save || choice == UnsavedChoice::Discard) {
        // Store the decision with its action; a stale carry for another action
        // is superseded by this newer resolution.
        carry_action_ = resolved_action;
        carry_choice_ = choice;
    } else if (choice == UnsavedChoice::Cancel) {
        // Veto: the downstream step must see no decision for any action.
        carry_action_ = UnsavedAction::None;
        carry_choice_ = UnsavedChoice::None;
    }
}

UnsavedChoice UnsavedPrompt::consume_for(UnsavedAction action) {
    if (action == UnsavedAction::None || carry_action_ != action) {
        return UnsavedChoice::None;
    }
    if (carry_choice_ != UnsavedChoice::Save && carry_choice_ != UnsavedChoice::Discard) {
        return UnsavedChoice::None;
    }
    const UnsavedChoice consumed = carry_choice_;
    carry_action_ = UnsavedAction::None;
    carry_choice_ = UnsavedChoice::None;
    return consumed;
}

void UnsavedPrompt::reset() {
    pending_ = false;
    action_ = UnsavedAction::None;
    last_choice_ = UnsavedChoice::None;
    carry_action_ = UnsavedAction::None;
    carry_choice_ = UnsavedChoice::None;
}

SceneDocument::SceneDocument(Scene& scene, std::filesystem::path autosave_path)
    : scene_(scene), autosave_path_(std::move(autosave_path)) {}

std::string SceneDocument::display_title() const {
    const std::string name = path_.empty() ? "Untitled" : path_.filename().string();
    return name + (dirty_ ? "*" : "") + " - whale editor";
}

void SceneDocument::new_document() {
    for (const SceneTextExtension& extension : options_.extensions) {
        if (extension.reset) {
            extension.reset();
        }
    }
    scene_.clear();
    path_.clear();
    dirty_ = false;
}

bool SceneDocument::open(const std::filesystem::path& path, std::string* error) {
    std::string contents;
    if (!load_file(path, contents, error)) {
        return false;
    }
    // load_scene_json restores the live scene on failure, but this path has
    // already reset the extension tables. Snapshot the document as well so a
    // malformed file leaves both the scene and its extension state intact.
    const std::string previous = snapshot();
    for (const SceneTextExtension& extension : options_.extensions) {
        if (extension.reset) {
            extension.reset();
        }
    }
    if (!load_scene_json(scene_, scene_.components(), contents, options_, error)) {
        if (!previous.empty()) {
            std::string restore_error;
            if (!restore(previous, &restore_error)) {
                WHALE_LOG_ERROR("editor", "failed to restore the scene after a rejected open: {}",
                              restore_error);
            }
        }
        return false;
    }
    path_ = path;
    dirty_ = false;
    return true;
}

bool SceneDocument::save(std::string* error) {
    if (path_.empty()) {
        if (error != nullptr) {
            *error = "the scene has no path; use Save As";
        }
        return false;
    }
    return save_as(path_, error);
}

bool SceneDocument::save_as(const std::filesystem::path& path, std::string* error) {
    // Overwriting is guarded by a real parse, not an extension or byte-prefix
    // sniff: an existing file that is not an whalescene document must never be
    // replaced by a save, even when a crafted prefix mentions the format
    // tokens. An unreadable existing file also refuses, so the guard is
    // fail-closed.
    std::error_code exists_code;
    if (std::filesystem::is_regular_file(path, exists_code) && !exists_code) {
        std::string existing;
        if (!load_file(path, existing, error)) {
            if (error != nullptr && error->empty()) {
                *error = "cannot read the existing file to verify it is a scene document";
            }
            return false;
        }
        if (!is_scene_json(existing)) {
            if (error != nullptr) {
                *error = "refusing to overwrite a file that is not an whalescene document";
            }
            return false;
        }
    }
    const std::string contents = save_scene_json(scene_, scene_.components(), options_);
    if (!write_file(path, contents, error)) {
        return false;
    }
    path_ = path;
    dirty_ = false;
    return true;
}

bool SceneDocument::autosave(std::string* error) {
    const std::string contents = save_scene_json(scene_, scene_.components(), options_);
    if (!write_file(autosave_path_, contents, error)) {
        return false;
    }
    WHALE_LOG_INFO("editor", "autosaved scene to '{}'", autosave_path_.string());
    return true;
}

bool SceneDocument::autosave_before_pie(std::string* error) {
    WHALE_LOG_INFO("editor", "autosaving before play-in-editor");
    return autosave(error);
}

std::string SceneDocument::snapshot() const {
    return save_scene_json(scene_, scene_.components(), options_);
}

bool SceneDocument::restore(std::string_view snapshot, std::string* error) {
    for (const SceneTextExtension& extension : options_.extensions) {
        if (extension.reset) {
            extension.reset();
        }
    }
    return load_scene_json(scene_, scene_.components(), snapshot, options_, error);
}

void SceneDocument::set_external_components(std::vector<SceneComponentCodec> codecs) {
    options_.external_components = std::move(codecs);
}

void SceneDocument::set_extensions(std::vector<SceneTextExtension> extensions) {
    options_.extensions = std::move(extensions);
}

bool SceneDocument::write_file(const std::filesystem::path& path, std::string_view contents,
                               std::string* error) {
    return whale::core::write_file_atomic(
        path, std::span<const u8>(reinterpret_cast<const u8*>(contents.data()), contents.size()),
        error);
}

bool SceneDocument::load_file(const std::filesystem::path& path, std::string& contents,
                              std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open '" + path.string() + "'";
        }
        return false;
    }
    contents.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    if (!file.good() && !file.eof()) {
        if (error != nullptr) {
            *error = "failed while reading '" + path.string() + "'";
        }
        return false;
    }
    return true;
}

} // namespace whale::editor
