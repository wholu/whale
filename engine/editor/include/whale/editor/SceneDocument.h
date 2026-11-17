#pragma once

#include "whale/core/Config.h"
#include "whale/scene/SceneSerialization.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace whale {
class Scene;
}

namespace whale::editor {

enum class UnsavedAction {
    None,
    NewScene,
    OpenScene,
    Quit,
};

enum class UnsavedChoice {
    None,
    Save,
    Discard,
    Cancel,
};

// Small, UI-independent state machine for the "Save / Discard / Cancel" modal.
// EditorApp owns the ImGui popup; tests drive the transitions directly.
//


// asset is opened elsewhere, carrying the user's change-handling decision into
// the deferred step. Whale has no prefab-editor asset-open host, so only the
// prompt/change-handling contract is ported, not the prefab mode itself.
class UnsavedPrompt {
public:
    // Returns true when a prompt must be shown. A clean document proceeds immediately.
    bool request(UnsavedAction action, bool dirty);
    void resolve(UnsavedChoice choice);

    [[nodiscard]] bool pending() const { return pending_; }
    [[nodiscard]] UnsavedAction action() const { return action_; }
    [[nodiscard]] UnsavedChoice last_choice() const { return last_choice_; }
    void reset();


    // existing host keeps the original one-shot prompt behaviour. Disabling
    // discards any carry so it can never leak into a later flow.
    void set_carried_choice_enabled(bool enabled) noexcept {
        carried_choice_enabled_ = enabled;
        if (!enabled) {
            carry_action_ = UnsavedAction::None;
            carry_choice_ = UnsavedChoice::None;
        }
    }
    [[nodiscard]] bool carried_choice_enabled() const noexcept {
        return carried_choice_enabled_;
    }

    // Consumes the Save/Discard decision recorded for `action` exactly once;
    // subsequent calls (and calls for another action) yield None.
    [[nodiscard]] UnsavedChoice consume_for(UnsavedAction action);

    // Observability for the state-machine tests and diagnostics.
    [[nodiscard]] usize carry_count() const noexcept {
        return carry_action_ != UnsavedAction::None ? 1 : 0;
    }
    [[nodiscard]] usize prompt_count() const noexcept { return prompt_count_; }

private:
    bool pending_ = false;
    UnsavedAction action_ = UnsavedAction::None;
    UnsavedChoice last_choice_ = UnsavedChoice::None;

    bool carried_choice_enabled_ = false;
    UnsavedAction carry_action_ = UnsavedAction::None;
    UnsavedChoice carry_choice_ = UnsavedChoice::None;
    // Cumulative: reset() clears the carry, not the count of prompts shown.
    usize prompt_count_ = 0;
};

// Owns the scene file path, dirty flag, and .whalescene IO. It never touches selection or
// undo; EditorApp coordinates those around open/new/save.
class SceneDocument {
public:
    explicit SceneDocument(Scene& scene,
                           std::filesystem::path autosave_path = ".whale/autosave.whalescene");

    SceneDocument(const SceneDocument&) = delete;
    SceneDocument& operator=(const SceneDocument&) = delete;

    [[nodiscard]] Scene& scene() noexcept { return scene_; }
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
    [[nodiscard]] bool dirty() const noexcept { return dirty_; }
    [[nodiscard]] std::string display_title() const;

    void mark_dirty() noexcept { dirty_ = true; }
    void mark_clean() noexcept { dirty_ = false; }

    // Empties the scene, clears the path, and marks the document clean.
    void new_document();

    [[nodiscard]] bool open(const std::filesystem::path& path, std::string* error = nullptr);
    [[nodiscard]] bool save(std::string* error = nullptr);
    [[nodiscard]] bool save_as(const std::filesystem::path& path, std::string* error = nullptr);
    // Recovery copy; never changes path/dirty.
    [[nodiscard]] bool autosave(std::string* error = nullptr);
    [[nodiscard]] bool autosave_before_pie(std::string* error = nullptr);

    [[nodiscard]] std::string snapshot() const;
    [[nodiscard]] bool restore(std::string_view snapshot, std::string* error = nullptr);

    void set_external_components(std::vector<SceneComponentCodec> codecs);
    // Document-level editor tables (E2 registers the prefab instance/override ledger
    // here). Replaces any previously registered extensions.
    void set_extensions(std::vector<SceneTextExtension> extensions);
    [[nodiscard]] const SceneSerializationOptions& serialization_options() const {
        return options_;
    }

    [[nodiscard]] const std::filesystem::path& autosave_path() const noexcept {
        return autosave_path_;
    }

private:
    [[nodiscard]] bool write_file(const std::filesystem::path& path, std::string_view contents,
                                  std::string* error);
    [[nodiscard]] bool load_file(const std::filesystem::path& path, std::string& contents,
                                 std::string* error);

    Scene& scene_;
    std::filesystem::path path_;
    std::filesystem::path autosave_path_;
    bool dirty_ = false;
    SceneSerializationOptions options_;
};

} // namespace whale::editor
