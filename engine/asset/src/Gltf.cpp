#include "whale/asset/Gltf.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cgltf.h>
#include <cstring>
#include <limits>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace whale::asset {
namespace {

constexpr f32 kWeightThreshold = 1.0f / 65535.0f;

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] std::string percent_decode(const char* text) {
    std::string result;
    if (text == nullptr) {
        return result;
    }
    for (usize index = 0; text[index] != '\0'; ++index) {
        if (text[index] == '%' && text[index + 1] != '\0' && text[index + 2] != '\0' &&
            std::isxdigit(static_cast<unsigned char>(text[index + 1])) != 0 &&
            std::isxdigit(static_cast<unsigned char>(text[index + 2])) != 0) {
            const auto digit = [](char value) -> int {
                if (value >= '0' && value <= '9') {
                    return value - '0';
                }
                if (value >= 'a' && value <= 'f') {
                    return value - 'a' + 10;
                }
                return value - 'A' + 10;
            };
            result.push_back(static_cast<char>(digit(text[index + 1]) * 16 + digit(text[index + 2])));
            index += 2;
        } else {
            result.push_back(text[index]);
        }
    }
    return result;
}

// Rejects URIs that escape the glTF directory. The importer stores an
// unresolved path for the texture loader, so an unchecked "../" or a Windows
// drive/UNC prefix would become an arbitrary-file read.
[[nodiscard]] bool resolve_image_uri(const std::filesystem::path& directory, const char* uri,
                                     std::filesystem::path& output, std::string* error) {
    if (uri == nullptr) {
        set_error(error, "glTF image has a null URI");
        return false;
    }
    const std::string decoded = percent_decode(uri);
    if (decoded.empty()) {
        set_error(error, "glTF image URI is empty");
        return false;
    }
    if (decoded.find('\0') != std::string::npos) {
        set_error(error, "glTF image URI contains a NUL byte");
        return false;
    }
    for (const char character : decoded) {
        if (static_cast<unsigned char>(character) < 0x20 || character == '\\') {
            set_error(error, "glTF image URI contains a control character or backslash");
            return false;
        }
    }

    std::error_code code;
    const std::filesystem::path relative(decoded);
    if (relative.is_absolute() || relative.has_root_name() || relative.has_root_path()) {
        set_error(error, "glTF image URI is absolute, UNC, or drive-relative");
        return false;
    }
    if (decoded.size() >= 2 && std::isalpha(static_cast<unsigned char>(decoded[0])) != 0 &&
        decoded[1] == ':') {
        set_error(error, "glTF image URI has a drive prefix");
        return false;
    }
    if (decoded.find(':') != std::string::npos) {
        set_error(error, "glTF image URI uses an unsupported scheme");
        return false;
    }
    if (directory.empty()) {
        set_error(error, "external glTF image URI cannot be resolved without a base directory");
        return false;
    }

    const std::filesystem::path base = std::filesystem::weakly_canonical(directory, code);
    if (code) {
        set_error(error, "failed to canonicalize the glTF directory");
        return false;
    }
    const std::filesystem::path candidate = base / relative;
    const std::filesystem::path canonical = std::filesystem::weakly_canonical(candidate, code);
    if (code) {
        set_error(error, "failed to canonicalize a glTF image URI");
        return false;
    }
    const std::filesystem::path inside = std::filesystem::relative(canonical, base, code);
    if (code || inside.empty() || inside.is_absolute()) {
        set_error(error, "glTF image URI escapes the glTF directory");
        return false;
    }
    for (const std::filesystem::path& part : inside) {
        if (part == "..") {
            set_error(error, "glTF image URI escapes the glTF directory");
            return false;
        }
    }
    output = canonical;
    return true;
}

// cgltf already builds parent pointers from the children arrays, but it does
// not reject a graph with multiple parents or a cycle. Both would make every
// later parent walk unbounded, so validate the graph up front.
[[nodiscard]] bool validate_node_graph(const cgltf_data& data, u32 max_depth, std::string* error) {
    if (data.nodes_count > std::numeric_limits<u32>::max()) {
        set_error(error, "glTF has too many nodes");
        return false;
    }
    if (data.nodes_count == 0) {
        return true;
    }

    std::vector<u8> parent_count(data.nodes_count, 0);
    for (cgltf_size index = 0; index < data.nodes_count; ++index) {
        const cgltf_node& node = data.nodes[index];
        for (cgltf_size child = 0; child < node.children_count; ++child) {
            const cgltf_node* target = node.children[child];
            if (target == nullptr || target < data.nodes || target >= data.nodes + data.nodes_count) {
                set_error(error, "glTF node has an out-of-range child");
                return false;
            }
            const usize child_index = static_cast<usize>(target - data.nodes);
            if (++parent_count[child_index] > 1) {
                set_error(error, "glTF node has multiple parents");
                return false;
            }
        }
    }
    for (cgltf_size index = 0; index < data.nodes_count; ++index) {
        const cgltf_node& node = data.nodes[index];
        if (node.parent == nullptr) {
            continue;
        }
        if (node.parent < data.nodes || node.parent >= data.nodes + data.nodes_count) {
            set_error(error, "glTF node has an out-of-range parent");
            return false;
        }
    }

    // 0 = unseen, 1 = on the current parent path, 2 = finished. Every node is
    // visited once, so the walk is linear and cannot be made quadratic.
    std::vector<u8> state(data.nodes_count, 0);
    std::vector<const cgltf_node*> path;
    path.reserve(max_depth + 1);
    for (cgltf_size start = 0; start < data.nodes_count; ++start) {
        const cgltf_node* node = &data.nodes[start];
        if (state[start] == 2) {
            continue;
        }
        path.clear();
        while (node != nullptr) {
            const usize index = static_cast<usize>(node - data.nodes);
            if (state[index] == 1) {
                set_error(error, "glTF node graph contains a cycle");
                return false;
            }
            if (state[index] == 2) {
                break;
            }
            state[index] = 1;
            path.push_back(node);
            if (path.size() > max_depth) {
                set_error(error, "glTF node graph exceeds the depth cap");
                return false;
            }
            node = node->parent;
        }
        for (const cgltf_node* visited : path) {
            state[static_cast<usize>(visited - data.nodes)] = 2;
        }
    }
    return true;
}

// Explicit second line of defence after cgltf_validate: reads are limited to
// the declared view, and every view is limited to its buffer.
[[nodiscard]] bool validate_accessors_and_views(const cgltf_data& data, std::string* error) {
    for (cgltf_size index = 0; index < data.buffer_views_count; ++index) {
        const cgltf_buffer_view& view = data.buffer_views[index];
        if (view.buffer == nullptr) {
            set_error(error, "glTF buffer view has no buffer");
            return false;
        }
        if (view.offset > view.buffer->size || view.size > view.buffer->size - view.offset) {
            set_error(error, "glTF buffer view exceeds its buffer");
            return false;
        }
    }
    for (cgltf_size index = 0; index < data.accessors_count; ++index) {
        const cgltf_accessor& accessor = data.accessors[index];
        if (accessor.buffer_view == nullptr) {
            continue; // zero-initialised sparse/absent accessor
        }
        const u64 element_size = accessor.stride;
        if (element_size == 0) {
            continue;
        }
        if (accessor.count == 0) {
            continue;
        }
        const u64 last = accessor.offset + element_size * (accessor.count - 1);
        if (last < accessor.offset || last > accessor.buffer_view->size) {
            set_error(error, "glTF accessor exceeds its buffer view");
            return false;
        }
    }
    return true;
}

struct TextureBudget {
    const GltfLimits* limits = nullptr;
    u64 used = 0;
};

[[nodiscard]] const cgltf_accessor* find_accessor(const cgltf_primitive& primitive, cgltf_attribute_type type,
                                                  u32 index) {
    for (cgltf_size attribute_index = 0; attribute_index < primitive.attributes_count; ++attribute_index) {
        const cgltf_attribute& attribute = primitive.attributes[attribute_index];
        if (attribute.type == type && static_cast<u32>(attribute.index) == index) {
            return attribute.data;
        }
    }
    return nullptr;
}

bool read_vec3(const cgltf_accessor* accessor, cgltf_size index, Vec3& output) {
    if (accessor == nullptr) {
        return false;
    }
    cgltf_float values[3] = {};
    if (cgltf_accessor_read_float(accessor, index, values, 3) == 0) {
        return false;
    }
    output = {values[0], values[1], values[2]};
    return true;
}

bool read_vec2(const cgltf_accessor* accessor, cgltf_size index, Vec2& output) {
    if (accessor == nullptr) {
        return false;
    }
    cgltf_float values[2] = {};
    if (cgltf_accessor_read_float(accessor, index, values, 2) == 0) {
        return false;
    }
    output = {values[0], values[1]};
    return true;
}

bool read_vec4(const cgltf_accessor* accessor, cgltf_size index, Vec4& output) {
    if (accessor == nullptr) {
        return false;
    }
    cgltf_float values[4] = {};
    if (cgltf_accessor_read_float(accessor, index, values, 4) == 0) {
        return false;
    }
    output = {values[0], values[1], values[2], values[3]};
    return true;
}

[[nodiscard]] Quat quat_from_rotation(const Mat4& matrix) {
    const f32 trace = matrix.m[0] + matrix.m[5] + matrix.m[10];
    Quat result = Quat::identity();
    if (trace > 0.0f) {
        const f32 scale = std::sqrt(trace + 1.0f) * 2.0f;
        result.w = 0.25f * scale;
        result.x = (matrix.m[6] - matrix.m[9]) / scale;
        result.y = (matrix.m[8] - matrix.m[2]) / scale;
        result.z = (matrix.m[1] - matrix.m[4]) / scale;
    } else if (matrix.m[0] > matrix.m[5] && matrix.m[0] > matrix.m[10]) {
        const f32 scale = std::sqrt(1.0f + matrix.m[0] - matrix.m[5] - matrix.m[10]) * 2.0f;
        result.w = (matrix.m[6] - matrix.m[9]) / scale;
        result.x = 0.25f * scale;
        result.y = (matrix.m[4] + matrix.m[1]) / scale;
        result.z = (matrix.m[8] + matrix.m[2]) / scale;
    } else if (matrix.m[5] > matrix.m[10]) {
        const f32 scale = std::sqrt(1.0f + matrix.m[5] - matrix.m[0] - matrix.m[10]) * 2.0f;
        result.w = (matrix.m[8] - matrix.m[2]) / scale;
        result.x = (matrix.m[4] + matrix.m[1]) / scale;
        result.y = 0.25f * scale;
        result.z = (matrix.m[6] + matrix.m[9]) / scale;
    } else {
        const f32 scale = std::sqrt(1.0f + matrix.m[10] - matrix.m[0] - matrix.m[5]) * 2.0f;
        result.w = (matrix.m[1] - matrix.m[4]) / scale;
        result.x = (matrix.m[8] + matrix.m[2]) / scale;
        result.y = (matrix.m[6] + matrix.m[9]) / scale;
        result.z = 0.25f * scale;
    }
    return result.normalized();
}

[[nodiscard]] Transform node_local_transform(const cgltf_node& node) {
    Transform result = Transform{};
    if (node.has_matrix != 0) {
        Mat4 matrix;
        std::memcpy(matrix.m, node.matrix, sizeof(matrix.m));
        result.position = {matrix.m[12], matrix.m[13], matrix.m[14]};
        const Vec3 column_x{matrix.m[0], matrix.m[1], matrix.m[2]};
        const Vec3 column_y{matrix.m[4], matrix.m[5], matrix.m[6]};
        const Vec3 column_z{matrix.m[8], matrix.m[9], matrix.m[10]};
        result.scale = {length(column_x), length(column_y), length(column_z)};
        Mat4 rotation = Mat4::identity();
        if (result.scale.x > 1.0e-8f) {
            rotation.m[0] = column_x.x / result.scale.x;
            rotation.m[1] = column_x.y / result.scale.x;
            rotation.m[2] = column_x.z / result.scale.x;
        }
        if (result.scale.y > 1.0e-8f) {
            rotation.m[4] = column_y.x / result.scale.y;
            rotation.m[5] = column_y.y / result.scale.y;
            rotation.m[6] = column_y.z / result.scale.y;
        }
        if (result.scale.z > 1.0e-8f) {
            rotation.m[8] = column_z.x / result.scale.z;
            rotation.m[9] = column_z.y / result.scale.z;
            rotation.m[10] = column_z.z / result.scale.z;
        }
        result.rotation = quat_from_rotation(rotation);
        return result;
    }
    if (node.has_translation != 0) {
        result.position = {node.translation[0], node.translation[1], node.translation[2]};
    }
    if (node.has_rotation != 0) {
        result.rotation = Quat{node.rotation[0], node.rotation[1], node.rotation[2], node.rotation[3]}
                              .normalized();
    }
    if (node.has_scale != 0) {
        result.scale = {node.scale[0], node.scale[1], node.scale[2]};
    }
    return result;
}

[[nodiscard]] Mat4 node_world_transform(const cgltf_node& node) {
    cgltf_float world[16] = {};
    cgltf_node_transform_world(&node, world);
    Mat4 result;
    std::memcpy(result.m, world, sizeof(result.m));
    return result;
}

[[nodiscard]] bool matrix_identity(const Mat4& matrix) {
    for (usize index = 0; index < 16; ++index) {
        const f32 expected = (index % 5 == 0) ? 1.0f : 0.0f;
        if (std::fabs(matrix.m[index] - expected) > 1.0e-5f) {
            return false;
        }
    }
    return true;
}

bool load_texture_ref(const cgltf_texture_view& view, const std::filesystem::path& gltf_directory,
                      TextureRef& target, TextureBudget& budget, std::string* error) {
    const cgltf_texture* texture = view.texture;
    if (texture == nullptr || texture->image == nullptr) {
        return true;
    }
    const cgltf_image& image = *texture->image;
    if (image.uri != nullptr) {
        std::filesystem::path resolved;
        if (!resolve_image_uri(gltf_directory, image.uri, resolved, error)) {
            return false;
        }
        std::error_code code;
        const u64 size = std::filesystem::is_regular_file(resolved, code)
                             ? static_cast<u64>(std::filesystem::file_size(resolved, code))
                             : 0;
        if (code) {
            set_error(error, "failed to stat a glTF image");
            return false;
        }
        if (size > budget.limits->max_image_bytes ||
            size > budget.limits->max_total_texture_bytes - budget.used) {
            set_error(error, "glTF image exceeds the texture budget");
            return false;
        }
        budget.used += size;
        target.path = std::move(resolved);
        return true;
    }
    if (image.buffer_view == nullptr) {
        set_error(error, "glTF image has neither a URI nor a buffer view");
        return false;
    }
    const cgltf_buffer_view& source = *image.buffer_view;
    if (source.buffer == nullptr || source.buffer->data == nullptr) {
        set_error(error, "glTF image buffer view has no data");
        return false;
    }
    if (source.offset > source.buffer->size || source.size > source.buffer->size - source.offset) {
        set_error(error, "glTF image buffer view exceeds its buffer");
        return false;
    }
    if (source.size > budget.limits->max_image_bytes ||
        source.size > budget.limits->max_total_texture_bytes - budget.used) {
        set_error(error, "glTF image exceeds the texture budget");
        return false;
    }
    const u8* data = cgltf_buffer_view_data(&source);
    if (data == nullptr) {
        set_error(error, "glTF image buffer view has no readable data");
        return false;
    }
    budget.used += source.size;
    target.bytes.assign(data, data + static_cast<usize>(source.size));
    if (image.mime_type != nullptr) {
        target.mime = image.mime_type;
    }
    return true;
}

bool load_material(const cgltf_material* source, const std::filesystem::path& gltf_directory,
                   Material& target, TextureBudget& budget, std::string* error) {
    if (source == nullptr) {
        return true;
    }

    if (source->has_pbr_metallic_roughness != 0) {
        const cgltf_pbr_metallic_roughness& pbr = source->pbr_metallic_roughness;
        target.base_color = {pbr.base_color_factor[0], pbr.base_color_factor[1], pbr.base_color_factor[2],
                             pbr.base_color_factor[3]};
        target.metallic = pbr.metallic_factor;
        target.roughness = pbr.roughness_factor;
        if (!load_texture_ref(pbr.base_color_texture, gltf_directory, target.base_color_texture, budget,
                              error) ||
            !load_texture_ref(pbr.metallic_roughness_texture, gltf_directory,
                              target.metallic_roughness_texture, budget, error)) {
            return false;
        }
    }

    target.emissive = {source->emissive_factor[0], source->emissive_factor[1],
                       source->emissive_factor[2]};
    if (source->has_emissive_strength != 0) {
        target.emissive_strength = source->emissive_strength.emissive_strength;
    }
    target.normal_scale = source->normal_texture.scale;
    target.occlusion_strength = source->occlusion_texture.scale;
    target.double_sided = source->double_sided != 0;
    target.alpha_cutoff = source->alpha_cutoff;

    switch (source->alpha_mode) {
    case cgltf_alpha_mode_mask:
        target.alpha_mode = AlphaMode::Mask;
        break;
    case cgltf_alpha_mode_blend:
        target.alpha_mode = AlphaMode::Blend;
        break;
    default:
        target.alpha_mode = AlphaMode::Opaque;
        break;
    }

    return load_texture_ref(source->normal_texture, gltf_directory, target.normal_texture, budget, error) &&
           load_texture_ref(source->occlusion_texture, gltf_directory, target.occlusion_texture, budget,
                            error) &&
           load_texture_ref(source->emissive_texture, gltf_directory, target.emissive_texture, budget,
                            error);
}

Vec3 orthogonal_tangent(const Vec3& normal) {
    const Vec3 axis = std::fabs(normal.y) < 0.9f ? Vec3::unit_y() : Vec3::unit_x();
    return normalize(cross(axis, normal));
}

// Derives a per-vertex tangent frame from positions and UVs for primitives without TANGENT.
// This is not MikkTSpace, but it preserves glTF handedness (tangent.w) and is stable for
// authored UVs.
void generate_missing_tangents(std::vector<MeshVertex>& vertices, const std::vector<u32>& indices,
                               const std::vector<bool>& has_tangent) {
    std::vector<Vec3> tangent_sum(vertices.size(), Vec3::zero());
    std::vector<Vec3> bitangent_sum(vertices.size(), Vec3::zero());

    for (usize index = 0; index + 2 < indices.size(); index += 3) {
        const u32 a = indices[index];
        const u32 b = indices[index + 1];
        const u32 c = indices[index + 2];
        if (a >= vertices.size() || b >= vertices.size() || c >= vertices.size()) {
            continue;
        }
        const Vec3 edge1 = vertices[b].position - vertices[a].position;
        const Vec3 edge2 = vertices[c].position - vertices[a].position;
        const Vec2 duv1 = vertices[b].uv - vertices[a].uv;
        const Vec2 duv2 = vertices[c].uv - vertices[a].uv;
        const f32 determinant = duv1.x * duv2.y - duv2.x * duv1.y;
        if (std::fabs(determinant) < 1.0e-12f) {
            continue;
        }
        const f32 inverse = 1.0f / determinant;
        const Vec3 tangent = (edge1 * duv2.y - edge2 * duv1.y) * inverse;
        const Vec3 bitangent = (edge2 * duv1.x - edge1 * duv2.x) * inverse;
        tangent_sum[a] += tangent;
        tangent_sum[b] += tangent;
        tangent_sum[c] += tangent;
        bitangent_sum[a] += bitangent;
        bitangent_sum[b] += bitangent;
        bitangent_sum[c] += bitangent;
    }

    for (usize index = 0; index < vertices.size(); ++index) {
        if (index < has_tangent.size() && has_tangent[index]) {
            continue;
        }
        MeshVertex& vertex = vertices[index];
        const Vec3 normal = length_squared(vertex.normal) > kEpsilon ? normalize(vertex.normal)
                                                                    : Vec3::unit_y();
        Vec3 tangent = tangent_sum[index];
        tangent -= normal * dot(normal, tangent);
        if (length_squared(tangent) < 1.0e-12f) {
            tangent = orthogonal_tangent(normal);
        }
        tangent = normalize(tangent);
        const f32 handedness = dot(cross(normal, tangent), bitangent_sum[index]) < 0.0f ? -1.0f : 1.0f;
        vertex.tangent = Vec4(tangent, handedness);
    }
}

void generate_missing_normals(std::vector<MeshVertex>& vertices, const std::vector<u32>& indices) {
    std::vector<Vec3> accumulation(vertices.size(), Vec3::zero());
    for (usize index = 0; index + 2 < indices.size(); index += 3) {
        const u32 a = indices[index];
        const u32 b = indices[index + 1];
        const u32 c = indices[index + 2];
        if (a >= vertices.size() || b >= vertices.size() || c >= vertices.size()) {
            continue;
        }
        const Vec3 face =
            cross(vertices[b].position - vertices[a].position, vertices[c].position - vertices[a].position);
        accumulation[a] += face;
        accumulation[b] += face;
        accumulation[c] += face;
    }

    for (usize index = 0; index < vertices.size(); ++index) {
        if (length_squared(vertices[index].normal) <= kEpsilon) {
            vertices[index].normal =
                length_squared(accumulation[index]) > 0.0f ? normalize(accumulation[index]) : Vec3::unit_y();
        }
    }
}

// Skin chain construction -----------------------------------------------------

struct SkinChain {
    std::vector<const cgltf_node*> nodes; // parent-first
    std::vector<anim::BoneIndex> node_to_bone;
    anim::BoneIndex root_bone = anim::kInvalidBone;
};

[[nodiscard]] u32 node_name_hash(const cgltf_node& node, usize index) {
    if (node.name != nullptr) {
        return anim::hash_name(node.name);
    }
    return anim::hash_name("node_" + std::to_string(index));
}

[[nodiscard]] bool build_skin_chain(const cgltf_data& data, const cgltf_skin& skin,
                                    SkinChain& chain, anim::Skeleton& skeleton) {
    std::vector<bool> included(data.nodes_count, false);
    const auto add_path = [&](const cgltf_node* node) {
        while (node != nullptr) {
            const usize index = static_cast<usize>(node - data.nodes);
            included[index] = true;
            node = node->parent;
        }
    };
    for (cgltf_size joint = 0; joint < skin.joints_count; ++joint) {
        add_path(skin.joints[joint]);
    }
    if (skin.skeleton != nullptr) {
        add_path(skin.skeleton);
    }

    std::unordered_map<const cgltf_node*, cgltf_size> joint_ordinal;
    joint_ordinal.reserve(skin.joints_count);
    for (cgltf_size joint = 0; joint < skin.joints_count; ++joint) {
        joint_ordinal.emplace(skin.joints[joint], joint);
    }

    struct Entry {
        const cgltf_node* node = nullptr;
        u32 depth = 0;
    };
    std::vector<Entry> entries;
    for (cgltf_size index = 0; index < data.nodes_count; ++index) {
        if (!included[index]) {
            continue;
        }
        const cgltf_node* node = &data.nodes[index];
        u32 depth = 0;
        for (const cgltf_node* parent = node->parent; parent != nullptr; parent = parent->parent) {
            ++depth;
        }
        entries.push_back({node, depth});
    }
    if (entries.empty()) {
        return false;
    }
    std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        if (a.depth != b.depth) {
            return a.depth < b.depth;
        }
        return a.node < b.node;
    });

    usize root_count = 0;
    for (const Entry& entry : entries) {
        if (entry.node->parent == nullptr || !included[static_cast<usize>(entry.node->parent - data.nodes)]) {
            ++root_count;
        }
    }

    const bool synthetic_root = root_count > 1;
    const usize offset = synthetic_root ? 1 : 0;
    chain.nodes.reserve(entries.size());
    chain.node_to_bone.assign(data.nodes_count, anim::kInvalidBone);
    for (usize index = 0; index < entries.size(); ++index) {
        const usize node_index = static_cast<usize>(entries[index].node - data.nodes);
        chain.nodes.push_back(entries[index].node);
        chain.node_to_bone[node_index] = static_cast<anim::BoneIndex>(index + offset);
    }

    std::vector<anim::BoneDesc> descriptions;
    descriptions.reserve(entries.size() + offset);
    if (synthetic_root) {
        anim::BoneDesc root;
        root.name_hash = anim::hash_name("skeleton_root");
        root.name = "skeleton_root";
        root.parent = anim::kInvalidBone;
        root.bind_global = Mat4::identity();
        root.has_bind_global = true;
        descriptions.push_back(root);
    }

    const cgltf_accessor* inverse_bind = skin.inverse_bind_matrices;
    for (usize index = 0; index < entries.size(); ++index) {
        const cgltf_node& node = *entries[index].node;
        anim::BoneDesc description;
        description.name_hash = node_name_hash(node, static_cast<usize>(&node - data.nodes));
        if (node.name != nullptr) {
            description.name = node.name;
        }
        description.bind_local = node_local_transform(node);
        description.parent = anim::kInvalidBone;

        if (node.parent != nullptr) {
            const anim::BoneIndex parent_bone =
                chain.node_to_bone[static_cast<usize>(node.parent - data.nodes)];
            description.parent = parent_bone != anim::kInvalidBone
                                     ? parent_bone
                                     : (synthetic_root ? 0 : anim::kInvalidBone);
        } else if (synthetic_root) {
            description.parent = 0;
        }

        Mat4 global = node_world_transform(node);
        const auto ordinal = joint_ordinal.find(&node);
        if (ordinal != joint_ordinal.end() && inverse_bind != nullptr &&
            ordinal->second < static_cast<cgltf_size>(inverse_bind->count)) {
            cgltf_float values[16] = {};
            if (cgltf_accessor_read_float(inverse_bind, ordinal->second, values, 16) != 0) {
                Mat4 inverse;
                std::memcpy(inverse.m, values, sizeof(inverse.m));
                global = inverse.inverse();
            }
        }
        description.bind_global = global;
        description.has_bind_global = true;
        descriptions.push_back(description);
    }

    if (!skeleton.build(descriptions)) {
        return false;
    }

    // Root bone for root-motion extraction: the skin's declared skeleton when
    // present, otherwise the first joint that has no included parent.
    anim::BoneIndex root_bone = anim::kInvalidBone;
    if (skin.skeleton != nullptr) {
        root_bone = chain.node_to_bone[static_cast<usize>(skin.skeleton - data.nodes)];
    }
    if (root_bone == anim::kInvalidBone && skin.joints_count > 0) {
        for (cgltf_size joint = 0; joint < skin.joints_count; ++joint) {
            const cgltf_node* node = skin.joints[joint];
            if (node == nullptr) {
                continue;
            }
            const bool parent_included =
                node->parent != nullptr &&
                chain.node_to_bone[static_cast<usize>(node->parent - data.nodes)] != anim::kInvalidBone;
            if (!parent_included) {
                root_bone = chain.node_to_bone[static_cast<usize>(node - data.nodes)];
                break;
            }
        }
    }
    if (root_bone == anim::kInvalidBone && synthetic_root) {
        root_bone = 0;
    }
    chain.root_bone = root_bone;
    return true;
}

void decode_weights(const cgltf_accessor* joints_accessor, const cgltf_accessor* weights_accessor,
                    cgltf_size vertex_index, const cgltf_data& data, const cgltf_skin& skin,
                    const SkinChain& chain, Vec4& joints, Vec4& weights) {
    joints = Vec4{0.0f, 0.0f, 0.0f, 0.0f};
    weights = Vec4{0.0f, 0.0f, 0.0f, 0.0f};
    if (joints_accessor == nullptr || weights_accessor == nullptr) {
        weights = Vec4{1.0f, 0.0f, 0.0f, 0.0f};
        return;
    }

    cgltf_float joint_values[4] = {};
    cgltf_float weight_values[4] = {};
    if (cgltf_accessor_read_float(joints_accessor, vertex_index, joint_values, 4) == 0 ||
        cgltf_accessor_read_float(weights_accessor, vertex_index, weight_values, 4) == 0) {
        weights = Vec4{1.0f, 0.0f, 0.0f, 0.0f};
        return;
    }

    struct Influence {
        anim::BoneIndex bone = 0;
        f32 weight = 0.0f;
    };
    Influence influences[4];
    usize count = 0;
    for (usize influence = 0; influence < 4; ++influence) {
        f32 weight = weight_values[influence];
        if (!std::isfinite(weight) || weight <= kWeightThreshold) {
            continue;
        }
        // llround is undefined for NaN/Inf, and a huge finite value is not a
        // usable joint ordinal either.
        if (!std::isfinite(joint_values[influence]) ||
            std::fabs(joint_values[influence]) > static_cast<f32>(skin.joints_count)) {
            continue;
        }
        const i64 joint = static_cast<i64>(std::llround(joint_values[influence]));
        if (joint < 0 || joint >= static_cast<i64>(skin.joints_count)) {
            continue;
        }
        const cgltf_node* node = skin.joints[joint];
        if (node == nullptr) {
            continue;
        }
        const anim::BoneIndex bone =
            chain.node_to_bone[static_cast<usize>(node - data.nodes)];
        if (bone == anim::kInvalidBone) {
            continue;
        }
        influences[count++] = {bone, weight};
    }

    // Descending weight, matching FBoneWeights' cull/sort policy.
    for (usize i = 0; i < count; ++i) {
        for (usize j = i + 1; j < count; ++j) {
            if (influences[j].weight > influences[i].weight) {
                std::swap(influences[i], influences[j]);
            }
        }
    }

    f32 sum = 0.0f;
    for (usize i = 0; i < count; ++i) {
        sum += influences[i].weight;
    }
    if (sum <= kWeightThreshold) {
        weights = Vec4{1.0f, 0.0f, 0.0f, 0.0f};
        return;
    }

    f32 joint_array[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    f32 weight_array[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    for (usize i = 0; i < count; ++i) {
        joint_array[i] = static_cast<f32>(influences[i].bone);
        weight_array[i] = influences[i].weight / sum;
    }
    if (count == 0) {
        weight_array[0] = 1.0f;
    }
    joints = Vec4{joint_array[0], joint_array[1], joint_array[2], joint_array[3]};
    weights = Vec4{weight_array[0], weight_array[1], weight_array[2], weight_array[3]};
}

[[nodiscard]] bool name_is_looping(std::string_view name) {
    std::string lowered;
    lowered.reserve(name.size());
    for (const char character : name) {
        lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    const auto contains = [&](std::string_view needle) {
        return lowered.find(needle) != std::string::npos;
    };
    return name.empty() || contains("loop") || contains("cycle") || contains("idle") ||
           contains("walk") || contains("run");
}

bool load_animations(const cgltf_data& data, const SkinChain& chain, Model& model,
                     const GltfLimits& limits, std::string* error) {
    for (cgltf_size animation_index = 0; animation_index < data.animations_count; ++animation_index) {
        const cgltf_animation& source = data.animations[animation_index];
        anim::Clip clip;
        clip.name = source.name != nullptr ? source.name : ("clip_" + std::to_string(animation_index));
        clip.loop = name_is_looping(clip.name);
        clip.root_bone = chain.root_bone;

        for (cgltf_size channel_index = 0; channel_index < source.channels_count; ++channel_index) {
            const cgltf_animation_channel& channel = source.channels[channel_index];
            if (channel.target_node == nullptr || channel.sampler == nullptr) {
                continue;
            }
            if (channel.target_path != cgltf_animation_path_type_translation &&
                channel.target_path != cgltf_animation_path_type_rotation &&
                channel.target_path != cgltf_animation_path_type_scale) {
                continue;
            }
            const anim::BoneIndex bone =
                chain.node_to_bone[static_cast<usize>(channel.target_node - data.nodes)];
            if (bone == anim::kInvalidBone) {
                continue;
            }

            const cgltf_animation_sampler& sampler = *channel.sampler;
            if (sampler.input == nullptr || sampler.output == nullptr) {
                continue;
            }
            if (sampler.input->count > limits.max_animation_keys ||
                sampler.output->count > limits.max_animation_keys) {
                set_error(error, "glTF animation exceeds the key budget");
                return false;
            }

            anim::Track track;
            track.bone = bone;
            switch (channel.target_path) {
            case cgltf_animation_path_type_translation:
                track.path = anim::TrackPath::Translation;
                break;
            case cgltf_animation_path_type_rotation:
                track.path = anim::TrackPath::Rotation;
                break;
            default:
                track.path = anim::TrackPath::Scale;
                break;
            }
            switch (sampler.interpolation) {
            case cgltf_interpolation_type_step:
                track.interpolation = anim::Interpolation::Step;
                break;
            case cgltf_interpolation_type_cubic_spline:
                track.interpolation = anim::Interpolation::Cubic;
                break;
            default:
                track.interpolation = anim::Interpolation::Linear;
                break;
            }

            track.times.resize(static_cast<usize>(sampler.input->count));
            for (usize index = 0; index < track.times.size(); ++index) {
                cgltf_float time = 0.0f;
                if (cgltf_accessor_read_float(sampler.input, index, &time, 1) != 0) {
                    if (!std::isfinite(time)) {
                        set_error(error, "glTF animation contains a non-finite time");
                        return false;
                    }
                    track.times[index] = time;
                }
            }

            track.values.resize(static_cast<usize>(sampler.output->count));
            for (usize index = 0; index < track.values.size(); ++index) {
                if (track.path == anim::TrackPath::Rotation) {
                    Vec4 value;
                    if (read_vec4(sampler.output, index, value)) {
                        track.values[index] = value;
                    }
                } else {
                    Vec3 value;
                    if (read_vec3(sampler.output, index, value)) {
                        track.values[index] = {value.x, value.y, value.z, 0.0f};
                    }
                }
                const Vec4& value = track.values[index];
                if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z) ||
                    !std::isfinite(value.w)) {
                    set_error(error, "glTF animation contains a non-finite value");
                    return false;
                }
            }

            if (track.times.empty() || track.values.empty()) {
                continue;
            }
            clip.duration = std::max(clip.duration, track.times.back());
            clip.tracks.push_back(std::move(track));
        }

        if (!clip.tracks.empty()) {
            model.animations.push_back(std::move(clip));
        }
    }
    return true;
}

void bake_node_transform(std::vector<MeshVertex>& vertices, const Mat4& transform) {
    if (matrix_identity(transform)) {
        return;
    }
    const Mat4 normal_transform = transform.inverse().transposed();
    for (MeshVertex& vertex : vertices) {
        vertex.position = transform.transform_point(vertex.position);
        vertex.normal = normalize(normal_transform.transform_direction(vertex.normal));
        vertex.tangent = Vec4(normalize(normal_transform.transform_direction(vertex.tangent.xyz())),
                              vertex.tangent.w);
    }
}

[[nodiscard]] const cgltf_accessor* find_target_accessor(const cgltf_morph_target& target,
                                                         cgltf_attribute_type type) {
    for (cgltf_size index = 0; index < target.attributes_count; ++index) {
        if (target.attributes[index].type == type && target.attributes[index].index == 0) {
            return target.attributes[index].data;
        }
    }
    return nullptr;
}

void bake_morph_transform(anim::MorphSet& morphs, const Mat4& transform) {
    if (matrix_identity(transform)) {
        return;
    }
    const Mat4 normal_transform = transform.inverse().transposed();
    for (anim::MorphTarget& target : morphs.targets) {
        for (anim::MorphDelta& delta : target.deltas) {
            delta.position = transform.transform_direction(delta.position);
            delta.normal = normal_transform.transform_direction(delta.normal);
            delta.tangent = normal_transform.transform_direction(delta.tangent);
        }
    }
}

bool build_model(cgltf_data& data, const std::filesystem::path& gltf_directory, Model& model,
                 const GltfLimits& limits, std::string* error) {
    Model built;
    const cgltf_node* mesh_node = nullptr;
    const cgltf_mesh* gltf_mesh = nullptr;
    for (cgltf_size node_index = 0; node_index < data.nodes_count; ++node_index) {
        if (data.nodes[node_index].mesh != nullptr) {
            mesh_node = &data.nodes[node_index];
            gltf_mesh = mesh_node->mesh;
            break;
        }
    }
    if (gltf_mesh == nullptr && data.meshes_count > 0) {
        gltf_mesh = &data.meshes[0];
    }
    if (gltf_mesh == nullptr) {
        set_error(error, "glTF contains no mesh");
        return false;
    }

    const cgltf_skin* skin = mesh_node != nullptr ? mesh_node->skin : nullptr;
    built.skinned = skin != nullptr;
    SkinChain chain;
    chain.node_to_bone.assign(data.nodes_count, anim::kInvalidBone);
    if (skin != nullptr) {
        if (!build_skin_chain(data, *skin, chain, built.skeleton)) {
            set_error(error, "glTF skin has an invalid bone hierarchy");
            return false;
        }
        for (usize index = 0; index < chain.nodes.size(); ++index) {
            NodeBinding binding;
            binding.node_index = static_cast<u32>(chain.nodes[index] - data.nodes);
            binding.name_hash = node_name_hash(data.nodes[binding.node_index], binding.node_index);
            binding.bone = chain.node_to_bone[binding.node_index];
            built.nodes.push_back(binding);
        }
    } else if (mesh_node != nullptr) {
        cgltf_float world[16] = {};
        cgltf_node_transform_world(mesh_node, world);
        std::memcpy(built.transform.m, world, sizeof(world));
    }

    TextureBudget texture_budget{&limits, 0};
    built.materials.resize(data.materials_count);
    for (cgltf_size material_index = 0; material_index < data.materials_count; ++material_index) {
        if (!load_material(&data.materials[material_index], gltf_directory,
                           built.materials[material_index], texture_budget, error)) {
            return false;
        }
    }

    u64 vertex_bytes = 0;
    u64 index_bytes = 0;
    std::vector<bool> has_tangent;
    std::vector<u32> primitive_base_vertices;
    std::vector<u32> primitive_vertex_counts;
    std::vector<const cgltf_primitive*> primitive_refs;
    for (cgltf_size primitive_index = 0; primitive_index < gltf_mesh->primitives_count; ++primitive_index) {
        const cgltf_primitive& primitive = gltf_mesh->primitives[primitive_index];
        if (primitive.type != cgltf_primitive_type_triangles) {
            continue;
        }

        const cgltf_accessor* positions = find_accessor(primitive, cgltf_attribute_type_position, 0);
        if (positions == nullptr || positions->count == 0) {
            continue;
        }

        const cgltf_accessor* normals = find_accessor(primitive, cgltf_attribute_type_normal, 0);
        const cgltf_accessor* texcoords = find_accessor(primitive, cgltf_attribute_type_texcoord, 0);
        const cgltf_accessor* tangents = find_accessor(primitive, cgltf_attribute_type_tangent, 0);
        const cgltf_accessor* joints = find_accessor(primitive, cgltf_attribute_type_joints, 0);
        const cgltf_accessor* weights = find_accessor(primitive, cgltf_attribute_type_weights, 0);

        u32 material_index = 0;
        if (primitive.material != nullptr) {
            material_index = static_cast<u32>(primitive.material - data.materials);
        } else {
            material_index = static_cast<u32>(built.materials.size());
            built.materials.emplace_back();
        }
        if (material_index >= built.materials.size()) {
            built.materials.resize(static_cast<usize>(material_index) + 1);
        }

        const cgltf_size vertex_count = positions->count;
        constexpr u64 vertex_size = sizeof(MeshVertex);
        if (vertex_bytes > limits.max_vertex_bytes ||
            vertex_count > (limits.max_vertex_bytes - vertex_bytes) / vertex_size) {
            set_error(error, "glTF vertex data exceeds the vertex budget");
            return false;
        }
        vertex_bytes += static_cast<u64>(vertex_count) * vertex_size;
        if (vertex_count > std::numeric_limits<u32>::max() ||
            built.vertices.size() > std::numeric_limits<u32>::max() - vertex_count) {
            set_error(error, "glTF has too many vertices for 32-bit indices");
            return false;
        }

        const u32 base_vertex = static_cast<u32>(built.vertices.size());
        primitive_base_vertices.push_back(base_vertex);
        primitive_vertex_counts.push_back(static_cast<u32>(vertex_count));
        primitive_refs.push_back(&primitive);
        for (cgltf_size vertex_index = 0; vertex_index < vertex_count; ++vertex_index) {
            MeshVertex vertex;
            if (!read_vec3(positions, vertex_index, vertex.position)) {
                set_error(error, "failed to read a POSITION accessor");
                return false;
            }
            read_vec3(normals, vertex_index, vertex.normal);
            read_vec2(texcoords, vertex_index, vertex.uv);
            const bool has_explicit_tangent = read_vec4(tangents, vertex_index, vertex.tangent);
            has_tangent.push_back(has_explicit_tangent);
            if (skin != nullptr) {
                decode_weights(joints, weights, vertex_index, data, *skin, chain, vertex.joints,
                               vertex.weights);
            }
            built.vertices.push_back(vertex);
        }

        const cgltf_size index_count =
            primitive.indices != nullptr ? primitive.indices->count : vertex_count;
        if (index_bytes > limits.max_index_bytes ||
            index_count > (limits.max_index_bytes - index_bytes) / sizeof(u32)) {
            set_error(error, "glTF index data exceeds the index budget");
            return false;
        }
        index_bytes += static_cast<u64>(index_count) * sizeof(u32);
        if (index_count > std::numeric_limits<u32>::max() ||
            built.indices.size() > std::numeric_limits<u32>::max() - index_count) {
            set_error(error, "glTF has too many indices for 32-bit offsets");
            return false;
        }

        Submesh submesh;
        submesh.first_index = static_cast<u32>(built.indices.size());
        submesh.material_index = material_index;
        submesh.index_count = static_cast<u32>(index_count);
        built.indices.reserve(built.indices.size() + static_cast<usize>(index_count));
        if (primitive.indices != nullptr) {
            for (cgltf_size index = 0; index < index_count; ++index) {
                const cgltf_size local = cgltf_accessor_read_index(primitive.indices, index);
                if (local >= vertex_count) {
                    set_error(error, "glTF index is out of range");
                    return false;
                }
                built.indices.push_back(base_vertex + static_cast<u32>(local));
            }
        } else {
            for (cgltf_size index = 0; index < vertex_count; ++index) {
                built.indices.push_back(base_vertex + static_cast<u32>(index));
            }
        }

        built.submeshes.push_back(submesh);
    }

    // glTF morph targets are per primitive. Concatenate them into one model-space
    // delta array so a runtime weight applies to the whole combined mesh.
    const cgltf_size morph_target_count =
        gltf_mesh->primitives_count > 0 ? gltf_mesh->primitives[0].targets_count : 0;
    if (morph_target_count > 0) {
        if (morph_target_count > limits.max_morph_targets) {
            set_error(error, "glTF morph target count exceeds the configured limit");
            return false;
        }
        const u64 morph_bytes = static_cast<u64>(morph_target_count) *
                                static_cast<u64>(built.vertices.size()) *
                                static_cast<u64>(sizeof(anim::MorphDelta));
        if (morph_bytes > limits.max_morph_bytes) {
            set_error(error, "glTF morph delta data exceeds the byte budget");
            return false;
        }

        built.morphs.vertex_count = built.vertices.size();
        built.morphs.targets.reserve(static_cast<usize>(morph_target_count));
        for (cgltf_size target_index = 0; target_index < morph_target_count; ++target_index) {
            anim::MorphTarget target;
            if (gltf_mesh->target_names != nullptr &&
                target_index < gltf_mesh->target_names_count &&
                gltf_mesh->target_names[target_index] != nullptr &&
                gltf_mesh->target_names[target_index][0] != '\0') {
                target.name = gltf_mesh->target_names[target_index];
            } else {
                target.name = "morph_" + std::to_string(target_index);
            }
            target.name_hash = anim::hash_name(target.name);
            target.vertex_offset = 0;
            target.deltas.assign(built.vertices.size(), anim::MorphDelta{});

            for (usize primitive_slot = 0; primitive_slot < primitive_base_vertices.size();
                 ++primitive_slot) {
                const cgltf_primitive& primitive = *primitive_refs[primitive_slot];
                if (target_index >= primitive.targets_count) {
                    continue;
                }
                const cgltf_morph_target& morph_target = primitive.targets[target_index];
                const cgltf_accessor* position_delta =
                    find_target_accessor(morph_target, cgltf_attribute_type_position);
                const cgltf_accessor* normal_delta =
                    find_target_accessor(morph_target, cgltf_attribute_type_normal);
                const cgltf_accessor* tangent_delta =
                    find_target_accessor(morph_target, cgltf_attribute_type_tangent);
                const u32 base_vertex = primitive_base_vertices[primitive_slot];
                const u32 vertex_count = primitive_vertex_counts[primitive_slot];
                for (u32 vertex_index = 0; vertex_index < vertex_count; ++vertex_index) {
                    anim::MorphDelta delta;
                    if (position_delta != nullptr &&
                        !read_vec3(position_delta, vertex_index, delta.position)) {
                        set_error(error, "failed to read a morph POSITION accessor");
                        return false;
                    }
                    read_vec3(normal_delta, vertex_index, delta.normal);
                    read_vec3(tangent_delta, vertex_index, delta.tangent);
                    target.deltas[base_vertex + vertex_index] = delta;
                }
            }
            built.morphs.targets.push_back(std::move(target));
        }

        const cgltf_float* default_weights = nullptr;
        cgltf_size default_weight_count = 0;
        if (mesh_node != nullptr && mesh_node->weights != nullptr &&
            mesh_node->weights_count > 0) {
            default_weights = mesh_node->weights;
            default_weight_count = mesh_node->weights_count;
        } else if (gltf_mesh->weights != nullptr && gltf_mesh->weights_count > 0) {
            default_weights = gltf_mesh->weights;
            default_weight_count = gltf_mesh->weights_count;
        }
        built.morph_weights.assign(static_cast<usize>(morph_target_count), 0.0f);
        if (default_weights != nullptr) {
            const usize copy_count =
                std::min(static_cast<usize>(default_weight_count), built.morph_weights.size());
            for (usize index = 0; index < copy_count; ++index) {
                const float weight = default_weights[index];
                built.morph_weights[index] = std::isfinite(weight) ? std::min(std::max(weight, 0.0f), 1.0f)
                                                                   : 0.0f;
            }
        }

        std::string morph_error;
        if (!anim::validate_morph_set(built.morphs, &morph_error)) {
            set_error(error, "invalid glTF morph targets: " + morph_error);
            return false;
        }
    }

    if (built.skinned && mesh_node != nullptr) {
        // glTF ignores the mesh node transform for skinned primitives. Bake it
        // once so authored vertices share the model space of the joint globals.
        bake_node_transform(built.vertices, node_world_transform(*mesh_node));
        if (!built.morphs.empty()) {
            bake_morph_transform(built.morphs, node_world_transform(*mesh_node));
        }
        built.transform = Mat4::identity();
    }

    if (skin != nullptr && !load_animations(data, chain, built, limits, error)) {
        return false;
    }

    if (!built.valid()) {
        set_error(error, "glTF has no usable triangle geometry");
        return false;
    }

    generate_missing_normals(built.vertices, built.indices);
    generate_missing_tangents(built.vertices, built.indices, has_tangent);
    model = std::move(built);
    return true;
}

} // namespace

bool load_gltf(const std::filesystem::path& path, Model& model, std::string* error,
               const GltfLimits& limits) {
    model = Model{};

    cgltf_options options{};
    cgltf_data* data = nullptr;
    cgltf_result result = cgltf_parse_file(&options, path.string().c_str(), &data);
    if (result != cgltf_result_success) {
        set_error(error, "cgltf_parse_file failed with result " + std::to_string(static_cast<int>(result)));
        return false;
    }

    result = cgltf_load_buffers(&options, data, path.string().c_str());
    if (result != cgltf_result_success) {
        set_error(error, "cgltf_load_buffers failed with result " + std::to_string(static_cast<int>(result)));
        cgltf_free(data);
        return false;
    }

    result = cgltf_validate(data);
    if (result != cgltf_result_success) {
        set_error(error, "cgltf_validate failed with result " + std::to_string(static_cast<int>(result)));
        cgltf_free(data);
        return false;
    }
    if (data->nodes_count > limits.max_nodes) {
        set_error(error, "glTF exceeds the node budget");
        cgltf_free(data);
        return false;
    }

    const bool ok = validate_accessors_and_views(*data, error) &&
                    validate_node_graph(*data, limits.max_node_depth, error) &&
                    build_model(*data, path.parent_path(), model, limits, error);
    cgltf_free(data);
    return ok;
}

bool load_gltf_memory(std::span<const u8> bytes, Model& model, std::string* error,
                      const GltfLimits& limits) {
    model = Model{};
    if (bytes.empty()) {
        set_error(error, "glTF image is empty");
        return false;
    }

    cgltf_options options{};
    cgltf_data* data = nullptr;
    cgltf_result result = cgltf_parse(&options, bytes.data(), bytes.size(), &data);
    if (result != cgltf_result_success) {
        set_error(error, "cgltf_parse failed with result " + std::to_string(static_cast<int>(result)));
        return false;
    }

    result = cgltf_load_buffers(&options, data, nullptr);
    if (result != cgltf_result_success) {
        set_error(error, "cgltf_load_buffers failed with result " + std::to_string(static_cast<int>(result)));
        cgltf_free(data);
        return false;
    }

    result = cgltf_validate(data);
    if (result != cgltf_result_success) {
        set_error(error, "cgltf_validate failed with result " + std::to_string(static_cast<int>(result)));
        cgltf_free(data);
        return false;
    }
    if (data->nodes_count > limits.max_nodes) {
        set_error(error, "glTF exceeds the node budget");
        cgltf_free(data);
        return false;
    }

    const bool ok = validate_accessors_and_views(*data, error) &&
                    validate_node_graph(*data, limits.max_node_depth, error) &&
                    build_model(*data, std::filesystem::path{}, model, limits, error);
    cgltf_free(data);
    return ok;
}

} // namespace whale::asset
