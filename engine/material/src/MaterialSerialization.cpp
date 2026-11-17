#include "whale/material/MaterialSerialization.h"

#include <algorithm>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <utility>
#include <vector>

namespace whale::material {
namespace {

constexpr u32 kOutputCount = static_cast<u32>(MaterialProperty::Count);

void write_f32(std::ostream& out, f32 value) {
    out << std::setprecision(std::numeric_limits<f32>::max_digits10) << value;
}

void write_quoted(std::ostream& out, std::string_view text) {
    out << '"';
    for (const char character : text) {
        switch (character) {
        case '\\': out << "\\\\"; break;
        case '"': out << "\\\""; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        default: out << character; break;
        }
    }
    out << '"';
}

bool read_quoted(std::istream& in, std::string& text) {
    in >> std::ws;
    if (in.peek() != '"') {
        return false;
    }
    in.get();
    text.clear();
    bool escaped = false;
    char character = '\0';
    while (in.get(character)) {
        if (escaped) {
            switch (character) {
            case 'n': text.push_back('\n'); break;
            case 'r': text.push_back('\r'); break;
            case '\\': text.push_back('\\'); break;
            case '"': text.push_back('"'); break;
            default: text.push_back(character); break;
            }
            escaped = false;
        } else if (character == '\\') {
            escaped = true;
        } else if (character == '"') {
            return true;
        } else {
            text.push_back(character);
        }
    }
    return false;
}

bool read_line(std::istream& in, std::string& line) {
    while (std::getline(in, line)) {
        const usize first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos) {
            continue;
        }
        line.erase(0, first);
        const usize last = line.find_last_not_of(" \t\r");
        line.erase(last + 1);
        return true;
    }
    return false;
}

void set_error(std::string* error, std::string_view message) {
    if (error != nullptr) {
        *error = std::string(message);
    }
}

} // namespace

std::string serialize_material_document(const MaterialDocument& document, u32 version) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << kMaterialDocumentFormat << ' ' << version << '\n';
    out << "name ";
    write_quoted(out, document.name);
    out << '\n';

    std::vector<const Node*> nodes;
    nodes.reserve(document.graph.nodes().size());
    for (const Node& node : document.graph.nodes()) {
        nodes.push_back(&node);
    }
    std::sort(nodes.begin(), nodes.end(), [](const Node* a, const Node* b) {
        return a->id < b->id;
    });

    out << "nodes " << nodes.size() << '\n';
    for (const Node* node : nodes) {
        out << "node " << node->id << ' ' << static_cast<u32>(node->kind) << ' '
            << static_cast<u32>(node->value_type) << ' ';
        write_f32(out, node->value.x);
        out << ' ';
        write_f32(out, node->value.y);
        out << ' ';
        write_f32(out, node->value.z);
        out << ' ';
        write_f32(out, node->value.w);
        out << ' ' << static_cast<u32>(node->mask) << ' ';
        write_f32(out, node->scalar);
        out << ' ' << (node->boolean ? 1u : 0u) << ' ' << node->collection_id << ' ';
        write_quoted(out, node->name);
        if (version >= 2) {
            out << ' ' << node->closure_type << ' ' << node->closure_flags;
            const f32 params[4] = {node->closure_params.x, node->closure_params.y,
                                   node->closure_params.z, node->closure_params.w};
            const f32 f0[4] = {node->closure_f0.x, node->closure_f0.y, node->closure_f0.z,
                               node->closure_f0.w};
            const f32 normal[3] = {node->closure_normal.x, node->closure_normal.y,
                                   node->closure_normal.z};
            for (const f32 value : params) {
                out << ' ';
                write_f32(out, value);
            }
            for (const f32 value : f0) {
                out << ' ';
                write_f32(out, value);
            }
            for (const f32 value : normal) {
                out << ' ';
                write_f32(out, value);
            }
        }
        out << '\n';
    }

    std::vector<Edge> edges = document.graph.edges();
    std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) {
        if (a.to != b.to) {
            return a.to < b.to;
        }
        if (a.to_pin != b.to_pin) {
            return a.to_pin < b.to_pin;
        }
        if (a.from != b.from) {
            return a.from < b.from;
        }
        return a.from_output < b.from_output;
    });
    out << "edges " << edges.size() << '\n';
    for (const Edge& edge : edges) {
        out << "edge " << edge.from << ' ' << edge.from_output << ' ' << edge.to << ' '
            << edge.to_pin << '\n';
    }

    out << "outputs " << kOutputCount << '\n';
    for (u32 index = 0; index < kOutputCount; ++index) {
        const OutputConnection& output =
            document.graph.output(static_cast<MaterialProperty>(index));
        out << "output " << index << ' ' << output.node << ' ' << output.output << '\n';
    }

    if (version >= 2) {
        const u32 count = document.has_closures
                              ? std::min(document.closures.closure_count, kMaxClosureCount)
                              : 0u;
        out << "closures " << count << ' ' << (document.closures.coverage_mask ? 1u : 0u)
            << '\n';
        for (u32 index = 0; index < count; ++index) {
            const MaterialClosure& closure = document.closures.closures[index];
            out << "closure " << static_cast<u32>(closure.type) << ' ';
            write_f32(out, closure.weight);
            out << ' ';
            write_f32(out, closure.base_color.x);
            out << ' ';
            write_f32(out, closure.base_color.y);
            out << ' ';
            write_f32(out, closure.base_color.z);
            out << ' ';
            write_f32(out, closure.metallic);
            out << ' ';
            write_f32(out, closure.roughness);
            out << ' ';
            write_f32(out, closure.ior);
            out << ' ';
            write_f32(out, closure.f0.x);
            out << ' ';
            write_f32(out, closure.f0.y);
            out << ' ';
            write_f32(out, closure.f0.z);
            out << ' ';
            write_f32(out, closure.normal.x);
            out << ' ';
            write_f32(out, closure.normal.y);
            out << ' ';
            write_f32(out, closure.normal.z);
            out << ' ';
            write_f32(out, closure.thickness);
            out << ' ';
            write_f32(out, closure.layer_mask);
            out << ' ';
            write_f32(out, closure.emissive.x);
            out << ' ';
            write_f32(out, closure.emissive.y);
            out << ' ';
            write_f32(out, closure.emissive.z);
            out << '\n';
        }
    }

    out << "end\n";
    return out.str();
}

bool parse_material_document(std::string_view text, MaterialDocument& document,
                             std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    // Start from a clean document so a failed or v1 parse cannot inherit caller state.
    document = MaterialDocument{};
    std::istringstream in{std::string(text)};
    in.imbue(std::locale::classic());

    std::string line;
    if (!read_line(in, line)) {
        set_error(error, "empty material document");
        return false;
    }
    {
        std::istringstream header(line);
        std::string format;
        u32 version = 0;
        if (!(header >> format >> version) || format != kMaterialDocumentFormat) {
            set_error(error, "expected 'whalematerial <version>' header");
            return false;
        }
        if (version < kMaterialDocumentMinVersion || version > kMaterialDocumentVersion) {
            set_error(error, "unsupported material document version " + std::to_string(version));
            return false;
        }
        document.version = version;
    }

    if (!read_line(in, line)) {
        set_error(error, "missing material name");
        return false;
    }
    {
        std::istringstream name_line(line);
        std::string keyword;
        if (!(name_line >> keyword) || keyword != "name" || !read_quoted(name_line, document.name)) {
            set_error(error, "expected 'name'");
            return false;
        }
    }

    MaterialGraph graph;
    usize node_count = 0;
    if (!read_line(in, line)) {
        set_error(error, "missing node table");
        return false;
    }
    {
        std::istringstream nodes_line(line);
        std::string keyword;
        if (!(nodes_line >> keyword >> node_count) || keyword != "nodes") {
            set_error(error, "expected 'nodes <count>'");
            return false;
        }
    }
    for (usize index = 0; index < node_count; ++index) {
        if (!read_line(in, line)) {
            set_error(error, "truncated node table");
            return false;
        }
        std::istringstream node_line(line);
        std::string keyword;
        Node node;
        u32 kind = 0;
        u32 value_type = 0;
        u32 mask = 0;
        u32 boolean = 0;
        if (!(node_line >> keyword) || keyword != "node" ||
            !(node_line >> node.id >> kind >> value_type >> node.value.x >> node.value.y >>
              node.value.z >> node.value.w >> mask >> node.scalar >> boolean >>
              node.collection_id) ||
            !read_quoted(node_line, node.name)) {
            set_error(error, "malformed node record");
            return false;
        }
        if (kind >= static_cast<u32>(NodeKind::Count) ||
            value_type > static_cast<u32>(ValueType::Texture) ||
            mask > static_cast<u32>(ComponentMask::RGB)) {
            set_error(error, "node record has an out-of-range enum");
            return false;
        }
        node.kind = static_cast<NodeKind>(kind);
        node.value_type = static_cast<ValueType>(value_type);
        node.mask = static_cast<ComponentMask>(mask);
        node.boolean = boolean != 0;
        if (document.version >= 2) {
            if (!(node_line >> node.closure_type >> node.closure_flags >> node.closure_params.x >>
                  node.closure_params.y >> node.closure_params.z >> node.closure_params.w >>
                  node.closure_f0.x >> node.closure_f0.y >> node.closure_f0.z >>
                  node.closure_f0.w >> node.closure_normal.x >> node.closure_normal.y >>
                  node.closure_normal.z)) {
                set_error(error, "v2 node record is missing the closure payload");
                return false;
            }
        }
        if (graph.add_node(node.kind, node.id, node.name) == kInvalidNode) {
            set_error(error, "duplicate or invalid node id");
            return false;
        }
        *graph.find_node(node.id) = node;
    }

    usize edge_count = 0;
    if (!read_line(in, line)) {
        set_error(error, "missing edge table");
        return false;
    }
    {
        std::istringstream edges_line(line);
        std::string keyword;
        if (!(edges_line >> keyword >> edge_count) || keyword != "edges") {
            set_error(error, "expected 'edges <count>'");
            return false;
        }
    }
    for (usize index = 0; index < edge_count; ++index) {
        if (!read_line(in, line)) {
            set_error(error, "truncated edge table");
            return false;
        }
        std::istringstream edge_line(line);
        std::string keyword;
        Edge edge;
        if (!(edge_line >> keyword) || keyword != "edge" ||
            !(edge_line >> edge.from >> edge.from_output >> edge.to >> edge.to_pin) ||
            !edge.valid()) {
            set_error(error, "malformed edge record");
            return false;
        }
        // connect_pin preserves the single-producer-per-input contract.
        if (!graph.connect_pin(edge.from, edge.to_pin)) {
            set_error(error, "edge does not match a node input");
            return false;
        }
    }

    usize output_count = 0;
    if (!read_line(in, line)) {
        set_error(error, "missing output table");
        return false;
    }
    {
        std::istringstream outputs_line(line);
        std::string keyword;
        if (!(outputs_line >> keyword >> output_count) || keyword != "outputs" ||
            output_count != kOutputCount) {
            set_error(error, "expected 'outputs 8'");
            return false;
        }
    }
    for (usize index = 0; index < output_count; ++index) {
        if (!read_line(in, line)) {
            set_error(error, "truncated output table");
            return false;
        }
        std::istringstream output_line(line);
        std::string keyword;
        u32 property = 0;
        NodeId node = kInvalidNode;
        u32 output = 0;
        if (!(output_line >> keyword >> property >> node >> output) || keyword != "output" ||
            property >= kOutputCount) {
            set_error(error, "malformed output record");
            return false;
        }
        if (node != kInvalidNode &&
            !graph.set_output(static_cast<MaterialProperty>(property), node, output)) {
            set_error(error, "output references an unknown node");
            return false;
        }
    }

    document.graph = std::move(graph);
    document.closures = ClosureMaterial{};
    document.has_closures = false;

    if (!read_line(in, line)) {
        set_error(error, "missing end marker");
        return false;
    }
    if (line == "end") {
        // v1 documents have no closure table.
        if (document.version != kMaterialDocumentMinVersion) {
            set_error(error, "v2 document has no closure table");
            return false;
        }
        return true;
    }

    usize closure_count = 0;
    u32 coverage_mask = 0;
    {
        std::istringstream closures_line(line);
        std::string keyword;
        if (!(closures_line >> keyword >> closure_count >> coverage_mask) ||
            keyword != "closures" || closure_count > kMaxClosureCount) {
            set_error(error, "expected 'closures <0..4> <coverage_flag>'");
            return false;
        }
    }
    document.closures.coverage_mask = coverage_mask != 0;
    document.closures.closure_count = static_cast<u32>(closure_count);
    document.has_closures = closure_count > 0;
    for (usize index = 0; index < closure_count; ++index) {
        if (!read_line(in, line)) {
            set_error(error, "truncated closure table");
            return false;
        }
        std::istringstream closure_line(line);
        std::string keyword;
        MaterialClosure& closure = document.closures.closures[index];
        u32 type = 0;
        if (!(closure_line >> keyword) || keyword != "closure" ||
            !(closure_line >> type >> closure.weight >> closure.base_color.x >>
              closure.base_color.y >> closure.base_color.z >> closure.metallic >>
              closure.roughness >> closure.ior >> closure.f0.x >> closure.f0.y >> closure.f0.z >>
              closure.normal.x >> closure.normal.y >> closure.normal.z >> closure.thickness >>
              closure.layer_mask >> closure.emissive.x >> closure.emissive.y >>
              closure.emissive.z)) {
            set_error(error, "malformed closure record");
            return false;
        }
        if (type > static_cast<u32>(ClosureType::Custom)) {
            set_error(error, "closure record has an out-of-range type");
            return false;
        }
        closure.type = static_cast<ClosureType>(type);
    }

    if (!read_line(in, line) || line != "end") {
        set_error(error, "missing end marker");
        return false;
    }
    return true;
}

bool save_lamina_scene_extension(const MaterialDocument& document, std::string& text) {
    text = serialize_material_document(document, kMaterialDocumentVersion);
    return true;
}

bool load_lamina_scene_extension(u32 version, std::string_view text, MaterialDocument& document,
                                 std::string* error) {
    (void)version; // The version is carried inside the document header and validated there.
    return parse_material_document(text, document, error);
}

} // namespace whale::material
