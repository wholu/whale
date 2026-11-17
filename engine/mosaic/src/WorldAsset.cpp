#include "whale/mosaic/WorldAsset.h"

#include "whale/core/AtomicFile.h"
#include "whale/core/Log.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <set>
#include <span>
#include <sstream>
#include <system_error>
#include <utility>

namespace whale {

namespace {

constexpr std::string_view kWorldFormat = "whale-world";
constexpr u32 kWorldFormatVersion = 1;
constexpr std::string_view kActorExtension = "world_actor";

[[nodiscard]] u64 fnv1a64(std::string_view text, u64 seed) {
    u64 hash = seed;
    for (const char character : text) {
        hash ^= static_cast<u8>(character);
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

[[nodiscard]] std::string layer_list(const std::vector<std::string>& layers) {
    std::string text;
    for (usize index = 0; index < layers.size(); ++index) {
        if (index != 0) {
            text.push_back(',');
        }
        text += layers[index];
    }
    return text;
}

[[nodiscard]] std::vector<std::string> split_layers(std::string_view text) {
    std::vector<std::string> layers;
    usize start = 0;
    while (start <= text.size()) {
        const usize comma = text.find(',', start);
        const usize end = comma == std::string_view::npos ? text.size() : comma;
        if (end > start) {
            layers.emplace_back(text.substr(start, end - start));
        }
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    return layers;
}

// The manifest is tab-separated with one record per line, so a free-text field that reaches it
// with a tab, CR or LF splits the record and shifts every field after it on reload. Fields the
// authoring API can reject are refused at insertion; the two that are plain strings on the
// asset (the world name and a data layer's name) are sanitised here instead.
[[nodiscard]] std::string manifest_field(std::string value) {
    for (char& character : value) {
        if (character == '\t' || character == '\r' || character == '\n') {
            character = ' ';
        }
    }
    return value;
}

[[nodiscard]] bool parse_f32(std::string_view text, f32& out) {
    const char* begin = text.data();
    const char* end = begin + text.size();
    const auto result = std::from_chars(begin, end, out);
    return result.ec == std::errc{} && result.ptr == end;
}

[[nodiscard]] bool parse_i32(std::string_view text, i32& out) {
    const char* begin = text.data();
    const char* end = begin + text.size();
    const auto result = std::from_chars(begin, end, out);
    return result.ec == std::errc{} && result.ptr == end;
}

[[nodiscard]] bool parse_u32(std::string_view text, u32& out) {
    const char* begin = text.data();
    const char* end = begin + text.size();
    const auto result = std::from_chars(begin, end, out);
    return result.ec == std::errc{} && result.ptr == end;
}

[[nodiscard]] std::string actor_metadata(const ActorRecord& record) {
    std::string text = "guid=";
    text += record.guid.to_hex();
    text += ";cell=";
    text += std::to_string(record.cell.x);
    text += ",";
    text += std::to_string(record.cell.z);
    text += ";layers=";
    text += layer_list(record.layers);
    if (!record.mesh.empty()) {
        text += ";mesh=";
        text += record.mesh;
    }
    if (!record.material.empty()) {
        text += ";material=";
        text += record.material;
    }
    return text;
}

[[nodiscard]] bool write_atomic(const std::filesystem::path& path, std::string_view text,
                                std::string* error) {
    return whale::core::write_file_atomic(
        path, std::span<const u8>(reinterpret_cast<const u8*>(text.data()), text.size()), error);
}

[[nodiscard]] bool read_text(const std::filesystem::path& path, std::string& out,
                             std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        if (error != nullptr) {
 *error = "could not open " + path.string();
        }
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        if (error != nullptr) {
 *error = "could not size " + path.string();
        }
        return false;
    }
    file.seekg(0, std::ios::beg);
    out.resize(static_cast<usize>(size));
    if (size > 0) {
        file.read(out.data(), size);
        if (!file) {
            if (error != nullptr) {
 *error = "short read from " + path.string();
            }
            return false;
        }
    }
    return true;
}

[[nodiscard]] AABB transform_bounds(Scene& scene, Entity entity) {
    AABB bounds = AABB::from_center_extents(Vec3::zero(), Vec3{0.5f, 0.5f, 0.5f});
    const TransformComponent* transform = scene.registry().try_get<TransformComponent>(entity);
    if (transform != nullptr) {
        bounds = AABB::from_center_extents(transform->local.position, Vec3{0.5f, 0.5f, 0.5f});
    }
    return bounds;
}

[[nodiscard]] bool save_actor_document(Scene& scene, Entity entity, const ActorRecord& record,
                                       std::string& out, std::string* error) {
    SceneSerializationOptions options;
    options.include_entity = [entity](Entity candidate) { return candidate == entity; };
    SceneTextExtension extension;
    extension.name = std::string(kActorExtension);
    extension.version = 1;
    extension.save = [&record](const SceneSerializationContext&, std::string& text) {
        text = actor_metadata(record);
        return true;
    };
    extension.load = [&record](u32 version, std::string_view text, const SceneSerializationContext&,
                               std::string* load_error) {
        if (version != 1) {
            if (load_error != nullptr) {
 *load_error = "unsupported actor metadata version";
            }
            return false;
        }
        const std::string expected = "guid=" + record.guid.to_hex();
        if (text.rfind(expected, 0) != 0) {
            if (load_error != nullptr) {
 *load_error = "actor file GUID does not match its manifest record";
            }
            return false;
        }
        return true;
    };
    options.extensions.push_back(std::move(extension));
    out = save_scene_json(scene, scene.components(), options);
    if (out.empty()) {
        if (error != nullptr) {
 *error = "actor scene serialization produced an empty document";
        }
        return false;
    }
    return true;
}

[[nodiscard]] bool load_actor_document(Scene& scene, std::string_view text, const ActorRecord& record,
                                       std::string* error) {
    SceneSerializationOptions options;
    SceneTextExtension extension;
    extension.name = std::string(kActorExtension);
    extension.version = 1;
    extension.load = [&record](u32 version, std::string_view metadata,
                               const SceneSerializationContext&, std::string* load_error) {
        if (version != 1) {
            if (load_error != nullptr) {
 *load_error = "unsupported actor metadata version";
            }
            return false;
        }
        const std::string expected = "guid=" + record.guid.to_hex();
        if (metadata.rfind(expected, 0) != 0) {
            if (load_error != nullptr) {
 *load_error = "actor file GUID does not match its manifest record";
            }
            return false;
        }
        return true;
    };
    options.extensions.push_back(std::move(extension));
    return load_scene_json_additive(scene, scene.components(), text, options, error);
}

} // namespace

// ---------------------------------------------------------------------------
// ActorGuid
// ---------------------------------------------------------------------------

std::string ActorGuid::to_hex() const {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string text;
    text.resize(32);
    const auto write_word = [&text](u64 word, usize offset) {
        for (usize digit = 0; digit < 16; ++digit) {
            text[offset + 15 - digit] = kDigits[word & 0xfu];
            word >>= 4u;
        }
    };
    write_word(high, 0);
    write_word(low, 16);
    return text;
}

std::optional<ActorGuid> ActorGuid::from_hex(std::string_view text) {
    if (text.size() != 32) {
        return std::nullopt;
    }
    const auto nibble = [](char character) -> i32 {
        if (character >= '0' && character <= '9') {
            return character - '0';
        }
        if (character >= 'a' && character <= 'f') {
            return character - 'a' + 10;
        }
        if (character >= 'A' && character <= 'F') {
            return character - 'A' + 10;
        }
        return -1;
    };
    ActorGuid guid;
    for (usize index = 0; index < 32; ++index) {
        const i32 value = nibble(text[index]);
        if (value < 0) {
            return std::nullopt;
        }
        u64& word = index < 16 ? guid.high : guid.low;
        word = (word << 4u) | static_cast<u64>(value);
    }
    if (!guid.valid()) {
        return std::nullopt;
    }
    return guid;
}

usize ActorGuidHash::operator()(const ActorGuid& guid) const noexcept {
    u64 hash = guid.high ^ (guid.low + 0x9e3779b97f4a7c15ULL + (guid.high << 6u) + (guid.high >> 2u));
    hash ^= hash >> 33u;
    hash *= 0xff51afd7ed558ccdULL;
    hash ^= hash >> 33u;
    return static_cast<usize>(hash);
}

ActorGuid make_actor_guid(std::string_view world_name, std::string_view actor_name,
                          const CellCoord& cell, u64 collision_salt) {
    std::string canonical;
    canonical.reserve(world_name.size() + actor_name.size() + 32);
    canonical += world_name;
    canonical.push_back('\0');
    canonical += actor_name;
    canonical.push_back('\0');
    canonical += std::to_string(cell.x);
    canonical.push_back('\0');
    canonical += std::to_string(cell.z);
    if (collision_salt != 0ull) {
 // The disambiguator is folded into the hashed tuple, so the canonical
 // identity of a NON-colliding record is untouched (the salt is zero
 // there) and every existing world file keeps its name.
        canonical.push_back('\0');
        canonical += std::to_string(collision_salt);
    }

    ActorGuid guid;
    guid.high = fnv1a64(canonical, 0xcbf29ce484222325ULL);
    guid.low = fnv1a64(canonical, 0x84222325cbf29ce4ULL);
    if (!guid.valid()) {
 // The all-zero sentinel must never be a live identity.
        guid.low = 1;
    }
    return guid;
}

// ---------------------------------------------------------------------------
// DataLayerRegistry
// ---------------------------------------------------------------------------

bool DataLayerRegistry::add(DataLayerDefinition definition, std::string* error) {
    if (definition.name.empty()) {
        if (error != nullptr) {
 *error = "data layer name is empty";
        }
        return false;
    }
    if (definition.name.find_first_of("\t\r\n,") != std::string::npos) {
        if (error != nullptr) {
 *error = "data layer name contains a reserved character";
        }
        return false;
    }
    definition.loading_range_scale = std::clamp(definition.loading_range_scale, 0.25f, 4.0f);
    if (const auto found = index_.find(definition.name); found != index_.end()) {
        const bool was_active = active_[found->second];
        const bool was_visible = definitions_[found->second].editor_visible;
        definitions_[found->second] = std::move(definition);
        definitions_[found->second].initially_active = was_active;
        definitions_[found->second].editor_visible = was_visible;
        return true;
    }
    index_.emplace(definition.name, definitions_.size());
    active_.push_back(definition.initially_active);
    definitions_.push_back(std::move(definition));
    return true;
}

bool DataLayerRegistry::contains(std::string_view name) const {
    return index_.find(std::string(name)) != index_.end();
}

const DataLayerDefinition* DataLayerRegistry::find(std::string_view name) const {
    const auto found = index_.find(std::string(name));
    return found == index_.end() ? nullptr : &definitions_[found->second];
}

DataLayerDefinition* DataLayerRegistry::mutable_find(std::string_view name) {
    const auto found = index_.find(std::string(name));
    return found == index_.end() ? nullptr : &definitions_[found->second];
}

bool DataLayerRegistry::runtime_active(std::string_view name) const {
    const auto found = index_.find(std::string(name));
    return found == index_.end() ? true : active_[found->second];
}

bool DataLayerRegistry::set_runtime_active(std::string_view name, bool active) {
    const auto found = index_.find(std::string(name));
    if (found == index_.end()) {
        return false;
    }
    active_[found->second] = active;
    return true;
}

bool DataLayerRegistry::editor_visible(std::string_view name) const {
    const auto found = index_.find(std::string(name));
    return found == index_.end() ? true : definitions_[found->second].editor_visible;
}

bool DataLayerRegistry::set_editor_visible(std::string_view name, bool visible) {
    if (DataLayerDefinition* definition = mutable_find(name); definition != nullptr) {
        definition->editor_visible = visible;
        return true;
    }
    return false;
}

usize DataLayerRegistry::active_count() const {
    return static_cast<usize>(std::count(active_.begin(), active_.end(), true));
}

usize DataLayerRegistry::visible_count() const {
    usize count = 0;
    for (const DataLayerDefinition& definition : definitions_) {
        if (definition.editor_visible) {
            ++count;
        }
    }
    return count;
}

bool DataLayerRegistry::is_active_or_unknown(std::string_view name) const {
    const auto found = index_.find(std::string(name));
    return found == index_.end() ? true : active_[found->second];
}

// ---------------------------------------------------------------------------
// ActorRecord
// ---------------------------------------------------------------------------

bool ActorRecord::in_layer(std::string_view layer) const {
    return std::find(layers.begin(), layers.end(), layer) != layers.end();
}

// ---------------------------------------------------------------------------
// WorldAssetConfig
// ---------------------------------------------------------------------------

CellGridConfig WorldAssetConfig::grid_config() const {
    CellGridConfig grid;
    grid.cell_size = cell_size_m > 0.0f ? cell_size_m : 256.0f;
    grid.cells_x = cells_per_axis();
    grid.cells_z = grid.cells_x;
    grid.origin_x = origin_x;
    grid.origin_z = origin_z;
    grid.min_y = min_y;
    grid.max_y = max_y;
    return grid;
}

i32 WorldAssetConfig::cells_per_axis() const {
    const f32 size = cell_size_m > 0.0f ? cell_size_m : 256.0f;
    const f32 world = world_size_m > 0.0f ? world_size_m : 16384.0f;
    const i32 cells = static_cast<i32>(std::floor(world / size));
    return cells > 0 ? cells : 1;
}

// ---------------------------------------------------------------------------
// WorldAsset
// ---------------------------------------------------------------------------

WorldAsset::WorldAsset() : WorldAsset(WorldAssetConfig{}) {}

WorldAsset::WorldAsset(WorldAssetConfig config) : config_(std::move(config)), grid_(config_.grid_config()) {
 // A world without an authored layer table still streams: the default layer
 // makes every actor active and runtime-streamed.
    if (layers_.definitions().empty()) {
        DataLayerDefinition default_layer;
        default_layer.name = "Default";
        (void)layers_.add(std::move(default_layer));
    }
}

bool WorldAsset::add_actor(ActorRecord record, std::string* error) {
    if (record.name.empty()) {
        if (error != nullptr) {
 *error = "actor name is empty";
        }
        return false;
    }
    if (record.name.find_first_of("\t\r\n") != std::string::npos) {
        if (error != nullptr) {
 *error = "actor name contains a reserved character";
        }
        return false;
    }
 // The content paths share the manifest line with everything else, so they need the same
 // rule: one tab or newline inside a mesh or material path shifts every field after it.
    if (record.mesh.find_first_of("\t\r\n") != std::string::npos ||
        record.material.find_first_of("\t\r\n") != std::string::npos) {
        if (error != nullptr) {
 *error = "actor content path contains a reserved character";
        }
        return false;
    }
    if (!grid_.contains(record.cell)) {
        if (error != nullptr) {
 *error = "actor cell is outside the grid";
        }
        return false;
    }
    if (!record.guid.valid()) {
        record.guid = make_actor_guid(config_.name, record.name, record.cell);
    }
    if (record.layers.empty()) {
        record.layers.push_back("Default");
    }
    if (!record.bounds.is_valid()) {
        const Vec3 center = grid_.cell_center(record.cell);
        record.bounds = AABB::from_center_extents(center, Vec3{0.5f, 0.5f, 0.5f});
    }

 // Resolve the identity BEFORE the replace branch below: a record whose canonical
 // identity is already taken must be a NEW record with a new identity, not a
 // replacement of the occupier. Checking here also means the occupier's
 // canonical GUID is preserved (the replace branch would have overwritten its
 // record), which is the whole point - its identity is its file name.
 //
 // The test is the IDENTITY, not the name: two records may share a name as long
 // as their canonical "world\0name\0x\0z" tuples differ (a different cell), and
 // those records are unaffected - exactly the reference's rule that only the colliding
 // layers take the path into their name hash.
    const ActorGuid canonical_identity =
        make_actor_guid(config_.name, record.name, record.cell);
    const bool identity_taken = by_guid_.find(canonical_identity) != by_guid_.end();
    if (identity_taken) {
        u64 salt = 0ull;
        bool refused = false;
        if (identity_salt_provider_) {
            salt = identity_salt_provider_(record.name);
            refused = salt == kActorIdentityCollisionRefused;
        } else {
 // Host-independent fallback: the first free sequential salt for this
 // name. Bounded, so a pathological world still stops and reports.
            for (u32 attempt = 1u; attempt <= kActorIdentityMaxSalts; ++attempt) {
                const ActorGuid candidate =
                    make_actor_guid(config_.name, record.name, record.cell, attempt);
                if (by_guid_.find(candidate) == by_guid_.end()) {
                    salt = attempt;
                    break;
                }
            }
            refused = salt == 0ull;
        }
        if (refused) {
            if (error != nullptr) {
 *error = "actor name '" + record.name +
                         "' is already used by another actor and no disambiguator was available";
            }
            return false;
        }
        record.guid = make_actor_guid(config_.name, record.name, record.cell, salt);
        record.identity_resolution = ActorRecord::IdentityResolution::Salted;
        ++identity_collisions_;
    }

    if (const auto found = by_guid_.find(record.guid); found != by_guid_.end()) {
        ActorRecord& existing = actors_[found->second];
        if (existing.name != record.name) {
            by_name_.erase(existing.name);
            by_name_[record.name] = found->second;
        }
        const CellCoord old_cell = existing.cell;
        existing = record;
        if (!(old_cell == record.cell)) {
            auto cell_list = by_cell_.find(old_cell);
            if (cell_list != by_cell_.end()) {
                auto& list = cell_list->second;
                list.erase(std::remove(list.begin(), list.end(), found->second), list.end());
                if (list.empty()) {
                    by_cell_.erase(cell_list);
                }
            }
            by_cell_[record.cell].push_back(found->second);
        }
        rebuild_index();
        return true;
    }

    const u32 index = static_cast<u32>(actors_.size());
    by_guid_.emplace(record.guid, index);
    if (!identity_taken) {
 // A canonical record owns its name for find_actor_by_name. A salted one is
 // indexed by GUID only (see rebuild_index for why).
        by_name_.emplace(record.name, index);
    }
    by_cell_[record.cell].push_back(index);
    actors_.push_back(std::move(record));
    rebuild_index();
    return true;
}

bool WorldAsset::remove_actor(const ActorGuid& guid) {
    const auto found = by_guid_.find(guid);
    if (found == by_guid_.end()) {
        return false;
    }
    const u32 index = found->second;
    const ActorRecord& record = actors_[index];
    by_name_.erase(record.name);
    by_guid_.erase(found);
    auto cell_list = by_cell_.find(record.cell);
    if (cell_list != by_cell_.end()) {
        auto& list = cell_list->second;
        list.erase(std::remove(list.begin(), list.end(), index), list.end());
        if (list.empty()) {
            by_cell_.erase(cell_list);
        }
    }
 // Remove by swap-and-pop, then repair every index above the removed slot.
    actors_.erase(actors_.begin() + static_cast<isize>(index));
    for (auto& [key, value] : by_guid_) {
        (void)key;
        if (value > index) {
            --value;
        }
    }
    for (auto& [key, value] : by_name_) {
        (void)key;
        if (value > index) {
            --value;
        }
    }
    for (auto& [key, list] : by_cell_) {
        (void)key;
        for (u32& value : list) {
            if (value > index) {
                --value;
            }
        }
    }
    rebuild_index();
    return true;
}

const ActorRecord* WorldAsset::find_actor(const ActorGuid& guid) const {
    const auto found = by_guid_.find(guid);
    return found == by_guid_.end() ? nullptr : &actors_[found->second];
}

const ActorRecord* WorldAsset::find_actor_by_name(std::string_view name) const {
    const auto found = by_name_.find(std::string(name));
    return found == by_name_.end() ? nullptr : &actors_[found->second];
}

std::span<const u32> WorldAsset::actors_in_cell(const CellCoord& cell) const {
    const auto found = by_cell_.find(cell);
    if (found == by_cell_.end()) {
        return {};
    }
    return found->second;
}

usize WorldAsset::actor_count_in_cell(const CellCoord& cell) const {
    return actors_in_cell(cell).size();
}

bool WorldAsset::cell_is_streamable(const CellCoord& cell) const {
    const std::span<const u32> indices = actors_in_cell(cell);
    if (indices.empty()) {
        return true;
    }
    for (const u32 index : indices) {
        const ActorRecord& record = actors_[index];
        if (record.layers.empty()) {
            return true;
        }
        for (const std::string& layer_name : record.layers) {
            const DataLayerDefinition* definition = layers_.find(layer_name);
            if (definition == nullptr) {
                return true;
            }
            if (definition->policy != DataLayerPolicy::Manual && layers_.runtime_active(layer_name)) {
                return true;
            }
        }
    }
    return false;
}

f32 WorldAsset::cell_range_scale(const CellCoord& cell) const {
    f32 scale = 1.0f;
    for (const u32 index : actors_in_cell(cell)) {
        const ActorRecord& record = actors_[index];
        for (const std::string& layer_name : record.layers) {
            const DataLayerDefinition* definition = layers_.find(layer_name);
            if (definition != nullptr && definition->policy == DataLayerPolicy::Runtime &&
                layers_.runtime_active(layer_name)) {
                scale = std::max(scale, definition->loading_range_scale);
            }
        }
    }
    return scale;
}

void WorldAsset::rebuild_index() {
    by_guid_.clear();
    by_name_.clear();
    by_cell_.clear();
    by_guid_.reserve(actors_.size());
    by_name_.reserve(actors_.size());
    for (u32 index = 0; index < static_cast<u32>(actors_.size()); ++index) {
        by_guid_[actors_[index].guid] = index;
 // by_name_ answers find_actor_by_name, which is the canonical "the record
 // that owns this authored name" lookup: only a canonical record owns it. A
 // salted record is still fully reachable by GUID (by_guid_, find_actor) and
 // by iteration; it just does not shadow the name the occupier owns.
        if (actors_[index].identity_resolution == ActorRecord::IdentityResolution::Canonical) {
            by_name_[actors_[index].name] = index;
        }
        by_cell_[actors_[index].cell].push_back(index);
    }
    always_loaded_cells_.clear();
    for (const auto& [cell, indices] : by_cell_) {
        for (const u32 index : indices) {
            const ActorRecord& record = actors_[index];
            bool always = false;
            for (const std::string& layer_name : record.layers) {
                const DataLayerDefinition* definition = layers_.find(layer_name);
                if (definition != nullptr && definition->policy == DataLayerPolicy::AlwaysLoaded &&
                    layers_.runtime_active(layer_name)) {
                    always = true;
                    break;
                }
            }
            if (always) {
                always_loaded_cells_.push_back(cell);
                break;
            }
        }
    }
}

std::string WorldAsset::manifest_text(const WorldAsset& asset) {
    std::string text;
    text += std::string(kWorldFormat);
    text += " ";
    text += std::to_string(kWorldFormatVersion);
    text += "\n";
    text += "name\t";
    text += manifest_field(asset.config_.name);
    text += "\ncell_size\t";
    text += std::to_string(asset.config_.cell_size_m);
    text += "\ngrid\t";
    text += std::to_string(asset.grid_.cells_x());
    text += "\t";
    text += std::to_string(asset.grid_.cells_z());
    text += "\norigin\t";
    text += std::to_string(asset.config_.origin_x);
    text += "\t";
    text += std::to_string(asset.config_.origin_z);
    text += "\nvertical\t";
    text += std::to_string(asset.config_.min_y);
    text += "\t";
    text += std::to_string(asset.config_.max_y);
    text += "\n";

    for (const DataLayerDefinition& layer : asset.layers_.definitions()) {
        text += "layer\t";
        text += manifest_field(layer.name);
        text += "\t";
        text += std::to_string(static_cast<u32>(layer.policy));
        text += "\t";
        text += layer.initially_active ? "1" : "0";
        text += "\t";
        text += layer.editor_visible ? "1" : "0";
        text += "\t";
        text += std::to_string(layer.loading_range_scale);
        text += "\n";
    }

    for (const ActorRecord& actor : asset.actors_) {
        text += "actor\t";
        text += actor.guid.to_hex();
        text += "\t";
        text += std::to_string(actor.cell.x);
        text += "\t";
        text += std::to_string(actor.cell.z);
        text += "\t";
        text += std::to_string(actor.bounds.min.x);
        text += "\t";
        text += std::to_string(actor.bounds.min.y);
        text += "\t";
        text += std::to_string(actor.bounds.min.z);
        text += "\t";
        text += std::to_string(actor.bounds.max.x);
        text += "\t";
        text += std::to_string(actor.bounds.max.y);
        text += "\t";
        text += std::to_string(actor.bounds.max.z);
        text += "\t";
        text += std::to_string(actor.class_id);
        text += "\t";
        text += layer_list(actor.layers);
        text += "\t";
        text += manifest_field(actor.name);
        text += "\t";
        text += manifest_field(actor.mesh);
        text += "\t";
        text += manifest_field(actor.material);
        text += "\n";
    }
    return text;
}

bool WorldAsset::save(const std::filesystem::path& path, std::string* error) const {
    return write_atomic(path, manifest_text(*this), error);
}

bool WorldAsset::load(const std::filesystem::path& path, std::string* error) {
    std::string text;
    if (!read_text(path, text, error)) {
        return false;
    }
    std::istringstream stream(text);
    std::string line;
    if (!std::getline(stream, line)) {
        if (error != nullptr) {
 *error = "world manifest is empty";
        }
        return false;
    }
    {
        std::istringstream header(line);
        std::string format;
        u32 version = 0;
        header >> format >> version;
        if (format != kWorldFormat || version != kWorldFormatVersion) {
            if (error != nullptr) {
 *error = "unsupported world manifest header '" + line + "'";
            }
            return false;
        }
    }

    WorldAssetConfig config;
    CellGridConfig grid_config;
    bool have_grid = false;
    std::vector<DataLayerDefinition> layer_definitions;
    std::vector<ActorRecord> records;

    const auto split = [](const std::string& value) {
        std::vector<std::string> fields;
        usize start = 0;
        while (start <= value.size()) {
            const usize tab = value.find('\t', start);
            const usize end = tab == std::string::npos ? value.size() : tab;
            fields.emplace_back(value.substr(start, end - start));
            if (tab == std::string::npos) {
                break;
            }
            start = tab + 1;
        }
        return fields;
    };

    while (std::getline(stream, line)) {
        if (line.empty()) {
            continue;
        }
        const std::vector<std::string> fields = split(line);
        if (fields[0] == "name" && fields.size() >= 2) {
            config.name = fields[1];
        } else if (fields[0] == "cell_size" && fields.size() >= 2) {
            if (!parse_f32(fields[1], config.cell_size_m)) {
                if (error != nullptr) {
 *error = "invalid cell size";
                }
                return false;
            }
        } else if (fields[0] == "grid" && fields.size() >= 3) {
            if (!parse_i32(fields[1], grid_config.cells_x) || !parse_i32(fields[2], grid_config.cells_z)) {
                if (error != nullptr) {
 *error = "invalid grid dimensions";
                }
                return false;
            }
            have_grid = true;
        } else if (fields[0] == "origin" && fields.size() >= 3) {
            if (!parse_f32(fields[1], config.origin_x) || !parse_f32(fields[2], config.origin_z)) {
                if (error != nullptr) {
 *error = "invalid world origin";
                }
                return false;
            }
        } else if (fields[0] == "vertical" && fields.size() >= 3) {
            if (!parse_f32(fields[1], config.min_y) || !parse_f32(fields[2], config.max_y)) {
                if (error != nullptr) {
 *error = "invalid vertical slab";
                }
                return false;
            }
        } else if (fields[0] == "layer" && fields.size() >= 6) {
            DataLayerDefinition definition;
            definition.name = fields[1];
            u32 policy = 0;
            if (!parse_u32(fields[2], policy) || policy > 2) {
                if (error != nullptr) {
 *error = "invalid data layer policy";
                }
                return false;
            }
            definition.policy = static_cast<DataLayerPolicy>(policy);
            definition.initially_active = fields[3] == "1";
            definition.editor_visible = fields[4] == "1";
            if (!parse_f32(fields[5], definition.loading_range_scale)) {
                if (error != nullptr) {
 *error = "invalid data layer range scale";
                }
                return false;
            }
            layer_definitions.push_back(std::move(definition));
        } else if (fields[0] == "actor" && fields.size() >= 13) {
            ActorRecord record;
            const auto guid = ActorGuid::from_hex(fields[1]);
            if (!guid.has_value()) {
                if (error != nullptr) {
 *error = "invalid actor GUID";
                }
                return false;
            }
            record.guid = *guid;
            if (!parse_i32(fields[2], record.cell.x) || !parse_i32(fields[3], record.cell.z) ||
                !parse_f32(fields[4], record.bounds.min.x) ||
                !parse_f32(fields[5], record.bounds.min.y) ||
                !parse_f32(fields[6], record.bounds.min.z) ||
                !parse_f32(fields[7], record.bounds.max.x) ||
                !parse_f32(fields[8], record.bounds.max.y) ||
                !parse_f32(fields[9], record.bounds.max.z) ||
                !parse_u32(fields[10], record.class_id)) {
                if (error != nullptr) {
 *error = "invalid actor record";
                }
                return false;
            }
            record.layers = split_layers(fields[11]);
            record.name = fields[12];
 // v1 manifests stop at the name; the cooked content references are
 // optional trailing fields so older worlds keep loading.
            if (fields.size() >= 14) {
                record.mesh = fields[13];
            }
            if (fields.size() >= 15) {
                record.material = fields[14];
            }
            records.push_back(std::move(record));
        } else {
            if (error != nullptr) {
 *error = "unknown world manifest line '" + line + "'";
            }
            return false;
        }
    }

 // The manifest is an untrusted input. Reject records that would make the
 // actor indexes disagree (a duplicate GUID or name silently keeps only one
 // owner) or that place an actor outside the authored grid.
    constexpr i32 kMaxWorldCellsPerAxis = 4096; // CellGrid clamps to this many cells.
    if (!have_grid || grid_config.cells_x < 1 || grid_config.cells_x > kMaxWorldCellsPerAxis ||
        grid_config.cells_z < 1 || grid_config.cells_z > kMaxWorldCellsPerAxis) {
        if (error != nullptr) {
 *error = "world manifest grid is missing or out of range";
        }
        return false;
    }
    if (!std::isfinite(config.cell_size_m) || config.cell_size_m <= 0.0f ||
        !std::isfinite(config.origin_x) || !std::isfinite(config.origin_z) ||
        !std::isfinite(config.min_y) || !std::isfinite(config.max_y)) {
        if (error != nullptr) {
 *error = "world manifest transform fields are invalid";
        }
        return false;
    }

 // The manifest stores cell size, origin, and the vertical slab on their own
 // lines. The parsed grid must carry them; otherwise a loaded world falls
 // back to CellGridConfig defaults and every cell coordinate is wrong.
    grid_config.cell_size = config.cell_size_m;
    grid_config.origin_x = config.origin_x;
    grid_config.origin_z = config.origin_z;
    grid_config.min_y = config.min_y;
    grid_config.max_y = config.max_y;

    CellGrid layout(grid_config);
    std::set<std::string> layer_names;
    for (const DataLayerDefinition& definition : layer_definitions) {
        if (definition.name.empty() ||
            !layer_names.insert(definition.name).second) {
            if (error != nullptr) {
 *error = "world manifest has an empty or duplicate data layer";
            }
            return false;
        }
    }
    std::set<ActorGuid> actor_guids;
    std::set<std::string> actor_names;
    for (const ActorRecord& record : records) {
        if (record.name.empty() || record.name.find_first_of("\t\r\n") != std::string::npos) {
            if (error != nullptr) {
 *error = "world manifest actor name is invalid";
            }
            return false;
        }
        if (!actor_guids.insert(record.guid).second) {
            if (error != nullptr) {
 *error = "world manifest has a duplicate actor GUID";
            }
            return false;
        }
        if (!actor_names.insert(record.name).second) {
            if (error != nullptr) {
 *error = "world manifest has a duplicate actor name '" + record.name + "'";
            }
            return false;
        }
        if (!layout.contains(record.cell)) {
            if (error != nullptr) {
 *error = "world manifest actor '" + record.name + "' is outside the grid";
            }
            return false;
        }
        if (!record.bounds.is_valid()) {
            if (error != nullptr) {
 *error = "world manifest actor '" + record.name + "' has invalid bounds";
            }
            return false;
        }
        if (record.layers.empty()) {
            if (error != nullptr) {
 *error = "world manifest actor '" + record.name + "' has no data layer";
            }
            return false;
        }
    }

 // Keep the manifest's explicit grid even when cell size * count leaves a
 // fractional remainder (the authored world may be rounded down).
    config.world_size_m = static_cast<f32>(grid_config.cells_x) * config.cell_size_m;

    config_ = std::move(config);
    grid_ = std::move(layout);
    layers_ = DataLayerRegistry{};
    if (layer_definitions.empty()) {
        DataLayerDefinition default_layer;
        default_layer.name = "Default";
        (void)layers_.add(std::move(default_layer));
    } else {
        for (DataLayerDefinition& definition : layer_definitions) {
            if (const DataLayerDefinition* previous = layers_.find(definition.name); previous != nullptr) {
                (void)layers_.set_runtime_active(definition.name, definition.initially_active);
                (void)layers_.set_editor_visible(definition.name, definition.editor_visible);
            } else {
                (void)layers_.add(std::move(definition));
            }
        }
    }
    actors_ = std::move(records);
    rebuild_index();
    return true;
}

WorldAsset WorldAsset::create_demo(const WorldAssetConfig& config, u32 actors_per_cell, u64 seed,
                                   std::string_view mesh, std::string_view material) {
    WorldAsset asset(config);

    DataLayerDefinition gameplay;
    gameplay.name = "Gameplay";
    gameplay.policy = DataLayerPolicy::Runtime;
    (void)asset.layers_.add(std::move(gameplay));
    DataLayerDefinition audio;
    audio.name = "Audio";
    audio.policy = DataLayerPolicy::Runtime;
    audio.editor_visible = true;
 // Audio beds stay resident across the world; the layer toggle still hides
 // their emitters.
    audio.policy = DataLayerPolicy::AlwaysLoaded;
    (void)asset.layers_.add(std::move(audio));
    DataLayerDefinition manual;
    manual.name = "Manual";
    manual.policy = DataLayerPolicy::Manual;
    (void)asset.layers_.add(std::move(manual));

    const u32 per_cell = std::max(actors_per_cell, 1u);
    for (i32 x = 0; x < asset.grid_.cells_x(); ++x) {
        for (i32 z = 0; z < asset.grid_.cells_z(); ++z) {
            const CellCoord cell{x, z};
            const Vec3 center = asset.grid_.cell_center(cell);
            for (u32 slot = 0; slot < per_cell; ++slot) {
                u64 state = seed + static_cast<u64>(x) * 0x9e3779b97f4a7c15ULL +
                            static_cast<u64>(z) * 0xc2b2ae3d27d4eb4fULL +
                            static_cast<u64>(slot) * 0x165667b19e3779f9ULL;
                state ^= state >> 30u;
                state *= 0xbf58476d1ce4e5b9ULL;
                state ^= state >> 27u;
                state *= 0x94d049bb133111ebULL;
                state ^= state >> 31u;
                const f32 offset_x = static_cast<f32>(state & 0xffffu) / 65535.0f * 0.8f * config.cell_size_m;
                const f32 offset_z =
                    static_cast<f32>((state >> 16u) & 0xffffu) / 65535.0f * 0.8f * config.cell_size_m;
                const Vec3 position{center.x - 0.4f * config.cell_size_m + offset_x, 0.0f,
                                    center.z - 0.4f * config.cell_size_m + offset_z};

                ActorRecord record;
                record.name = config.name + "_" + std::to_string(x) + "_" + std::to_string(z);
                if (per_cell > 1) {
                    record.name += "_" + std::to_string(slot);
                }
                record.cell = cell;
                record.bounds = AABB::from_center_extents(position, Vec3{0.5f, 0.5f, 0.5f});
                record.mesh = std::string(mesh);
                record.material = std::string(material);
                record.layers = {"Default"};
                if ((x + z) % 17 == 0) {
                    record.layers = {"Gameplay"};
                } else if ((x * 31 + z * 17) % 101 == 0) {
                    record.layers = {"Audio"};
                }
                record.guid = make_actor_guid(config.name, record.name, cell);
                (void)asset.add_actor(std::move(record));
            }
        }
    }
    asset.rebuild_index();
    return asset;
}

// ---------------------------------------------------------------------------
// ActorFileCellSource
// ---------------------------------------------------------------------------

ActorFileCellSource::ActorFileCellSource(std::filesystem::path root, WorldAsset& asset)
    : root_(std::move(root)), asset_(asset) {}

std::filesystem::path ActorFileCellSource::actors_directory() const {
    return root_ / "actors";
}

std::filesystem::path ActorFileCellSource::actor_path(const ActorGuid& guid) const {
    return actors_directory() / (guid.to_hex() + ".whalescene");
}

std::filesystem::path ActorFileCellSource::manifest_path() const {
    return root_ / "world.whaleworld";
}

CellReadResult ActorFileCellSource::read(const CellCoord& cell) {
    std::lock_guard lock(mutex_);
    CellReadResult result;
    const std::span<const u32> indices = asset_.actors_in_cell(cell);
    if (indices.empty()) {
        result.status = CellReadStatus::Missing;
        return result;
    }

    Scene combined;
    for (const u32 index : indices) {
        const ActorRecord& record = asset_.actors()[index];
        const std::filesystem::path path = actor_path(record.guid);
        std::string text;
        std::string read_error;
        if (!read_text(path, text, &read_error)) {
 // A manifest entry without a payload is an authoring error, not an
 // empty actor: fail the cell so the editor can report it.
            result.status = CellReadStatus::Error;
            result.error = read_error;
            return result;
        }
        std::string load_error;
        if (!load_actor_document(combined, text, record, &load_error)) {
            result.status = CellReadStatus::Error;
            result.error = "actor '" + record.name + "' rejected: " + load_error;
            return result;
        }
    }
 // Producers write one .whalescene document per cell to the Mosaic
 // commit path; combining here keeps the streaming core format-agnostic.
    const std::string json = save_scene_json(combined, combined.components());
    result.bytes.assign(json.begin(), json.end());
    result.status = CellReadStatus::Ok;
    return result;
}

bool ActorFileCellSource::write(const CellCoord& cell, std::span<const u8> bytes, std::string* error) {
    std::lock_guard lock(mutex_);
    Scene document;
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (!load_scene_json_additive(document, document.components(), text, {}, error)) {
        return false;
    }

 // Snapshot the previous membership; records removed by this write have
 // their payloads deleted so the directory always matches the manifest.
    std::vector<ActorRecord> previous;
    for (const u32 index : asset_.actors_in_cell(cell)) {
        previous.push_back(asset_.actors()[index]);
    }

    std::vector<ActorRecord> current;
    for (Entity entity : document.registry().entities()) {
        const NameComponent* name = document.registry().try_get<NameComponent>(entity);
        if (name == nullptr || name->name.empty()) {
            if (error != nullptr) {
 *error = "one-file-per-actor write rejected an unnamed actor";
            }
            return false;
        }
        const ActorRecord* existing = nullptr;
        for (const ActorRecord& record : previous) {
            if (record.name == name->name) {
                existing = &record;
                break;
            }
        }
        ActorRecord record;
        if (existing != nullptr) {
            record = *existing;
        } else {
            record.name = name->name;
            record.cell = cell;
            record.guid = make_actor_guid(asset_.config().name, record.name, cell);
            record.layers = {"Default"};
        }
        record.cell = cell;
        record.bounds = transform_bounds(document, entity);
        current.push_back(std::move(record));
    }

    for (const ActorRecord& record : current) {
        std::string actor_text;
        Entity source = kInvalidEntity;
        for (Entity entity : document.registry().entities()) {
            const NameComponent* name = document.registry().try_get<NameComponent>(entity);
            if (name != nullptr && name->name == record.name) {
                source = entity;
                break;
            }
        }
        if (source == kInvalidEntity) {
            if (error != nullptr) {
 *error = "one-file-per-actor write lost actor '" + record.name + "'";
            }
            return false;
        }
        if (!save_actor_document(document, source, record, actor_text, error)) {
            return false;
        }
        if (!write_atomic(actor_path(record.guid), actor_text, error)) {
            return false;
        }
    }

    for (const ActorRecord& old : previous) {
        bool still_present = false;
        for (const ActorRecord& record : current) {
            if (record.guid == old.guid) {
                still_present = true;
                break;
            }
        }
        if (!still_present) {
            std::error_code ignored;
            std::filesystem::remove(actor_path(old.guid), ignored);
            (void)asset_.remove_actor(old.guid);
        }
    }

    for (ActorRecord& record : current) {
        if (asset_.find_actor(record.guid) == nullptr) {
            (void)asset_.add_actor(std::move(record));
        }
    }
    std::string save_error;
    if (!asset_.save(manifest_path(), &save_error)) {
        if (error != nullptr) {
 *error = save_error;
        }
        return false;
    }
    return true;
}

usize ActorFileCellSource::write_demo_world(const std::filesystem::path& root, WorldAsset& asset,
                                       std::string* error) {
    std::error_code directory_error;
    std::filesystem::create_directories(root / "actors", directory_error);
    if (directory_error) {
        if (error != nullptr) {
 *error = "could not create " + (root / "actors").string() + ": " +
                     directory_error.message();
        }
        return 0;
    }
    usize written = 0;
    for (const ActorRecord& record : asset.actors()) {
        Scene document;
        const Entity entity = document.create_with_transform();
        document.registry().emplace<NameComponent>(entity, NameComponent{record.name});
        document.transforms().set_local(entity, record.bounds.center(), Quat::identity(), Vec3::one());
        std::string text;
        if (!save_actor_document(document, entity, record, text, error)) {
            return written;
        }
        const std::filesystem::path path = root / "actors" / (record.guid.to_hex() + ".whalescene");
        if (!write_atomic(path, text, error)) {
            return written;
        }
        ++written;
    }
    if (!asset.save(root / "world.whaleworld", error)) {
        return written;
    }
    return written;
}

} // namespace whale
