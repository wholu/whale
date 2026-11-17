#pragma once

#include "whale/math/AABB.h"
#include "whale/mosaic/Mosaic.h"

#include <array>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace whale {

// ---------------------------------------------------------------------------
// Stable actor identity
// ---------------------------------------------------------------------------

// 128-bit identity derived from the world name, actor name, and source cell.
// The value is stable across runs, machines, and directory layouts; it is the
// key of the one-file-per-actor store and of the world manifest. Nothing about
// the value depends on the current entity handle, which is recycled.
struct ActorGuid {
    u64 high = 0;
    u64 low = 0;

    [[nodiscard]] constexpr bool valid() const noexcept { return (high | low) != 0; }
    [[nodiscard]] constexpr bool operator==(const ActorGuid& other) const noexcept {
        return high == other.high && low == other.low;
    }
    [[nodiscard]] constexpr auto operator<=>(const ActorGuid& other) const noexcept {
        if (high != other.high) {
            return high <=> other.high;
        }
        return low <=> other.low;
    }

 // 32 lowercase hex characters, high word first.
    [[nodiscard]] std::string to_hex() const;
    [[nodiscard]] static std::optional<ActorGuid> from_hex(std::string_view text);
};

struct ActorGuidHash {
    [[nodiscard]] usize operator()(const ActorGuid& guid) const noexcept;
};

// FNV-1a over the canonical tuple "world\0actor\0x\0z". Two independent seeds
// fill the two words so a 64-bit collision does not immediately alias the
// 128-bit identity.
//
// The identity is CONTENT- ADDRESSED, which is what makes it stable across
// machines and directory layouts - and also what makes two authored actors that
// share a name and a cell collide. the reference resolves the same shape of collision in

// disambiguator ONLY for the colliding entries, so every non-colliding identity
// keeps its exact canonical bytes (those bytes are the one-file-per-actor store
// key and the manifest identity, and changing them would orphan a whole world's
// files). The disambiguator itself is fed by the host, so the identity function
// stays pure and the caller decides what "the same authored thing" means.
[[nodiscard]] ActorGuid make_actor_guid(std::string_view world_name, std::string_view actor_name,
                                        const CellCoord& cell, u64 collision_salt = 0ull);

// ---------------------------------------------------------------------------
// Data layers
// ---------------------------------------------------------------------------

enum class DataLayerPolicy : u8 {
 // Streamed with the normal load radius and hidden when the layer is off.
    Runtime = 0,
 // Cells containing an actor of this layer stay resident regardless of the
 // viewer distance (audio beds, quest actors, sky bridges, ...).
    AlwaysLoaded = 1,
 // Never requested by proximity; a tool or gameplay code calls request_load.
    Manual = 2,
};

struct DataLayerDefinition {
    std::string name;
    DataLayerPolicy policy = DataLayerPolicy::Runtime;
    bool initially_active = true;
    bool editor_visible = true;
 // Scales the runtime load radius for cells that contain this layer. Values
 // below 1 shrink the range, values above 1 grow it. Clamped to [0.25, 4].
    f32 loading_range_scale = 1.0f;
};

// Runtime state of the authored layer table. Definitions come from the world
// asset; activation and editor visibility are per-session toggles.
class DataLayerRegistry {
public:
    [[nodiscard]] bool add(DataLayerDefinition definition, std::string* error = nullptr);
    [[nodiscard]] bool contains(std::string_view name) const;
    [[nodiscard]] const DataLayerDefinition* find(std::string_view name) const;
    [[nodiscard]] const std::vector<DataLayerDefinition>& definitions() const noexcept {
        return definitions_;
    }

    [[nodiscard]] bool runtime_active(std::string_view name) const;
    bool set_runtime_active(std::string_view name, bool active);
    [[nodiscard]] bool editor_visible(std::string_view name) const;
    bool set_editor_visible(std::string_view name, bool visible);

    [[nodiscard]] usize active_count() const;
    [[nodiscard]] usize visible_count() const;

 // Used by the loader when a document contains a layer that the current
 // project does not define: unknown layers keep their actors visible and
 // active instead of silently disappearing.
    [[nodiscard]] bool is_active_or_unknown(std::string_view name) const;

private:
    [[nodiscard]] DataLayerDefinition* mutable_find(std::string_view name);

    std::vector<DataLayerDefinition> definitions_;
    std::unordered_map<std::string, usize> index_;
    std::vector<bool> active_;
};

// ---------------------------------------------------------------------------
// Actor records and the world manifest
// ---------------------------------------------------------------------------

struct ActorRecord {
    ActorGuid guid;
    std::string name;
    CellCoord cell;
    AABB bounds{};
    std::vector<std::string> layers;
 // Opaque authoring class tag. 0 is a static mesh actor; the runtime never
 // interprets it beyond the editor panel's counts.
    u32 class_id = 0;
 // Cooked mesh product path relative to the world's cooked content root,
 // and an optional cooked material product name. Empty means the runtime
 // draws the actor's unit-box proxy.
    std::string mesh;
    std::string material;
 // How the identity resolved when this record was added. Canonical means the
 // record owns "world\0name\0x\0z" verbatim; Salted means that tuple was
 // already taken, so the host's disambiguator was folded in (see
 // make_actor_guid). A record's file name and manifest identity are derived
 // from its guid, so this bit is the only way a tool can explain why two
 // same-named actors did not collide without guessing. It is never written to
 // disk: the manifest records the guid alone, and a reload of the same world
 // re-derives the same bit deterministically.
    enum class IdentityResolution : u8 {
        Canonical = 0,
        Salted = 1,
    };
    IdentityResolution identity_resolution = IdentityResolution::Canonical;

    [[nodiscard]] bool in_layer(std::string_view layer) const;
};

struct WorldAssetConfig {
    std::string name = "world";
 // The authored v1 world is 16 km square. Grid dimensions are derived:
 // floor(world_size / cell_size) on each axis.
    f32 world_size_m = 16384.0f;
    f32 cell_size_m = 256.0f;
    f32 origin_x = 0.0f;
    f32 origin_z = 0.0f;
    f32 min_y = -1024.0f;
    f32 max_y = 1024.0f;

    [[nodiscard]] CellGridConfig grid_config() const;
    [[nodiscard]] i32 cells_per_axis() const;
};

// The authored Mosaic asset: configuration, data layers, actor
// table, and the spatial index used by streaming and the editor. The manifest
// is a deterministic, line-oriented text document. Actor payloads live in one
// file per actor next to it (see ActorFileCellSource), never inside the manifest.
class WorldAsset {
public:
    WorldAsset();
    explicit WorldAsset(WorldAssetConfig config);

    [[nodiscard]] const WorldAssetConfig& config() const noexcept { return config_; }
    [[nodiscard]] const CellGrid& grid() const noexcept { return grid_; }
    [[nodiscard]] DataLayerRegistry& layers() noexcept { return layers_; }
    [[nodiscard]] const DataLayerRegistry& layers() const noexcept { return layers_; }

    [[nodiscard]] const std::vector<ActorRecord>& actors() const noexcept { return actors_; }
    [[nodiscard]] usize actor_count() const noexcept { return actors_.size(); }


 // the record carries an invalid one.
 //
 // Two records may now share a NAME (a cook that resolves two different
 // assets to the same basename, a world authored twice against a shared
 // library): when the canonical GUID is already taken, the incoming record's
 // identity is with a deterministic disambiguator so both survive,
 // exactly as the reference's HLOD setup adds the layer path to the actor name hash only

 // historical strictness - a world that must refuse a duplicate name rather
 // than disambiguate it - install a
 // std::function<u64(std::string_view)> that returns the sentinel
 // kActorIdentityCollisionRefused, and add_actor reports the duplicate as an
 // error exactly as before; see set_identity_salt_provider. The provider is
 // consulted only when a collision actually occurs, so a world with no
 // duplicate names is byte-identical to the previous behaviour.
    bool add_actor(ActorRecord record, std::string* error = nullptr);
    bool remove_actor(const ActorGuid& guid);
    [[nodiscard]] const ActorRecord* find_actor(const ActorGuid& guid) const;
    [[nodiscard]] const ActorRecord* find_actor_by_name(std::string_view name) const;

    [[nodiscard]] std::span<const u32> actors_in_cell(const CellCoord& cell) const;
    [[nodiscard]] usize actor_count_in_cell(const CellCoord& cell) const;
    [[nodiscard]] const std::vector<CellCoord>& cells_with_always_loaded_layers() const noexcept {
        return always_loaded_cells_;
    }

 // True when the cell can be streamed by proximity. A cell whose actors all
 // belong to Manual layers is only loaded through an explicit request.
    [[nodiscard]] bool cell_is_streamable(const CellCoord& cell) const;
 // Largest loading_range_scale among active Runtime actors of the cell.
    [[nodiscard]] f32 cell_range_scale(const CellCoord& cell) const;

    void rebuild_index();

 // Consulted only when a canonical "world\0name\0x\0z" identity is already
 // taken. Returns a deterministic disambiguator for the incoming name (a
 // cooking run would return the asset's package path hash; the editor falls
 // back to the sequential salt below), or kActorIdentityCollisionRefused to
 // restore the strict "duplicate names are an error" contract - which is also
 // what a host gets when it installs no provider at all and the sequential
 // salt has been exhausted.
    using IdentitySaltProvider = std::function<u64(std::string_view name)>;
    void set_identity_salt_provider(IdentitySaltProvider provider) noexcept {
        identity_salt_provider_ = std::move(provider);
    }
 // Sentinel a provider returns to refuse a duplicate name outright.
    static constexpr u64 kActorIdentityCollisionRefused = ~0ull - 1ull;
 // The host-independent fallback disambiguator, used when no provider is
 // installed. Sequential and bounded: after kActorIdentityMaxSalts collisions
 // on one identity the record is refused, so a pathological world cannot grow
 // forever without an authoring decision.
    static constexpr u32 kActorIdentityMaxSalts = 256u;
 // Number of records whose identity had to be disambiguated. A tool can show
 // it so a cook that quietly renamed two assets is visible instead of silent.
    [[nodiscard]] u32 identity_collisions() const noexcept { return identity_collisions_; }

 // Manifest I/O. `path` names the .whaleworld file. Saving is atomic: the
 // document is written to a sibling .tmp and renamed into place.
    [[nodiscard]] bool save(const std::filesystem::path& path, std::string* error = nullptr) const;
    [[nodiscard]] bool load(const std::filesystem::path& path, std::string* error = nullptr);
    [[nodiscard]] static std::string manifest_text(const WorldAsset& asset);

 // Deterministic demo content used by the editor panel, the headless
 // traversal harness, and tests. One static box actor per cell unless
 // actors_per_cell is larger; bounds sit at a seeded spot inside the cell.
 // When `mesh` is non-empty every demo actor references that cooked mesh
 // product (relative to the world's content root) and, optionally, a cooked
 // material product.
    [[nodiscard]] static WorldAsset create_demo(const WorldAssetConfig& config, u32 actors_per_cell = 1,
                                                u64 seed = 0x5eed1234u,
                                                std::string_view mesh = {},
                                                std::string_view material = {});

private:
    WorldAssetConfig config_{};
    CellGrid grid_{};
    DataLayerRegistry layers_;
    std::vector<ActorRecord> actors_;
    std::unordered_map<ActorGuid, u32, ActorGuidHash> by_guid_;
    std::unordered_map<std::string, u32> by_name_;
    std::map<CellCoord, std::vector<u32>> by_cell_;
    std::vector<CellCoord> always_loaded_cells_;
    IdentitySaltProvider identity_salt_provider_{};
    u32 identity_collisions_ = 0u;
};

// ---------------------------------------------------------------------------
// One-file-per-actor (one-file-per-actor) store
// ---------------------------------------------------------------------------

// CellCreate is a streaming source that reads and writes one .whalescene file per
// actor. Reads are performed on Mosaic worker threads, so the source
// takes a mutex; the manifest is owned by the caller (WorldAsset) and is
// updated by write() on the main thread.
class ActorFileCellSource final : public CellSource {
public:
    ActorFileCellSource(std::filesystem::path root, WorldAsset& asset);

    [[nodiscard]] std::filesystem::path actors_directory() const;
    [[nodiscard]] std::filesystem::path actor_path(const ActorGuid& guid) const;
    [[nodiscard]] std::filesystem::path manifest_path() const;

    [[nodiscard]] CellReadResult read(const CellCoord& cell) override;
    bool write(const CellCoord& cell, std::span<const u8> bytes, std::string* error = nullptr) override;
    [[nodiscard]] std::string name() const override { return "ofpa"; }

 // Writes the demo asset's actors as individual files. Existing files are
 // replaced. Returns the number of actor files written.
    [[nodiscard]] static usize write_demo_world(const std::filesystem::path& root, WorldAsset& asset,
                                                std::string* error = nullptr);

private:
    std::filesystem::path root_;
    WorldAsset& asset_;
    mutable std::mutex mutex_;
};

} // namespace whale
