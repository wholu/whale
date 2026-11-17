#include "whale/audio/graph/GraphAsset.h"

#include "whale/audio/graph/GraphNode.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

namespace whale::sgraph {
namespace {

constexpr const char* kGraphMagic = "whalegraph";
constexpr u32 kGraphFormatVersion = 1;

[[nodiscard]] bool parse_f32(const std::string& token, f32& value) {
    if (token.empty()) {
        return false;
    }
    char* end = nullptr;
    const float parsed = std::strtof(token.c_str(), &end);
    if (end == token.c_str() || *end != '\0' || !std::isfinite(parsed)) {
        return false;
    }
    value = parsed;
    return true;
}

[[nodiscard]] bool parse_u32(const std::string& token, u32& value) {
    if (token.empty()) {
        return false;
    }
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(token.c_str(), &end, 10);
    if (end == token.c_str() || *end != '\0' || parsed > 0xFFFFFFFFul) {
        return false;
    }
    value = static_cast<u32>(parsed);
    return true;
}

[[nodiscard]] bool tokenize(std::string_view line, std::vector<std::string>& tokens) {
    tokens.clear();
    usize index = 0;
    while (index < line.size()) {
        while (index < line.size() && std::isspace(static_cast<unsigned char>(line[index])) != 0) {
            ++index;
        }
        if (index >= line.size() || line[index] == '#') {
            break;
        }
        std::string token;
        if (line[index] == '"') {
            ++index;
            bool closed = false;
            while (index < line.size()) {
                const char character = line[index++];
                if (character == '"') {
                    closed = true;
                    break;
                }
                if (character == '\\' && index < line.size()) {
                    const char escaped = line[index++];
                    switch (escaped) {
                    case 'n':
                        token.push_back('\n');
                        break;
                    case 't':
                        token.push_back('\t');
                        break;
                    case '\\':
                        token.push_back('\\');
                        break;
                    case '"':
                        token.push_back('"');
                        break;
                    default:
                        return false;
                    }
                    continue;
                }
                token.push_back(character);
            }
            if (!closed) {
                return false;
            }
        } else {
            while (index < line.size() &&
                   std::isspace(static_cast<unsigned char>(line[index])) == 0) {
                token.push_back(line[index++]);
            }
        }
        tokens.push_back(std::move(token));
    }
    return true;
}

[[nodiscard]] std::string quote(std::string_view text) {
    std::string result = "\"";
    for (char character : text) {
        switch (character) {
        case '\\':
            result += "\\\\";
            break;
        case '"':
            result += "\\\"";
            break;
        case '\n':
            result += "\\n";
            break;
        case '\t':
            result += "\\t";
            break;
        default:
            result.push_back(character);
            break;
        }
    }
    result.push_back('"');
    return result;
}

[[nodiscard]] std::string format_f32(f32 value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.9g", static_cast<double>(value));
    return buffer;
}

[[nodiscard]] bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

[[nodiscard]] bool node_has_param(const GraphAssetNode& node, std::string_view name) {
    return std::any_of(node.params.begin(), node.params.end(),
                       [name](const auto& entry) { return entry.first == name; });
}

} // namespace

GraphAssetNode& GraphAsset::add_node(std::string node_name, std::string node_type) {
    GraphAssetNode node;
    node.name = std::move(node_name);
    node.type = std::move(node_type);
    nodes.push_back(std::move(node));
    return nodes.back();
}

bool GraphAsset::add_parameter(GraphAssetParameter parameter) {
    if (parameter.name.empty() || parameters.size() >= kGraphMaxParameters) {
        return false;
    }
    if (!std::isfinite(parameter.default_value) || !std::isfinite(parameter.min_value) ||
        !std::isfinite(parameter.max_value) || !std::isfinite(parameter.smoothing_seconds) ||
        parameter.min_value > parameter.max_value || parameter.smoothing_seconds < 0.0f) {
        return false;
    }
    if (find_parameter(parameter.name) != nullptr) {
        return false;
    }
    parameters.push_back(std::move(parameter));
    return true;
}

bool GraphAsset::add_connection(std::string from_node, std::string from_port,
                                std::string to_node, std::string to_port) {
    if (connections.size() >= kGraphMaxEdges) {
        return false;
    }
    connections.push_back(GraphAssetConnection{std::move(from_node), std::move(from_port),
                                                std::move(to_node), std::move(to_port)});
    return true;
}

bool GraphAsset::set_node_param(std::string_view node_name, std::string name, f32 value) {
    GraphAssetNode* node = find_node(node_name);
    if (node == nullptr || !std::isfinite(value)) {
        return false;
    }
    for (auto& entry : node->params) {
        if (entry.first == name) {
            entry.second = value;
            return true;
        }
    }
    node->params.emplace_back(std::move(name), value);
    return true;
}

bool GraphAsset::set_node_sample(std::string_view node_name, std::string uri) {
    GraphAssetNode* node = find_node(node_name);
    if (node == nullptr) {
        return false;
    }
    node->sample = std::move(uri);
    return true;
}

bool GraphAsset::set_node_target(std::string_view node_name, std::string parameter) {
    GraphAssetNode* node = find_node(node_name);
    if (node == nullptr) {
        return false;
    }
    node->target = std::move(parameter);
    return true;
}

const GraphAssetNode* GraphAsset::find_node(std::string_view node_name) const noexcept {
    for (const GraphAssetNode& node : nodes) {
        if (node.name == node_name) {
            return &node;
        }
    }
    return nullptr;
}

GraphAssetNode* GraphAsset::find_node(std::string_view node_name) noexcept {
    for (GraphAssetNode& node : nodes) {
        if (node.name == node_name) {
            return &node;
        }
    }
    return nullptr;
}

const GraphAssetParameter* GraphAsset::find_parameter(std::string_view parameter_name) const noexcept {
    for (const GraphAssetParameter& parameter : parameters) {
        if (parameter.name == parameter_name) {
            return &parameter;
        }
    }
    return nullptr;
}

usize GraphAsset::node_index(std::string_view node_name) const noexcept {
    for (usize index = 0; index < nodes.size(); ++index) {
        if (nodes[index].name == node_name) {
            return index;
        }
    }
    return static_cast<usize>(kGraphInvalidIndex);
}

bool GraphAsset::validate(std::string* error) const {
    if (name.empty()) {
        return fail(error, "graph name is empty");
    }
    if (nodes.empty()) {
        return fail(error, "graph has no nodes");
    }
    if (nodes.size() > kGraphMaxNodes) {
        return fail(error, "graph has too many nodes");
    }
    if (connections.size() > kGraphMaxEdges) {
        return fail(error, "graph has too many connections");
    }
    if (parameters.size() > kGraphMaxParameters) {
        return fail(error, "graph has too many parameters");
    }

    const GraphNodeRegistry& registry = builtin_graph_registry();
    u32 output_count = 0;
    for (usize index = 0; index < nodes.size(); ++index) {
        const GraphAssetNode& node = nodes[index];
        if (node.name.empty()) {
            return fail(error, "node #" + std::to_string(index) + " has an empty name");
        }
        for (usize other = index + 1; other < nodes.size(); ++other) {
            if (nodes[other].name == node.name) {
                return fail(error, "duplicate node name '" + node.name + "'");
            }
        }
        const GraphNodeDesc* desc = registry.find(node.type);
        if (desc == nullptr) {
            return fail(error, "unknown node type '" + node.type + "' on '" + node.name + "'");
        }
        if (node.type == "graph_out") {
            ++output_count;
        }
        if (!node.sample.empty() && !desc->uses_sample) {
            return fail(error, "node '" + node.name + "' has a sample but its type does not use one");
        }
        if (!node.target.empty()) {
            if (!desc->uses_target_parameter) {
                return fail(error, "node '" + node.name + "' has a target but its type does not use one");
            }
            if (find_parameter(node.target) == nullptr) {
                return fail(error, "node '" + node.name + "' targets unknown parameter '" +
                                       node.target + "'");
            }
        } else if (desc->uses_target_parameter) {
            return fail(error, "node '" + node.name + "' requires a target parameter");
        }
        for (const auto& param : node.params) {
            const GraphNodeParamDesc* declared = nullptr;
            for (u32 param_index = 0; param_index < desc->param_count; ++param_index) {
                if (param.first == desc->params[param_index].name) {
                    declared = &desc->params[param_index];
                    break;
                }
            }
            if (declared == nullptr) {
                return fail(error, "node '" + node.name + "' has unknown parameter '" + param.first +
                                       "'");
            }
            if (!std::isfinite(param.second)) {
                return fail(error, "node '" + node.name + "' parameter '" + param.first +
                                       "' is not finite");
            }
            if (!node_has_param(node, declared->name)) {
                return fail(error, "internal parameter table mismatch");
            }
        }
    }
    if (output_count != 1) {
        return fail(error, "graph must contain exactly one graph_out node");
    }
    for (const GraphAssetParameter& parameter : parameters) {
        if (parameter.name.empty()) {
            return fail(error, "parameter name is empty");
        }
        if (!std::isfinite(parameter.default_value) || !std::isfinite(parameter.min_value) ||
            !std::isfinite(parameter.max_value) || !std::isfinite(parameter.smoothing_seconds) ||
            parameter.min_value > parameter.max_value || parameter.smoothing_seconds < 0.0f) {
            return fail(error, "parameter '" + parameter.name + "' has an invalid range");
        }
    }
    for (usize index = 0; index < parameters.size(); ++index) {
        for (usize other = index + 1; other < parameters.size(); ++other) {
            if (parameters[other].name == parameters[index].name) {
                return fail(error, "duplicate parameter name '" + parameters[index].name + "'");
            }
        }
    }
    for (const GraphAssetConnection& connection : connections) {
        const GraphAssetNode* from = find_node(connection.from_node);
        const GraphAssetNode* to = find_node(connection.to_node);
        if (from == nullptr || to == nullptr) {
            return fail(error, "connection references an unknown node");
        }
        const GraphNodeDesc* from_desc = registry.find(from->type);
        const GraphNodeDesc* to_desc = registry.find(to->type);
        if (from_desc == nullptr || to_desc == nullptr) {
            return fail(error, "connection references an unknown node type");
        }
        const GraphPortDesc* from_port = nullptr;
        for (u32 port = 0; port < from_desc->output_count; ++port) {
            if (connection.from_port == from_desc->outputs[port].name) {
                from_port = &from_desc->outputs[port];
                break;
            }
        }
        const GraphPortDesc* to_port = nullptr;
        for (u32 port = 0; port < to_desc->input_count; ++port) {
            if (connection.to_port == to_desc->inputs[port].name) {
                to_port = &to_desc->inputs[port];
                break;
            }
        }
        if (from_port == nullptr) {
            return fail(error, "unknown output port '" + connection.from_port + "' on '" +
                                   connection.from_node + "'");
        }
        if (to_port == nullptr) {
            return fail(error, "unknown input port '" + connection.to_port + "' on '" +
                                   connection.to_node + "'");
        }
        if (from_port->type != to_port->type) {
            return fail(error, "port type mismatch from '" + connection.from_node + "." +
                                   connection.from_port + "' (" +
                                   graph_port_type_name(from_port->type) + ") to '" +
                                   connection.to_node + "." + connection.to_port + "' (" +
                                   graph_port_type_name(to_port->type) + ")");
        }
        for (const GraphAssetConnection& other : connections) {
            if (&other == &connection) {
                continue;
            }
            if (other.to_node == connection.to_node && other.to_port == connection.to_port) {
                return fail(error, "input '" + connection.to_node + "." + connection.to_port +
                                       "' has multiple sources");
            }
        }
    }
    return true;
}

std::string encode_graph_asset(const GraphAsset& asset) {
    std::ostringstream out;
    out << kGraphMagic << ' ' << kGraphFormatVersion << '\n';
    out << "name " << quote(asset.name) << '\n';
    for (const GraphAssetParameter& parameter : asset.parameters) {
        out << "parameter " << quote(parameter.name) << ' ' << format_f32(parameter.default_value)
            << ' ' << format_f32(parameter.min_value) << ' ' << format_f32(parameter.max_value)
            << ' ' << format_f32(parameter.smoothing_seconds) << '\n';
    }
    for (const GraphAssetNode& node : asset.nodes) {
        out << "node " << quote(node.name) << ' ' << quote(node.type) << ' ' << format_f32(node.x)
            << ' ' << format_f32(node.y) << '\n';
        for (const auto& param : node.params) {
            out << "node_param " << quote(node.name) << ' ' << quote(param.first) << ' '
                << format_f32(param.second) << '\n';
        }
        if (!node.sample.empty()) {
            out << "node_sample " << quote(node.name) << ' ' << quote(node.sample) << '\n';
        }
        if (!node.target.empty()) {
            out << "node_target " << quote(node.name) << ' ' << quote(node.target) << '\n';
        }
    }
    for (const GraphAssetConnection& connection : asset.connections) {
        out << "connect " << quote(connection.from_node) << ' ' << quote(connection.from_port) << ' '
            << quote(connection.to_node) << ' ' << quote(connection.to_port) << '\n';
    }
    out << "end\n";
    return out.str();
}

bool decode_graph_asset(std::string_view text, GraphAsset& asset, std::string* error) {
    GraphAsset parsed;
    bool saw_header = false;
    usize line_number = 0;
    std::vector<std::string> tokens;

    usize begin = 0;
    while (begin <= text.size()) {
        usize end = text.find('\n', begin);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        std::string_view line = text.substr(begin, end - begin);
        ++line_number;
        if (!tokenize(line, tokens)) {
            return fail(error, "line " + std::to_string(line_number) + ": malformed quoting");
        }
        if (!tokens.empty()) {
            const std::string& command = tokens[0];
            if (command == kGraphMagic) {
                u32 version = 0;
                if (tokens.size() != 2 || !parse_u32(tokens[1], version) ||
                    version != kGraphFormatVersion) {
                    return fail(error, "line " + std::to_string(line_number) +
                                           ": unsupported graph version");
                }
                saw_header = true;
            } else if (!saw_header) {
                return fail(error, "line " + std::to_string(line_number) +
                                       ": missing whalegraph header");
            } else if (command == "name") {
                if (tokens.size() != 2) {
                    return fail(error, "line " + std::to_string(line_number) + ": bad name");
                }
                parsed.name = tokens[1];
            } else if (command == "parameter") {
                if (tokens.size() != 6) {
                    return fail(error, "line " + std::to_string(line_number) +
                                           ": bad parameter");
                }
                GraphAssetParameter parameter;
                parameter.name = tokens[1];
                if (!parse_f32(tokens[2], parameter.default_value) ||
                    !parse_f32(tokens[3], parameter.min_value) ||
                    !parse_f32(tokens[4], parameter.max_value) ||
                    !parse_f32(tokens[5], parameter.smoothing_seconds)) {
                    return fail(error, "line " + std::to_string(line_number) +
                                           ": bad parameter number");
                }
                if (!parsed.add_parameter(std::move(parameter))) {
                    return fail(error, "line " + std::to_string(line_number) +
                                           ": duplicate or invalid parameter");
                }
            } else if (command == "node") {
                if (tokens.size() != 3 && tokens.size() != 5) {
                    return fail(error, "line " + std::to_string(line_number) + ": bad node");
                }
                GraphAssetNode& node = parsed.add_node(tokens[1], tokens[2]);
                if (tokens.size() == 5) {
                    if (!parse_f32(tokens[3], node.x) || !parse_f32(tokens[4], node.y)) {
                        return fail(error, "line " + std::to_string(line_number) +
                                               ": bad node position");
                    }
                }
            } else if (command == "node_param") {
                if (tokens.size() != 4) {
                    return fail(error, "line " + std::to_string(line_number) + ": bad node_param");
                }
                f32 value = 0.0f;
                if (!parse_f32(tokens[3], value)) {
                    return fail(error, "line " + std::to_string(line_number) +
                                           ": bad node_param value");
                }
                GraphAssetNode* node = parsed.find_node(tokens[1]);
                if (node == nullptr) {
                    return fail(error, "line " + std::to_string(line_number) +
                                           ": node_param references unknown node");
                }
                node->params.emplace_back(tokens[2], value);
            } else if (command == "node_sample") {
                if (tokens.size() != 3) {
                    return fail(error, "line " + std::to_string(line_number) +
                                           ": bad node_sample");
                }
                GraphAssetNode* node = parsed.find_node(tokens[1]);
                if (node == nullptr) {
                    return fail(error, "line " + std::to_string(line_number) +
                                           ": node_sample references unknown node");
                }
                node->sample = tokens[2];
            } else if (command == "node_target") {
                if (tokens.size() != 3) {
                    return fail(error, "line " + std::to_string(line_number) +
                                           ": bad node_target");
                }
                GraphAssetNode* node = parsed.find_node(tokens[1]);
                if (node == nullptr) {
                    return fail(error, "line " + std::to_string(line_number) +
                                           ": node_target references unknown node");
                }
                node->target = tokens[2];
            } else if (command == "connect") {
                if (tokens.size() != 5) {
                    return fail(error, "line " + std::to_string(line_number) + ": bad connect");
                }
                if (!parsed.add_connection(tokens[1], tokens[2], tokens[3], tokens[4])) {
                    return fail(error, "line " + std::to_string(line_number) +
                                           ": connection table is full");
                }
            } else if (command == "end") {
                if (tokens.size() != 1 || end + 1 < text.size()) {
                    return fail(error, "line " + std::to_string(line_number) +
                                           ": trailing data after end");
                }
                break;
            } else {
                return fail(error, "line " + std::to_string(line_number) + ": unknown command '" +
                                       command + "'");
            }
        }
        if (end == text.size()) {
            break;
        }
        begin = end + 1;
    }

    if (!saw_header) {
        return fail(error, "missing whalegraph header");
    }
    asset = std::move(parsed);
    return true;
}

bool save_graph_asset(const std::string& path, const GraphAsset& asset, std::string* error) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        return fail(error, "cannot open '" + path + "' for writing");
    }
    const std::string text = encode_graph_asset(asset);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!file) {
        return fail(error, "write failed for '" + path + "'");
    }
    return true;
}

bool load_graph_asset(const std::string& path, GraphAsset& asset, std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return fail(error, "cannot open '" + path + "'");
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    if (!file && !file.eof()) {
        return fail(error, "read failed for '" + path + "'");
    }
    return decode_graph_asset(buffer.str(), asset, error);
}

} // namespace whale::sgraph
