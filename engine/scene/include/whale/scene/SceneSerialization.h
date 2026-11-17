#pragma once

#include "whale/core/Config.h"
#include "whale/scene/ComponentRegistry.h"
#include "whale/scene/Entity.h"

#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale {

class Scene;

// Current .whalescene JSON schema version. The format is deliberately hand rolled so the
// scene module stays free of third-party JSON dependencies.
//
// v1 is entities and components only. v2 adds an optional "extensions" object for
// editor-owned tables (prefab instances and overrides in E2). Loading v1 keeps every
// entity an ordinary entity; saving always writes the current version.
inline constexpr u32 kSceneJsonVersion = 2;
inline constexpr u32 kSceneJsonMinVersion = 1;
inline constexpr std::string_view kSceneJsonFormat = "whalescene";

// Component types owned by a layer above the scene (the editor material, for example)
// can ride along in the same document without entering the scene ComponentRegistry.
// Payload bytes are the layer's own versioned encoding.
struct SceneComponentCodec {
    std::string name;
    u32 version = 1;
    std::function<bool(Entity, std::vector<u8>&)> save;
    std::function<bool(Entity, std::span<const u8>)> load;
    // Optional v2 guard: called with the freshly written payload before it is
    // emitted. A codec can reject a payload its own loader could not consume
    // (for example a non-finite float) without performing a side-effecting load
    // on the live entity. When unset, save behaves exactly as before.
    std::function<bool(Entity, std::span<const u8>)> validate;
};

// Serial ids are the only sanctioned way to reference an entity from an extension:
// they survive a save/load round trip even though packed handles are also preserved.
// to_serial returns kInvalidSerialEntity when the entity is not part of the document
// (excluded by a filtered save, destroyed, or never live); from_serial returns
// kInvalidEntity for that sentinel and for any id absent from the document.
struct SceneSerializationContext {
    std::function<u32(Entity)> to_serial;
    std::function<Entity(u32)> from_serial;
};

// A document-level, editor-owned payload. The scene module never interprets the
// text; it only stores it as a versioned, escaped JSON string. Extensions are what
// let E2 persist prefab instance/override tables without teaching the scene module
// what a prefab is.
struct SceneTextExtension {
    std::string name;
    u32 version = 1;
    // Return false (and leave `text` untouched) to omit the extension entirely.
    std::function<bool(const SceneSerializationContext&, std::string& text)> save;
    std::function<bool(u32 version, std::string_view text, const SceneSerializationContext&,
                       std::string* error)>
        load;
    // Called before a new/open/restore load so a v1 document (which has no
    // extension block) cannot inherit the previous document's tables.
    std::function<void()> reset;
    // v2: called in reverse order when a later extension fails to load, so an
    // extension that already published state outside the Scene can undo it.
    // Optional; extensions with no external side effects need not provide one.
    std::function<void()> rollback;
};

struct SceneSerializationOptions {
    std::vector<SceneComponentCodec> external_components;

    // When set, only entities for which this returns true are written. A
    // hierarchy link whose parent was excluded is written as a root so the
    // document stays self-contained and can be loaded additively. Null means
    // "every live entity" (the original whole-scene behaviour).
    std::function<bool(Entity)> include_entity;
    std::vector<SceneTextExtension> extensions;
};

// Writes a deterministic JSON document. Entities are numbered in hierarchy preorder
// (parents before children, siblings in insertion order) and also carry their packed
// Entity handle so a snapshot restore can recover the exact ids. Every component in the
// scene ComponentRegistry is written as a versioned hex payload; the name, local
// transform and parent link are additionally written as readable fields.
[[nodiscard]] std::string save_scene_json(Scene& scene, const ComponentRegistry& components,
                                          const SceneSerializationOptions& options = {});

// Parses and validates the whole document. The load runs in the caller's scene
// so document extensions can resolve against it and Registry::restore preserves
// the exact packed entity handles; the previous contents are held in a backup
// and swapped back if validation fails. An unsupported format/version or
// malformed JSON returns false and leaves the scene untouched. Unknown component
// names or versions are skipped with a warning, so a newer file stays loadable
// in an older editor.
[[nodiscard]] bool load_scene_json(Scene& scene, const ComponentRegistry& components, std::string_view json,
                                   const SceneSerializationOptions& options = {},
                                   std::string* error = nullptr);

// Same validation and load path, but entities are added to the existing scene
// instead of replacing it. Existing handles are never reused: an entity whose
// saved handle is already live is created with a fresh one. Parent links are
// resolved through the document's serial ids, so a cell document can be loaded
// next to other cells. Returns false before mutating anything when the JSON is
// invalid, exactly like load_scene_json.
//
// `created_entities`, when supplied, is cleared and receives exactly the
// entities this call added. A streaming commit uses it instead of diffing the
// whole registry before and after the load, so apply cost is O(cell) rather
// than O(scene). The list is also populated on a late component-payload
// failure, which lets the caller roll back the partial cell.
// v2: a scene document parsed off the main thread. The prepared form owns the
// parsed DOM and the validated entity records, so the commit path never parses
// the JSON again. Movable, not copyable; the parser is the only producer.
class PreparedScene {
public:
    PreparedScene();
    ~PreparedScene();
    PreparedScene(const PreparedScene&) = delete;
    PreparedScene& operator=(const PreparedScene&) = delete;
    PreparedScene(PreparedScene&&) noexcept;
    PreparedScene& operator=(PreparedScene&&) noexcept;

    [[nodiscard]] u32 entity_count() const noexcept;

    // Applies the prepared records additively or as a full replacement.
    bool apply(Scene& scene, const ComponentRegistry& components, const SceneSerializationOptions& options,
               bool additive, std::string* error, std::vector<Entity>* created_entities) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    friend std::unique_ptr<PreparedScene> prepare_scene(std::string_view, std::string*);
};

[[nodiscard]] std::unique_ptr<PreparedScene> prepare_scene(std::string_view json, std::string* error);

[[nodiscard]] bool load_scene_json_additive(Scene& scene, const ComponentRegistry& components,
                                            std::string_view json,
                                            const SceneSerializationOptions& options = {},
                                            std::string* error = nullptr,
                                            std::vector<Entity>* created_entities = nullptr);

// A full parse of `json` followed by the same skeleton checks load_scene_json
// applies (format mark, supported version, entities array), without decoding
// any entity. Overwrite guards should use this instead of sniffing the first
// bytes, so a file that merely mentions the format tokens in its prefix is
// still refused.
[[nodiscard]] bool is_scene_json(std::string_view json);
// Parses a scene document on the caller's thread and reports how many entity
// records it declares. Used by streaming workers to prepare a per-cell upload
// estimate without touching the live Scene.
[[nodiscard]] bool count_scene_json_entities(std::string_view json, u32& count);

} // namespace whale
