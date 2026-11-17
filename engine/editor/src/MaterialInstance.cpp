#include "whale/editor/MaterialInstance.h"

#include "whale/asset/Hash.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace whale::editor {
namespace {

std::string escape_string(std::string_view text) {
    std::string escaped;
    for (const char character : text) {
        switch (character) {
        case '\\':
            escaped += "\\\\";
            break;
        case '"':
            escaped += "\\\"";
            break;
        case '\n':
            escaped += "\\n";
            break;
        default:
            escaped += character;
            break;
        }
    }
    return escaped;
}

bool unescape_string(std::string_view text, std::string& out) {
    out.clear();
    for (usize index = 0; index < text.size(); ++index) {
        if (text[index] != '\\') {
            out += text[index];
            continue;
        }
        if (index + 1 >= text.size()) {
            return false;
        }
        const char escaped = text[++index];
        if (escaped == '\\') {
            out += '\\';
        } else if (escaped == '"') {
            out += '"';
        } else if (escaped == 'n') {
            out += '\n';
        } else {
            return false;
        }
    }
    return true;
}

struct Token {
    std::string text;
    bool quoted = false;
};

bool tokenize(std::string_view line, std::vector<Token>& tokens, std::string* error) {
    tokens.clear();
    usize index = 0;
    while (index < line.size()) {
        while (index < line.size() && (line[index] == ' ' || line[index] == '\t')) {
            ++index;
        }
        if (index >= line.size() || line[index] == '#') {
            break;
        }
        Token token;
        if (line[index] == '"') {
            token.quoted = true;
            ++index;
            std::string raw;
            bool closed = false;
            while (index < line.size()) {
                if (line[index] == '\\' && index + 1 < line.size()) {
                    raw += line[index];
                    raw += line[index + 1];
                    index += 2;
                    continue;
                }
                if (line[index] == '"') {
                    closed = true;
                    ++index;
                    break;
                }
                raw += line[index++];
            }
            if (!closed || !unescape_string(raw, token.text)) {
                if (error != nullptr) {
                    *error = "invalid quoted string";
                }
                return false;
            }
        } else {
            const usize start = index;
            while (index < line.size() && line[index] != ' ' && line[index] != '\t' &&
                   line[index] != '#') {
                ++index;
            }
            token.text.assign(line.substr(start, index - start));
        }
        tokens.push_back(std::move(token));
    }
    return true;
}

bool parse_u64(std::string_view text, u64& value) {
    if (text.empty()) {
        return false;
    }
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

bool parse_u32(std::string_view text, u32& value) {
    u64 wide = 0;
    if (!parse_u64(text, wide) || wide > 0xFFFFFFFFull) {
        return false;
    }
    value = static_cast<u32>(wide);
    return true;
}

bool parse_f32(std::string_view text, f32& value) {
    std::string copy(text);
    char* end = nullptr;
    const f32 parsed = std::strtof(copy.c_str(), &end);
    if (end == copy.c_str() || end != copy.c_str() + copy.size()) {
        return false;
    }
    value = parsed;
    return true;
}

bool parse_vec4(const std::vector<Token>& tokens, usize start, Vec4& value) {
    return tokens.size() >= start + 4 && parse_f32(tokens[start].text, value.x) &&
           parse_f32(tokens[start + 1].text, value.y) &&
           parse_f32(tokens[start + 2].text, value.z) &&
           parse_f32(tokens[start + 3].text, value.w);
}

std::string float_text(f32 value) {
    char buffer[48];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    if (result.ec != std::errc{}) {
        return "0";
    }
    return std::string(buffer, result.ptr);
}

asset::AssetId make_id(std::string_view kind, std::string_view name, u32 serial) {
    return asset::make_asset_id(std::string(kind) + ":" + std::string(name) + ":" +
                                std::to_string(serial));
}

bool collection_reference(std::string_view parameter, std::string& collection) {
    const usize separator = parameter.find('/');
    if (separator == std::string_view::npos || separator == 0) {
        return false;
    }
    collection.assign(parameter.substr(0, separator));
    return true;
}

} // namespace

namespace {

// Chain-recompute probe. Both are inert unless a test opts in; final scope itself is
// per-instance and needs no process-wide switch.
std::atomic<bool> g_chain_probe{false};
std::atomic<u64> g_chain_recomputes{0};

} // namespace

void set_material_chain_probe(bool enabled) {
    g_chain_probe.store(enabled, std::memory_order_relaxed);
}

void reset_material_chain_recompute_count() {
    g_chain_recomputes.store(0, std::memory_order_relaxed);
}

u64 material_chain_recompute_count() {
    return g_chain_recomputes.load(std::memory_order_relaxed);
}

bool MaterialInstance::set_scalar(std::string name, f32 value) {
    if (name.empty()) {
        return false;
    }
    for (MaterialScalarOverride& entry : scalars_) {
        if (entry.name == name) {
            entry.value = value;
            entry.enabled = true;
            return true;
        }
    }
    scalars_.push_back(MaterialScalarOverride{std::move(name), true, value});
    return true;
}

bool MaterialInstance::set_vector(std::string name, Vec4 value) {
    if (name.empty()) {
        return false;
    }
    for (MaterialVectorOverride& entry : vectors_) {
        if (entry.name == name) {
            entry.value = value;
            entry.enabled = true;
            return true;
        }
    }
    vectors_.push_back(MaterialVectorOverride{std::move(name), true, value});
    return true;
}

bool MaterialInstance::set_texture(std::string name, std::string texture) {
    if (name.empty()) {
        return false;
    }
    for (MaterialTextureOverride& entry : textures_) {
        if (entry.name == name) {
            entry.texture = std::move(texture);
            entry.enabled = true;
            return true;
        }
    }
    textures_.push_back(MaterialTextureOverride{std::move(name), true, std::move(texture)});
    return true;
}

bool MaterialInstance::set_switch(std::string name, bool value) {
    if (name.empty()) {
        return false;
    }
    for (MaterialSwitchOverride& entry : switches_) {
        if (entry.name == name) {
            entry.value = value;
            entry.enabled = true;
            return true;
        }
    }
    switches_.push_back(MaterialSwitchOverride{std::move(name), true, value});
    return true;
}

bool MaterialInstance::set_enabled(std::string_view name, bool enabled) {
    for (MaterialScalarOverride& entry : scalars_) {
        if (entry.name == name) {
            entry.enabled = enabled;
            return true;
        }
    }
    for (MaterialVectorOverride& entry : vectors_) {
        if (entry.name == name) {
            entry.enabled = enabled;
            return true;
        }
    }
    for (MaterialTextureOverride& entry : textures_) {
        if (entry.name == name) {
            entry.enabled = enabled;
            return true;
        }
    }
    for (MaterialSwitchOverride& entry : switches_) {
        if (entry.name == name) {
            entry.enabled = enabled;
            return true;
        }
    }
    return false;
}

bool MaterialInstance::clear(std::string_view name) {
    const auto matches = [name](const auto& entry) { return entry.name == name; };
    const auto before = scalars_.size() + vectors_.size() + textures_.size() + switches_.size();
    scalars_.erase(std::remove_if(scalars_.begin(), scalars_.end(), matches), scalars_.end());
    vectors_.erase(std::remove_if(vectors_.begin(), vectors_.end(), matches), vectors_.end());
    textures_.erase(std::remove_if(textures_.begin(), textures_.end(), matches), textures_.end());
    switches_.erase(std::remove_if(switches_.begin(), switches_.end(), matches), switches_.end());
    const auto after = scalars_.size() + vectors_.size() + textures_.size() + switches_.size();
    return after != before;
}

const MaterialScalarOverride* MaterialInstance::find_scalar(std::string_view name) const {
    for (const MaterialScalarOverride& entry : scalars_) {
        if (entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

const MaterialVectorOverride* MaterialInstance::find_vector(std::string_view name) const {
    for (const MaterialVectorOverride& entry : vectors_) {
        if (entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

const MaterialTextureOverride* MaterialInstance::find_texture(std::string_view name) const {
    for (const MaterialTextureOverride& entry : textures_) {
        if (entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

const MaterialSwitchOverride* MaterialInstance::find_switch(std::string_view name) const {
    for (const MaterialSwitchOverride& entry : switches_) {
        if (entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

std::string MaterialInstance::serialize() const {
    std::ostringstream out;
    out << kMagic << ' ' << kFormatVersion << '\n';
    out << "name \"" << escape_string(name) << "\"\n";
    out << "parent " << parent.hi << ' ' << parent.lo << '\n';
    // Additive v1 token: absent means false, so a default instance stays byte-identical.
    if (is_final) {
        out << "final\n";
    }

    std::vector<const MaterialScalarOverride*> sorted_scalars;
    for (const MaterialScalarOverride& entry : scalars_) {
        sorted_scalars.push_back(&entry);
    }
    std::sort(sorted_scalars.begin(), sorted_scalars.end(),
              [](const auto* left, const auto* right) { return left->name < right->name; });
    for (const MaterialScalarOverride* entry : sorted_scalars) {
        out << "scalar \"" << escape_string(entry->name) << "\" " << (entry->enabled ? 1 : 0)
            << ' ' << float_text(entry->value) << '\n';
    }
    std::vector<const MaterialVectorOverride*> sorted_vectors;
    for (const MaterialVectorOverride& entry : vectors_) {
        sorted_vectors.push_back(&entry);
    }
    std::sort(sorted_vectors.begin(), sorted_vectors.end(),
              [](const auto* left, const auto* right) { return left->name < right->name; });
    for (const MaterialVectorOverride* entry : sorted_vectors) {
        out << "vector \"" << escape_string(entry->name) << "\" " << (entry->enabled ? 1 : 0)
            << ' ' << float_text(entry->value.x) << ' ' << float_text(entry->value.y) << ' '
            << float_text(entry->value.z) << ' ' << float_text(entry->value.w) << '\n';
    }
    std::vector<const MaterialTextureOverride*> sorted_textures;
    for (const MaterialTextureOverride& entry : textures_) {
        sorted_textures.push_back(&entry);
    }
    std::sort(sorted_textures.begin(), sorted_textures.end(),
              [](const auto* left, const auto* right) { return left->name < right->name; });
    for (const MaterialTextureOverride* entry : sorted_textures) {
        out << "texture \"" << escape_string(entry->name) << "\" " << (entry->enabled ? 1 : 0)
            << " \"" << escape_string(entry->texture) << "\"\n";
    }
    std::vector<const MaterialSwitchOverride*> sorted_switches;
    for (const MaterialSwitchOverride& entry : switches_) {
        sorted_switches.push_back(&entry);
    }
    std::sort(sorted_switches.begin(), sorted_switches.end(),
              [](const auto* left, const auto* right) { return left->name < right->name; });
    for (const MaterialSwitchOverride* entry : sorted_switches) {
        out << "switch \"" << escape_string(entry->name) << "\" " << (entry->enabled ? 1 : 0)
            << ' ' << (entry->value ? 1 : 0) << '\n';
    }
    return out.str();
}

bool MaterialInstance::parse(std::string_view text, MaterialInstance& instance,
                             std::string* error) {
    instance = MaterialInstance{};
    std::istringstream stream{std::string(text)};
    std::string line;
    usize line_number = 0;
    bool saw_header = false;

    const auto fail = [&](const std::string& message) {
        if (error != nullptr) {
            *error = "line " + std::to_string(line_number) + ": " + message;
        }
        return false;
    };

    while (std::getline(stream, line)) {
        ++line_number;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::vector<Token> tokens;
        std::string token_error;
        if (!tokenize(line, tokens, &token_error)) {
            return fail(token_error);
        }
        if (tokens.empty()) {
            continue;
        }
        const std::string& keyword = tokens[0].text;
        if (!saw_header) {
            u32 version = 0;
            if (keyword != kMagic || tokens.size() != 2 || !parse_u32(tokens[1].text, version)) {
                return fail("expected 'matinst <version>' header");
            }
            if (version != kFormatVersion) {
                return fail("unsupported material instance version");
            }
            saw_header = true;
            continue;
        }
        if (keyword == "name") {
            if (tokens.size() != 2 || !tokens[1].quoted) {
                return fail("name expects a quoted string");
            }
            instance.name = tokens[1].text;
        } else if (keyword == "parent") {
            if (tokens.size() != 3 || !parse_u64(tokens[1].text, instance.parent.hi) ||
                !parse_u64(tokens[2].text, instance.parent.lo)) {
                return fail("parent expects two 64-bit words");
            }
        } else if (keyword == "final") {
            if (tokens.size() != 1) {
                return fail("final expects no arguments");
            }
            instance.is_final = true;
        } else if (keyword == "scalar") {
            u32 enabled = 0;
            MaterialScalarOverride entry;
            if (tokens.size() != 4 || !tokens[1].quoted || !parse_u32(tokens[2].text, enabled) ||
                !parse_f32(tokens[3].text, entry.value) || enabled > 1) {
                return fail("scalar expects \"name\" 0|1 value");
            }
            entry.name = tokens[1].text;
            entry.enabled = enabled != 0;
            (void)instance.set_scalar(entry.name, entry.value);
            (void)instance.set_enabled(entry.name, entry.enabled);
        } else if (keyword == "vector") {
            u32 enabled = 0;
            MaterialVectorOverride entry;
            if (tokens.size() != 7 || !tokens[1].quoted || !parse_u32(tokens[2].text, enabled) ||
                !parse_vec4(tokens, 3, entry.value) || enabled > 1) {
                return fail("vector expects \"name\" 0|1 r g b a");
            }
            entry.name = tokens[1].text;
            entry.enabled = enabled != 0;
            (void)instance.set_vector(entry.name, entry.value);
            (void)instance.set_enabled(entry.name, entry.enabled);
        } else if (keyword == "texture") {
            u32 enabled = 0;
            if (tokens.size() != 4 || !tokens[1].quoted || !parse_u32(tokens[2].text, enabled) ||
                !tokens[3].quoted || enabled > 1) {
                return fail("texture expects \"name\" 0|1 \"path\"");
            }
            (void)instance.set_texture(tokens[1].text, tokens[3].text);
            (void)instance.set_enabled(tokens[1].text, enabled != 0);
        } else if (keyword == "switch") {
            u32 enabled = 0;
            u32 value = 0;
            if (tokens.size() != 4 || !tokens[1].quoted || !parse_u32(tokens[2].text, enabled) ||
                !parse_u32(tokens[3].text, value) || enabled > 1 || value > 1) {
                return fail("switch expects \"name\" 0|1 0|1");
            }
            (void)instance.set_switch(tokens[1].text, value != 0);
            (void)instance.set_enabled(tokens[1].text, enabled != 0);
        } else {
            return fail("unexpected keyword '" + keyword + "'");
        }
    }
    if (!saw_header) {
        return fail("empty material instance document");
    }
    return true;
}

bool MaterialInstance::save(const std::filesystem::path& path, std::string* error) const {
    std::error_code code;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), code);
        if (code) {
            if (error != nullptr) {
                *error = "cannot create directory '" + path.parent_path().string() + "'";
            }
            return false;
        }
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open '" + path.string() + "' for writing";
        }
        return false;
    }
    const std::string text = serialize();
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    return file.good();
}

bool MaterialInstance::load(const std::filesystem::path& path, std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open '" + path.string() + "'";
        }
        return false;
    }
    std::ostringstream contents;
    contents << file.rdbuf();
    return parse(contents.str(), *this, error);
}

asset::AssetId MaterialLibrary::add_base(std::string name, MaterialGraph graph) {
    asset::AssetId id = graph.id;
    if (id == asset::AssetId{}) {
        id = make_id("base", name, static_cast<u32>(bases_.size() + 1));
        graph.id = id;
    }
    if (find_base(id) != nullptr) {
        return {};
    }
    BaseMaterial material;
    material.id = id;
    material.name = std::move(name);
    material.graph = std::move(graph);
    bases_.push_back(std::move(material));
    return id;
}

bool MaterialLibrary::remove_base(asset::AssetId id) {
    const auto found = std::remove_if(bases_.begin(), bases_.end(),
                                      [id](const BaseMaterial& base) { return base.id == id; });
    if (found == bases_.end()) {
        return false;
    }
    bases_.erase(found, bases_.end());
    instances_.erase(std::remove_if(instances_.begin(), instances_.end(),
                                    [id](const InstanceEntry& entry) {
                                        return entry.instance.parent == id;
                                    }),
                     instances_.end());
    return true;
}

const MaterialLibrary::BaseMaterial* MaterialLibrary::find_base(asset::AssetId id) const {
    for (const BaseMaterial& base : bases_) {
        if (base.id == id) {
            return &base;
        }
    }
    return nullptr;
}

MaterialLibrary::BaseMaterial* MaterialLibrary::find_base(asset::AssetId id) {
    for (BaseMaterial& base : bases_) {
        if (base.id == id) {
            return &base;
        }
    }
    return nullptr;
}

const MaterialLibrary::InstanceEntry* MaterialLibrary::find_instance(asset::AssetId id) const {
    for (const InstanceEntry& entry : instances_) {
        if (entry.id == id) {
            return &entry;
        }
    }
    return nullptr;
}

MaterialLibrary::InstanceEntry* MaterialLibrary::find_instance(asset::AssetId id) {
    for (InstanceEntry& entry : instances_) {
        if (entry.id == id) {
            return &entry;
        }
    }
    return nullptr;
}

const MaterialGraph* MaterialLibrary::find_graph(asset::AssetId material) const {
    asset::AssetId current = material;
    u32 depth = 0;
    while (depth <= MaterialInstance::kMaxChainDepth) {
        if (const BaseMaterial* base = find_base(current); base != nullptr) {
            return &base->graph;
        }
        const InstanceEntry* instance = find_instance(current);
        if (instance == nullptr) {
            return nullptr;
        }
        current = instance->instance.parent;
        ++depth;
    }
    return nullptr;
}

bool MaterialLibrary::validate_parent(asset::AssetId instance, asset::AssetId parent_id,
                                      std::string* error) const {
    if (find_base(parent_id) == nullptr && find_instance(parent_id) == nullptr) {
        if (error != nullptr) {
            *error = "parent material was not found";
        }
        return false;
    }
    asset::AssetId current = parent_id;
    u32 depth = 1;
    while (true) {
        if (current == instance) {
            if (error != nullptr) {
                *error = "material instance parent chain would cycle";
            }
            return false;
        }
        if (depth >= MaterialInstance::kMaxChainDepth) {
            // The child adds one more level, so a parent chain already at the cap cannot
            // be extended.
            if (error != nullptr) {
                *error = "material instance parent chain exceeds 8 levels";
            }
            return false;
        }
        const InstanceEntry* entry = find_instance(current);
        if (entry == nullptr) {
            break;
        }
        current = entry->instance.parent;
        ++depth;
    }
    return true;
}

asset::AssetId MaterialLibrary::add_instance(std::string name, asset::AssetId parent,
                                             std::string* error) {
    if (!validate_parent({}, parent, error)) {
        return {};
    }
    InstanceEntry entry;
    entry.id = make_id("instance", name, instance_serial_++);
    entry.instance.name = std::move(name);
    entry.instance.parent = parent;
    instances_.push_back(std::move(entry));
    return instances_.back().id;
}

bool MaterialLibrary::reparent_instance(asset::AssetId instance, asset::AssetId parent,
                                        std::string* error) {
    InstanceEntry* entry = find_instance(instance);
    if (entry == nullptr) {
        if (error != nullptr) {
            *error = "material instance was not found";
        }
        return false;
    }
    if (!validate_parent(instance, parent, error)) {
        return false;
    }
    entry->instance.parent = parent;
    return true;
}

bool MaterialLibrary::remove_instance(asset::AssetId instance) {
    // Children keep their file but would dangle; remove the whole subtree so resolution
    // never walks into a missing node.
    std::vector<asset::AssetId> to_remove{instance};
    for (usize index = 0; index < to_remove.size(); ++index) {
        for (const InstanceEntry& entry : instances_) {
            if (entry.instance.parent == to_remove[index]) {
                to_remove.push_back(entry.id);
            }
        }
    }
    const auto before = instances_.size();
    instances_.erase(std::remove_if(instances_.begin(), instances_.end(),
                                    [&to_remove](const InstanceEntry& entry) {
                                        return std::any_of(to_remove.begin(), to_remove.end(),
                                                           [&entry](asset::AssetId id) {
                                                               return id == entry.id;
                                                           });
                                    }),
                     instances_.end());
    return instances_.size() != before;
}

std::vector<std::string> MaterialLibrary::chain_names(asset::AssetId material) const {
    std::vector<std::string> names;
    asset::AssetId current = material;
    u32 depth = 0;
    while (depth <= MaterialInstance::kMaxChainDepth) {
        if (const BaseMaterial* base = find_base(current); base != nullptr) {
            names.push_back(base->name);
            break;
        }
        const InstanceEntry* instance = find_instance(current);
        if (instance == nullptr) {
            break;
        }
        names.push_back(instance->instance.name);
        current = instance->instance.parent;
        ++depth;
    }
    return names;
}

namespace {

struct ChainLevel {
    const MaterialLibrary::BaseMaterial* base = nullptr;
    const MaterialLibrary::InstanceEntry* instance = nullptr;
    // True when a Final instance exists strictly below this level in the chain, i.e.
    // between it and the material being resolved. The stored overrides stay untouched;
    // only effective reads skip them.
    bool overrides_suppressed = false;
    // True for the Final level and its ancestors when a Final exists: their
    // stored values are the effective baseline, not an override of the reader.
    bool inherited_from_final = false;
};

// (final material instances use effective
// static state) no code was copied.
// recorded-final / no-descendant-load optimization is represented by rebuilding the
// effective chain from the stored parent ids on each effective read, so toggling Final
// never loads, destroys, or edits a descendant instance.
std::vector<ChainLevel> build_chain(const MaterialLibrary& library, asset::AssetId material) {
    if (g_chain_probe.load(std::memory_order_relaxed)) {
        g_chain_recomputes.fetch_add(1, std::memory_order_relaxed);
    }
    std::vector<ChainLevel> chain;
    asset::AssetId current = material;
    u32 depth = 0;
    while (depth <= MaterialInstance::kMaxChainDepth) {
        if (const auto* base = library.find_base(current); base != nullptr) {
            chain.push_back(ChainLevel{base, nullptr, false});
            break;
        }
        const auto* instance = library.find_instance(current);
        if (instance == nullptr) {
            break;
        }
        chain.push_back(ChainLevel{nullptr, instance, false});
        current = instance->instance.parent;
        ++depth;
    }
    // The chain runs from the resolved material up to the base. A Final ancestor
    // suppresses the levels BELOW it (the descendants preceding it in this
    // vector); the Final level itself and its ancestors keep their own values.
    const std::size_t final_index = [&chain]() {
        for (std::size_t i = 0; i < chain.size(); ++i) {
            if (chain[i].instance != nullptr && chain[i].instance->instance.is_final) {
                return i;
            }
        }
        return chain.size();
    }();
    if (final_index < chain.size()) {
        for (std::size_t i = 0; i < final_index; ++i) {
            chain[i].overrides_suppressed = true;
        }
        for (std::size_t i = final_index; i < chain.size(); ++i) {
            chain[i].inherited_from_final = true;
        }
    }
    return chain;
}

const MaterialNode* find_parameter_node(const MaterialGraph& graph, std::string_view name,
                                        std::span<const MaterialNodeKind> kinds) {
    for (const MaterialNode& node : graph.nodes()) {
        const bool kind_matches =
            std::find(kinds.begin(), kinds.end(), node.kind) != kinds.end();
        if (kind_matches && node.parameter == name) {
            return &node;
        }
    }
    return nullptr;
}

} // namespace

namespace {
constexpr MaterialNodeKind kScalarKinds[] = {MaterialNodeKind::ScalarParameter};
constexpr MaterialNodeKind kVectorKinds[] = {MaterialNodeKind::VectorParameter};
constexpr MaterialNodeKind kTextureKinds[] = {MaterialNodeKind::TextureParameter};
constexpr MaterialNodeKind kSwitchKinds[] = {MaterialNodeKind::StaticSwitch};
} // namespace

MaterialResolvedValue MaterialLibrary::resolve_scalar(asset::AssetId material,
                                                      std::string_view name) const {
    MaterialResolvedValue resolved;
    for (const ChainLevel& level : build_chain(*this, material)) {
        if (level.instance != nullptr) {
            if (!level.overrides_suppressed) {
                const MaterialScalarOverride* value = level.instance->instance.find_scalar(name);
                if (value != nullptr && value->enabled) {
                    resolved.found = true;
                    resolved.overridden = !level.inherited_from_final;
                    resolved.value = Vec4(value->value, 0.0f, 0.0f, 0.0f);
                    resolved.source = level.instance->instance.name;
                    resolved.source_id = level.instance->id;
                    return resolved;
                }
            }
            continue;
        }
        const MaterialNode* node =
            find_parameter_node(level.base->graph, name, std::span<const MaterialNodeKind>(
                                                                  kScalarKinds));
        if (node == nullptr) {
            return resolved;
        }
        resolved.found = true;
        resolved.value = node->value;
        resolved.source = level.base->name;
        resolved.source_id = level.base->id;
        return resolved;
    }
    return resolved;
}

MaterialResolvedValue MaterialLibrary::resolve_vector(asset::AssetId material,
                                                      std::string_view name) const {
    MaterialResolvedValue resolved;
    for (const ChainLevel& level : build_chain(*this, material)) {
        if (level.instance != nullptr) {
            if (!level.overrides_suppressed) {
                const MaterialVectorOverride* value = level.instance->instance.find_vector(name);
                if (value != nullptr && value->enabled) {
                    resolved.found = true;
                    resolved.overridden = !level.inherited_from_final;
                    resolved.value = value->value;
                    resolved.source = level.instance->instance.name;
                    resolved.source_id = level.instance->id;
                    return resolved;
                }
            }
            continue;
        }
        const MaterialNode* node =
            find_parameter_node(level.base->graph, name, std::span<const MaterialNodeKind>(
                                                                  kVectorKinds));
        if (node == nullptr) {
            return resolved;
        }
        resolved.found = true;
        resolved.value = node->value;
        resolved.source = level.base->name;
        resolved.source_id = level.base->id;
        return resolved;
    }
    return resolved;
}

MaterialResolvedValue MaterialLibrary::resolve_texture(asset::AssetId material,
                                                       std::string_view name) const {
    MaterialResolvedValue resolved;
    for (const ChainLevel& level : build_chain(*this, material)) {
        if (level.instance != nullptr) {
            if (!level.overrides_suppressed) {
                const MaterialTextureOverride* value = level.instance->instance.find_texture(name);
                if (value != nullptr && value->enabled) {
                    resolved.found = true;
                    resolved.overridden = !level.inherited_from_final;
                    resolved.texture = value->texture;
                    resolved.source = level.instance->instance.name;
                    resolved.source_id = level.instance->id;
                    return resolved;
                }
            }
            continue;
        }
        const MaterialNode* node =
            find_parameter_node(level.base->graph, name, std::span<const MaterialNodeKind>(
                                                                  kTextureKinds));
        if (node == nullptr) {
            return resolved;
        }
        resolved.found = true;
        resolved.texture = node->texture;
        resolved.source = level.base->name;
        resolved.source_id = level.base->id;
        return resolved;
    }
    return resolved;
}

MaterialResolvedValue MaterialLibrary::resolve_switch(asset::AssetId material,
                                                      std::string_view name) const {
    MaterialResolvedValue resolved;
    for (const ChainLevel& level : build_chain(*this, material)) {
        if (level.instance != nullptr) {
            if (!level.overrides_suppressed) {
                const MaterialSwitchOverride* value = level.instance->instance.find_switch(name);
                if (value != nullptr && value->enabled) {
                    resolved.found = true;
                    resolved.overridden = !level.inherited_from_final;
                    resolved.value = Vec4(value->value ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
                    resolved.source = level.instance->instance.name;
                    resolved.source_id = level.instance->id;
                    return resolved;
                }
            }
            continue;
        }
        const MaterialNode* node =
            find_parameter_node(level.base->graph, name, std::span<const MaterialNodeKind>(
                                                                  kSwitchKinds));
        if (node == nullptr) {
            return resolved;
        }
        resolved.found = true;
        resolved.value = Vec4(node->switch_default ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
        resolved.source = level.base->name;
        resolved.source_id = level.base->id;
        return resolved;
    }
    return resolved;
}

MaterialCompileJob MaterialLibrary::make_compile_job(
    asset::AssetId material, u32 generation,
    std::span<const MaterialCollectionHash> collections) const {
    MaterialCompileJob job;
    const MaterialGraph* graph = find_graph(material);
    if (graph == nullptr) {
        return job;
    }
    job.graph = *graph;
    job.collections.assign(collections.begin(), collections.end());

    for (const MaterialNode& node : job.graph.nodes()) {
        if (node.kind != MaterialNodeKind::StaticSwitch || node.parameter.empty()) {
            continue;
        }
        // Effective (final-scope filtered) read: a descendant of a Final ancestor cannot
        // introduce its own switch permutation into the job.
        const MaterialResolvedValue value = resolve_switch(material, node.parameter);
        const bool switch_value = value.found ? value.value.x != 0.0f : node.switch_default;
        const auto existing = std::find_if(
            job.switch_overrides.begin(), job.switch_overrides.end(),
            [&node](const auto& pair) { return pair.first == node.parameter; });
        if (existing == job.switch_overrides.end()) {
            job.switch_overrides.emplace_back(node.parameter, switch_value);
        }
    }
    std::sort(job.switch_overrides.begin(), job.switch_overrides.end(),
              [](const auto& left, const auto& right) { return left.first < right.first; });
    job.generation = generation;
    return job;
}

bool MaterialCollection::set_scalar(std::string name, f32 value) {
    for (MaterialCollectionEntry& entry : entries) {
        if (entry.name == name) {
            if (entry.type != MaterialParameterType::Scalar) {
                return false;
            }
            entry.value = Vec4(value, 0.0f, 0.0f, 0.0f);
            ++version;
            recompute_hash();
            return true;
        }
    }
    entries.push_back(MaterialCollectionEntry{std::move(name), MaterialParameterType::Scalar,
                                              Vec4(value, 0.0f, 0.0f, 0.0f)});
    ++version;
    recompute_hash();
    return true;
}

bool MaterialCollection::set_vector(std::string name, Vec4 value) {
    for (MaterialCollectionEntry& entry : entries) {
        if (entry.name == name) {
            if (entry.type != MaterialParameterType::Vector) {
                return false;
            }
            entry.value = value;
            ++version;
            recompute_hash();
            return true;
        }
    }
    entries.push_back(MaterialCollectionEntry{std::move(name), MaterialParameterType::Vector,
                                              value});
    ++version;
    recompute_hash();
    return true;
}

const MaterialCollectionEntry* MaterialCollection::find(std::string_view name) const {
    for (const MaterialCollectionEntry& entry : entries) {
        if (entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

void MaterialCollection::recompute_hash() {
    asset::Hasher hasher;
    hasher.update("collection:");
    hasher.update(name);
    hasher.update_u32(version);
    std::vector<const MaterialCollectionEntry*> sorted;
    for (const MaterialCollectionEntry& entry : entries) {
        sorted.push_back(&entry);
    }
    std::sort(sorted.begin(), sorted.end(),
              [](const auto* left, const auto* right) { return left->name < right->name; });
    for (const MaterialCollectionEntry* entry : sorted) {
        hasher.update(entry->name);
        hasher.update_u32(static_cast<u32>(entry->type));
        hasher.update(std::span<const u8>(reinterpret_cast<const u8*>(&entry->value),
                                          sizeof(entry->value)));
    }
    hash = hasher.finish();
}

MaterialCollection* MaterialCollectionLibrary::upsert(std::string name) {
    for (MaterialCollection& collection : collections_) {
        if (collection.name == name) {
            return &collection;
        }
    }
    MaterialCollection collection;
    collection.name = std::move(name);
    collection.version = 1;
    collection.recompute_hash();
    collections_.push_back(std::move(collection));
    return &collections_.back();
}

const MaterialCollection* MaterialCollectionLibrary::find(std::string_view name) const {
    for (const MaterialCollection& collection : collections_) {
        if (collection.name == name) {
            return &collection;
        }
    }
    return nullptr;
}

MaterialCollection* MaterialCollectionLibrary::find(std::string_view name) {
    for (MaterialCollection& collection : collections_) {
        if (collection.name == name) {
            return &collection;
        }
    }
    return nullptr;
}

std::vector<MaterialCollectionHash> MaterialCollectionLibrary::hashes_for(
    const MaterialGraph& graph) const {
    std::vector<MaterialCollectionHash> hashes;
    for (const MaterialNode& node : graph.nodes()) {
        if (node.kind != MaterialNodeKind::CollectionScalar &&
            node.kind != MaterialNodeKind::CollectionVector) {
            continue;
        }
        std::string collection_name;
        if (!collection_reference(node.parameter, collection_name)) {
            continue;
        }
        const MaterialCollection* collection = find(collection_name);
        if (collection == nullptr) {
            continue;
        }
        const bool exists =
            std::any_of(hashes.begin(), hashes.end(), [&collection_name](const auto& entry) {
                return entry.name == collection_name;
            });
        if (!exists) {
            hashes.push_back(MaterialCollectionHash{collection_name, collection->hash});
        }
    }
    std::sort(hashes.begin(), hashes.end(),
              [](const MaterialCollectionHash& left, const MaterialCollectionHash& right) {
                  return left.name < right.name;
              });
    return hashes;
}

std::vector<std::string> MaterialCollectionLibrary::dependents(
    std::span<const MaterialGraph* const> graphs, std::string_view collection) const {
    std::vector<std::string> names;
    for (const MaterialGraph* graph : graphs) {
        if (graph == nullptr) {
            continue;
        }
        for (const MaterialNode& node : graph->nodes()) {
            std::string collection_name;
            if ((node.kind == MaterialNodeKind::CollectionScalar ||
                 node.kind == MaterialNodeKind::CollectionVector) &&
                collection_reference(node.parameter, collection_name) &&
                collection_name == collection) {
                names.push_back(graph->name);
                break;
            }
        }
    }
    return names;
}

} // namespace whale::editor
