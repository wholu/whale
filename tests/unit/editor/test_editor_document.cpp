#include "whale/editor/EditorComponents.h"
#include "whale/editor/SceneDocument.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

struct TempSceneFile {
    std::filesystem::path path;

    TempSceneFile() {
        const auto unique =
            std::to_string(static_cast<unsigned long long>(std::filesystem::file_time_type::clock::now()
                                                               .time_since_epoch()
                                                               .count()));
        path = std::filesystem::temp_directory_path() / ("whale-m12-" + unique + ".whalescene");
    }
    ~TempSceneFile() {
        std::error_code code;
        std::filesystem::remove(path, code);
        std::filesystem::remove(path.string() + ".tmp", code);
    }
};

void add_editor_material_codec(SceneDocument& document, Scene& scene) {
    SceneComponentCodec codec;
    codec.name = "EditorMaterialComponent";
    codec.version = 1;
    codec.save = [&scene](Entity entity, std::vector<u8>& payload) {
        const EditorMaterialComponent* material =
            scene.registry().try_get<EditorMaterialComponent>(entity);
        if (material == nullptr) {
            return false;
        }
        payload.resize(sizeof(*material));
        std::memcpy(payload.data(), material, sizeof(*material));
        return true;
    };
    codec.load = [&scene](Entity entity, std::span<const u8> payload) {
        if (payload.size() != sizeof(EditorMaterialComponent) || !scene.registry().valid(entity)) {
            return false;
        }
        EditorMaterialComponent& material =
            scene.registry().emplace_or_replace<EditorMaterialComponent>(entity);
        std::memcpy(&material, payload.data(), payload.size());
        return true;
    };
    document.set_external_components({std::move(codec)});
}

Entity find_entity(Scene& scene, std::string_view name) {
    for (Entity entity : scene.registry().entities()) {
        const NameComponent* component = scene.registry().try_get<NameComponent>(entity);
        if (component != nullptr && component->name == name) {
            return entity;
        }
    }
    return kInvalidEntity;
}

} // namespace

TEST_CASE(editor_document_dirty_transitions) {
    TempSceneFile file;
    Scene scene;
    SceneDocument document(scene, file.path);
    CHECK(!document.dirty());
    CHECK(document.path().empty());
    CHECK(document.display_title() == "Untitled - whale editor");

    document.mark_dirty();
    CHECK(document.dirty());
    CHECK(document.display_title() == "Untitled* - whale editor");

    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{"saved"});
    std::string error;
    REQUIRE(document.save_as(file.path, &error));
    CHECK(!document.dirty());
    CHECK(document.path() == file.path);
    CHECK(document.display_title() == file.path.filename().string() + " - whale editor");

    scene.registry().get<NameComponent>(entity).name = "changed";
    document.mark_dirty();
    CHECK(document.dirty());
    REQUIRE(document.save(&error));
    CHECK(!document.dirty());

    document.new_document();
    CHECK(!document.dirty());
    CHECK(document.path().empty());
    CHECK(scene.registry().live_count() == 0u);
}

TEST_CASE(editor_document_round_trips_editor_material) {
    TempSceneFile file;
    Scene scene;
    SceneDocument document(scene, file.path);
    add_editor_material_codec(document, scene);

    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{"material"});
    EditorMaterialComponent material;
    material.base_color = Vec4{0.1f, 0.2f, 0.3f, 0.4f};
    material.metallic = 0.75f;
    material.roughness = 0.2f;
    material.emissive_strength = 1.5f;
    scene.registry().emplace<EditorMaterialComponent>(entity, material);

    std::string error;
    REQUIRE(document.save_as(file.path, &error));

    Scene loaded;
    SceneDocument loaded_document(loaded, file.path);
    add_editor_material_codec(loaded_document, loaded);
    REQUIRE(loaded_document.open(file.path, &error));
    CHECK(!loaded_document.dirty());

    const Entity loaded_entity = find_entity(loaded, "material");
    REQUIRE(loaded_entity != kInvalidEntity);
    const EditorMaterialComponent& loaded_material =
        loaded.registry().get<EditorMaterialComponent>(loaded_entity);
    CHECK(std::abs(loaded_material.base_color.x - 0.1f) < 1.0e-5f);
    CHECK(std::abs(loaded_material.base_color.w - 0.4f) < 1.0e-5f);
    CHECK(std::abs(loaded_material.metallic - 0.75f) < 1.0e-5f);
    CHECK(std::abs(loaded_material.roughness - 0.2f) < 1.0e-5f);
    CHECK(std::abs(loaded_material.emissive_strength - 1.5f) < 1.0e-5f);
}

TEST_CASE(editor_document_codec_validate_rejects_bad_payload) {
    Scene scene;
    SceneDocument document(scene, "");
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{"bad"});

    SceneComponentCodec codec;
    codec.name = "RejectedCodec";
    codec.save = [](Entity, std::vector<u8>& payload) {
        payload = {1, 2, 3};
        return true;
    };
    codec.load = [](Entity, std::span<const u8>) { return true; };
    bool validate_called = false;
    codec.validate = [&validate_called](Entity, std::span<const u8> payload) {
        validate_called = true;
        return payload.size() == 4; // deliberately reject the 3-byte payload
    };
    document.set_external_components({std::move(codec)});

    const std::string json = document.snapshot();
    CHECK(validate_called);
    CHECK(json.find("RejectedCodec") == std::string::npos);

    // A codec without validate keeps the v1 behaviour: its payload is emitted.
    SceneComponentCodec permissive;
    permissive.name = "AllowedCodec";
    permissive.save = [](Entity, std::vector<u8>& payload) {
        payload = {1, 2, 3};
        return true;
    };
    permissive.load = [](Entity, std::span<const u8>) { return true; };
    document.set_external_components({std::move(permissive)});
    CHECK(document.snapshot().find("AllowedCodec") != std::string::npos);
}

TEST_CASE(editor_document_autosave_is_a_recovery_copy) {
    TempSceneFile file;
    Scene scene;
    const auto autosave = std::filesystem::temp_directory_path() / (file.path.filename().string() + ".auto");
    SceneDocument document(scene, autosave);
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{"autosaved"});
    document.mark_dirty();

    std::string error;
    REQUIRE(document.autosave(&error));
    CHECK(document.dirty());
    CHECK(document.path().empty());
    CHECK(std::filesystem::exists(autosave));

    Scene recovered;
    SceneDocument recovered_document(recovered, autosave);
    REQUIRE(recovered_document.open(autosave, &error));
    CHECK(find_entity(recovered, "autosaved") != kInvalidEntity);

    std::error_code code;
    std::filesystem::remove(autosave, code);
}

TEST_CASE(editor_document_open_rejects_bad_file_without_clearing_scene) {
    TempSceneFile file;
    Scene scene;
    SceneDocument document(scene, file.path);
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{"survivor"});

    std::string error;
    CHECK(!document.open("definitely-missing-scene.whalescene", &error));
    CHECK(!error.empty());
    CHECK(scene.registry().live_count() == 1u);
}

TEST_CASE(editor_document_failed_open_keeps_the_current_scene) {
    TempSceneFile file;
    Scene scene;
    SceneDocument document(scene, file.path);
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{"survivor"});
    document.mark_dirty();

    // The loader clears the live scene after structural validation but before
    // document extensions are decoded. A corrupt extension block must reject
    // the open without destroying the document that is already open.
    SceneTextExtension extension;
    extension.name = "strict_extension";
    extension.version = 1;
    extension.save = [](const SceneSerializationContext&, std::string& text) {
        text = "ok";
        return true;
    };
    extension.load = [](u32, std::string_view text, const SceneSerializationContext&,
                        std::string* error) {
        if (text != "ok") {
            if (error != nullptr) {
                *error = "extension rejected the document";
            }
            return false;
        }
        return true;
    };
    document.set_extensions({std::move(extension)});

    {
        std::ofstream out(file.path, std::ios::binary | std::ios::trunc);
        REQUIRE(static_cast<bool>(out));
        const std::string rejected =
            R"({"format":"whalescene","version":2,"entities":[],"extensions":{"strict_extension":{"version":1,"data":"corrupt"}}})";
        out.write(rejected.data(), static_cast<std::streamsize>(rejected.size()));
        REQUIRE(out.good());
    }

    std::string error;
    CHECK(!document.open(file.path, &error));
    CHECK(error.find("extension") != std::string::npos);
    CHECK(scene.registry().live_count() == 1u);
    CHECK(find_entity(scene, "survivor") != kInvalidEntity);
    CHECK(document.dirty());
    CHECK(document.path().empty());
}

TEST_CASE(editor_unsaved_prompt_state_machine) {
    UnsavedPrompt prompt;
    CHECK(!prompt.pending());
    CHECK(!prompt.request(UnsavedAction::NewScene, false));
    CHECK(!prompt.pending());

    CHECK(prompt.request(UnsavedAction::NewScene, true));
    CHECK(prompt.pending());
    CHECK(prompt.action() == UnsavedAction::NewScene);
    prompt.resolve(UnsavedChoice::Cancel);
    CHECK(!prompt.pending());
    CHECK(prompt.last_choice() == UnsavedChoice::Cancel);

    CHECK(prompt.request(UnsavedAction::Quit, true));
    prompt.resolve(UnsavedChoice::Discard);
    CHECK(!prompt.pending());
    CHECK(prompt.last_choice() == UnsavedChoice::Discard);

    CHECK(prompt.request(UnsavedAction::OpenScene, true));
    prompt.resolve(UnsavedChoice::Save);
    CHECK(!prompt.pending());
    CHECK(prompt.last_choice() == UnsavedChoice::Save);

    prompt.reset();
    CHECK(prompt.last_choice() == UnsavedChoice::None);

    // opt-in carried
    // choice. The default-off prompt above must remain byte-for-byte identical
    // in behaviour; all of the following runs on a separate, opted-in instance.
    UnsavedPrompt carried;
    CHECK(!carried.carried_choice_enabled());
    carried.set_carried_choice_enabled(true);
    CHECK(carried.carried_choice_enabled());

    // (1) Clean parity: no prompt and no carry for a clean document.
    CHECK(!carried.request(UnsavedAction::NewScene, false));
    CHECK(carried.carry_count() == 0);
    CHECK(carried.prompt_count() == 0);

    // (2) Dirty Save: the resolved decision is carried with its action and
    // consumed exactly once by the downstream step.
    CHECK(carried.request(UnsavedAction::OpenScene, true));
    CHECK(carried.prompt_count() == 1);
    carried.resolve(UnsavedChoice::Save);
    CHECK(carried.last_choice() == UnsavedChoice::Save);
    CHECK(carried.carry_count() == 1);
    CHECK(carried.consume_for(UnsavedAction::OpenScene) == UnsavedChoice::Save);
    CHECK(carried.carry_count() == 0);
    CHECK(carried.consume_for(UnsavedAction::OpenScene) == UnsavedChoice::None);

    // (3) Suppressed re-prompt: while a carry exists for OpenScene, another
    // dirty request for it neither prompts nor increments the count. A
    // different action still starts a fresh prompt.
    CHECK(carried.request(UnsavedAction::OpenScene, true));
    carried.resolve(UnsavedChoice::Discard);
    const usize prompts_after_open = carried.prompt_count();
    CHECK(carried.carry_count() == 1);
    CHECK(!carried.request(UnsavedAction::OpenScene, true));
    CHECK(carried.prompt_count() == prompts_after_open);
    CHECK(carried.request(UnsavedAction::Quit, true));
    CHECK(carried.prompt_count() == prompts_after_open + 1);

    // (4) Discard carry consumed once, last_choice parity preserved. The new
    // Quit resolution supersedes the stale OpenScene carry.
    carried.resolve(UnsavedChoice::Discard);
    CHECK(carried.last_choice() == UnsavedChoice::Discard);
    CHECK(carried.carry_count() == 1);
    CHECK(carried.consume_for(UnsavedAction::OpenScene) == UnsavedChoice::None);
    CHECK(carried.consume_for(UnsavedAction::Quit) == UnsavedChoice::Discard);
    CHECK(carried.last_choice() == UnsavedChoice::Discard);
    CHECK(carried.consume_for(UnsavedAction::Quit) == UnsavedChoice::None);

    // (5) Cancel veto: a cancelled resolution clears any carry for every
    // action and leaves nothing pending.
    CHECK(carried.request(UnsavedAction::NewScene, true));
    carried.resolve(UnsavedChoice::Save);
    CHECK(carried.carry_count() == 1);
    CHECK(carried.request(UnsavedAction::Quit, true));
    carried.resolve(UnsavedChoice::Cancel);
    CHECK(!carried.pending());
    CHECK(carried.last_choice() == UnsavedChoice::Cancel);
    CHECK(carried.carry_count() == 0);
    CHECK(carried.consume_for(UnsavedAction::NewScene) == UnsavedChoice::None);
    CHECK(carried.consume_for(UnsavedAction::Quit) == UnsavedChoice::None);

    // (6) reset() clears the carry; the next dirty request for the same action
    // prompts again exactly once and is then suppressed by the new carry.
    CHECK(carried.request(UnsavedAction::OpenScene, true));
    carried.resolve(UnsavedChoice::Save);
    CHECK(carried.carry_count() == 1);
    carried.reset();
    CHECK(carried.carry_count() == 0);
    CHECK(carried.consume_for(UnsavedAction::OpenScene) == UnsavedChoice::None);
    const usize prompts_before_reset_request = carried.prompt_count();
    CHECK(carried.request(UnsavedAction::OpenScene, true));
    CHECK(carried.prompt_count() == prompts_before_reset_request + 1);
    carried.resolve(UnsavedChoice::Save);
    const usize prompts_after_resolve = carried.prompt_count();
    CHECK(!carried.request(UnsavedAction::OpenScene, true));
    CHECK(carried.prompt_count() == prompts_after_resolve);

    // Explicit opt-in OFF parity: no carry is ever created, no re-prompt is
    // suppressed, and disabling discards an existing carry.
    UnsavedPrompt legacy;
    CHECK(!legacy.carried_choice_enabled());
    CHECK(!legacy.request(UnsavedAction::OpenScene, false));
    CHECK(legacy.carry_count() == 0);
    CHECK(legacy.prompt_count() == 0);
    CHECK(legacy.request(UnsavedAction::OpenScene, true));
    legacy.resolve(UnsavedChoice::Save);
    CHECK(legacy.last_choice() == UnsavedChoice::Save);
    CHECK(legacy.carry_count() == 0);
    CHECK(legacy.consume_for(UnsavedAction::OpenScene) == UnsavedChoice::None);
    CHECK(legacy.prompt_count() == 1);
    CHECK(legacy.request(UnsavedAction::OpenScene, true));
    CHECK(legacy.prompt_count() == 2);

    carried.set_carried_choice_enabled(false);
    CHECK(carried.carry_count() == 0);
    CHECK(carried.consume_for(UnsavedAction::OpenScene) == UnsavedChoice::None);
    CHECK(carried.request(UnsavedAction::OpenScene, true));
    CHECK(carried.prompt_count() == prompts_after_resolve + 1);
}

TEST_CASE(editor_document_save_as_refuses_to_overwrite_non_scene) {
    TempSceneFile file;
    // A non-scene file occupying the target path whose first 512 bytes mention
    // the format tokens: the byte-prefix sniff accepted this, the full parse
    // must not.
    std::string forged = "{\"note\": \"mentions format and whalescene tokens\", ";
    forged += std::string(600, 'x');
    forged += "}";
    {
        std::ofstream out(file.path, std::ios::binary | std::ios::trunc);
        out.write(forged.data(), static_cast<std::streamsize>(forged.size()));
        REQUIRE(out.good());
    }

    Scene scene;
    (void)scene.create_with_transform();
    SceneDocument document(scene, file.path);
    std::string error;
    CHECK(!document.save_as(file.path, &error));
    CHECK(!error.empty());
    CHECK(error.find("not an whalescene") != std::string::npos);

    // The same refusal applies to an existing file that is not JSON at all; the
    // .whalescene extension alone never satisfies the guard.
    TempSceneFile garbage;
    {
        std::ofstream out(garbage.path, std::ios::binary | std::ios::trunc);
        out.write("\x00\x01\x02garbage bytes", 16);
        REQUIRE(out.good());
    }
    error.clear();
    CHECK(!document.save_as(garbage.path, &error));
    CHECK(error.find("not an whalescene") != std::string::npos);

    // Once the target path is free the save proceeds, and overwriting the scene
    // document it produced stays allowed.
    std::error_code code;
    std::filesystem::remove(file.path, code);
    std::filesystem::remove(garbage.path, code);
    error.clear();
    REQUIRE(document.save_as(file.path, &error));
    CHECK(document.path() == file.path);
    document.mark_dirty();
    REQUIRE(document.save_as(file.path, &error));
    CHECK(!document.dirty());
}
