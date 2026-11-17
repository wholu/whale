#include "whale/ai/BehaviorTree.h"
#include "whale/core/FormatMagic.h"
#include <array>

#include <bit>
#include <cstring>
#include <span>
#include <string>
#include <vector>

namespace whale::ai {

namespace {

constexpr u32 kTreeFormatVersion = 1;
constexpr std::array<u8, 4> kTreeMagic = format::magic_bytes<4>(format::kBehaviorTree);
constexpr u32 kMaxSerializedString = 1u << 20;

class Writer {
public:
    void write_u8(u8 value) { data_.push_back(value); }

    void write_u32(u32 value) {
        data_.push_back(static_cast<u8>(value));
        data_.push_back(static_cast<u8>(value >> 8));
        data_.push_back(static_cast<u8>(value >> 16));
        data_.push_back(static_cast<u8>(value >> 24));
    }

    void write_u64(u64 value) {
        write_u32(static_cast<u32>(value));
        write_u32(static_cast<u32>(value >> 32));
    }

    void write_f32(f32 value) { write_u32(std::bit_cast<u32>(value)); }

    void write_vec3(const Vec3& value) {
        write_f32(value.x);
        write_f32(value.y);
        write_f32(value.z);
    }

    void write_string(const std::string& value) {
        write_u32(static_cast<u32>(value.size()));
        data_.insert(data_.end(), value.begin(), value.end());
    }

    void write_value(const BlackboardValue& value) {
        write_u8(static_cast<u8>(value.type));
        write_u8(value.bool_value ? 1u : 0u);
        write_u64(static_cast<u64>(value.int_value));
        write_f32(value.float_value);
        write_vec3(value.vec3_value);
        write_u64(value.entity_value);
        write_string(value.string_value);
    }

    [[nodiscard]] std::vector<u8>& data() noexcept { return data_; }

private:
    std::vector<u8> data_;
};

class Reader {
public:
    explicit Reader(std::span<const u8> data) : data_(data) {}

    [[nodiscard]] usize remaining() const noexcept { return data_.size() - offset_; }

    bool read_u8(u8& value) {
        if (remaining() < 1) {
            return false;
        }
        value = data_[offset_++];
        return true;
    }

    bool read_u32(u32& value) {
        if (remaining() < 4) {
            return false;
        }
        value = static_cast<u32>(data_[offset_]) | (static_cast<u32>(data_[offset_ + 1]) << 8) |
                (static_cast<u32>(data_[offset_ + 2]) << 16) |
                (static_cast<u32>(data_[offset_ + 3]) << 24);
        offset_ += 4;
        return true;
    }

    bool read_u64(u64& value) {
        u32 low = 0;
        u32 high = 0;
        if (!read_u32(low) || !read_u32(high)) {
            return false;
        }
        value = static_cast<u64>(low) | (static_cast<u64>(high) << 32);
        return true;
    }

    bool read_f32(f32& value) {
        u32 bits = 0;
        if (!read_u32(bits)) {
            return false;
        }
        value = std::bit_cast<f32>(bits);
        return true;
    }

    bool read_vec3(Vec3& value) {
        return read_f32(value.x) && read_f32(value.y) && read_f32(value.z);
    }

    bool read_string(std::string& value) {
        u32 length = 0;
        if (!read_u32(length) || length > kMaxSerializedString || length > remaining()) {
            return false;
        }
        value.assign(reinterpret_cast<const char*>(data_.data() + offset_), length);
        offset_ += length;
        return true;
    }

    bool read_value(BlackboardValue& value) {
        u8 type = 0;
        u8 boolean = 0;
        u64 integer = 0;
        if (!read_u8(type) || type > static_cast<u8>(BlackboardKeyType::String) ||
            !read_u8(boolean) || !read_u64(integer) || !read_f32(value.float_value) ||
            !read_vec3(value.vec3_value) || !read_u64(value.entity_value) ||
            !read_string(value.string_value)) {
            return false;
        }
        value.type = static_cast<BlackboardKeyType>(type);
        value.bool_value = boolean != 0;
        value.int_value = static_cast<i64>(integer);
        return true;
    }

    [[nodiscard]] std::span<const u8> rest() const noexcept { return data_.subspan(offset_); }

private:
    std::span<const u8> data_;
    usize offset_ = 0;
};

[[nodiscard]] u32 fnv1a(std::span<const u8> bytes) noexcept {
    u32 hash = 2166136261u;
    for (u8 byte : bytes) {
        hash ^= byte;
        hash *= 16777619u;
    }
    return hash;
}

[[nodiscard]] TreeValidationError format_error(const char* message) {
    return TreeValidationError{message, kInvalidNodeId};
}

} // namespace

Array<u8> BehaviorTree::serialize() const {
    Writer writer;
    for (u8 byte : kTreeMagic) {
        writer.write_u8(static_cast<u8>(byte));
    }
    writer.write_u32(kTreeFormatVersion);
    writer.write_u32(static_cast<u32>(nodes_.size()));
    writer.write_u32(root_);

    writer.write_u32(static_cast<u32>(blackboard_.size()));
    for (const BlackboardKey& key : blackboard_.keys()) {
        writer.write_string(key.name);
        writer.write_u8(static_cast<u8>(key.type));
        writer.write_value(key.default_value);
    }

    for (const BtNode& node : nodes_) {
        writer.write_u8(static_cast<u8>(node.type));
        writer.write_string(node.name);
        writer.write_u32(static_cast<u32>(node.children.size()));
        for (NodeId child : node.children) {
            writer.write_u32(child);
        }
        writer.write_u32(static_cast<u32>(node.services.size()));
        for (NodeId service : node.services) {
            writer.write_u32(service);
        }
        writer.write_u8(static_cast<u8>(node.composite));
        writer.write_u8(static_cast<u8>(node.parallel));

        writer.write_u8(static_cast<u8>(node.task.type));
        writer.write_vec3(node.task.target);
        writer.write_u8(node.task.target_from_key ? 1u : 0u);
        writer.write_string(node.task.target_key);
        writer.write_f32(node.task.tolerance);
        writer.write_f32(node.task.move_speed);
        writer.write_f32(node.task.duration);
        writer.write_string(node.task.animation);
        writer.write_string(node.task.key);
        writer.write_value(node.task.value);

        writer.write_u8(static_cast<u8>(node.decorator.type));
        writer.write_string(node.decorator.condition.key);
        writer.write_u8(static_cast<u8>(node.decorator.condition.op));
        writer.write_value(node.decorator.condition.value);
        writer.write_f32(node.decorator.cooldown);
        writer.write_u32(node.decorator.loops);
        writer.write_u8(node.decorator.abort_on_condition_failure ? 1u : 0u);

        writer.write_u8(static_cast<u8>(node.service.type));
        writer.write_string(node.service.key);
        writer.write_value(node.service.value);
        writer.write_f32(node.service.interval);
    }

    const u32 checksum = fnv1a(writer.data());
    writer.write_u32(checksum);

    const std::vector<u8>& bytes = writer.data();
    Array<u8> result;
    result.reserve(bytes.size());
    for (u8 byte : bytes) {
        result.push_back(byte);
    }
    return result;
}

std::expected<BehaviorTree, TreeValidationError>
BehaviorTree::deserialize(std::span<const u8> bytes) {
    if (bytes.size() < 8 + 4) {
        return std::unexpected(format_error("serialized tree is too small"));
    }
    const u32 stored_checksum =
        static_cast<u32>(bytes[bytes.size() - 4]) |
        (static_cast<u32>(bytes[bytes.size() - 3]) << 8) |
        (static_cast<u32>(bytes[bytes.size() - 2]) << 16) |
        (static_cast<u32>(bytes[bytes.size() - 1]) << 24);
    if (fnv1a(bytes.first(bytes.size() - 4)) != stored_checksum) {
        return std::unexpected(format_error("serialized tree checksum mismatch"));
    }

    Reader reader(bytes.first(bytes.size() - 4));
    u8 magic[4]{};
    for (u8& byte : magic) {
        if (!reader.read_u8(byte)) {
            return std::unexpected(format_error("serialized tree is truncated"));
        }
    }
    if (std::memcmp(magic, kTreeMagic.data(), kTreeMagic.size()) != 0) {
        return std::unexpected(format_error("serialized tree has a bad magic"));
    }

    u32 version = 0;
    u32 node_count = 0;
    u32 root = 0;
    if (!reader.read_u32(version) || version != kTreeFormatVersion ||
        !reader.read_u32(node_count) || node_count == 0 || node_count > kMaxTreeNodes ||
        !reader.read_u32(root)) {
        return std::unexpected(format_error("serialized tree header is invalid"));
    }

    TreeBuilder builder;
    u32 key_count = 0;
    if (!reader.read_u32(key_count) || key_count > kMaxTreeNodes) {
        return std::unexpected(format_error("serialized blackboard is invalid"));
    }
    std::vector<std::string> key_names;
    key_names.reserve(key_count);
    for (u32 index = 0; index < key_count; ++index) {
        std::string name;
        u8 type = 0;
        BlackboardValue default_value;
        if (!reader.read_string(name) || name.empty() ||
            !reader.read_u8(type) || type > static_cast<u8>(BlackboardKeyType::String) ||
            !reader.read_value(default_value)) {
            return std::unexpected(format_error("serialized blackboard key is invalid"));
        }
        for (const std::string& existing : key_names) {
            if (existing == name) {
                return std::unexpected(format_error("serialized blackboard has duplicate keys"));
            }
        }
        if (default_value.type != static_cast<BlackboardKeyType>(type)) {
            return std::unexpected(format_error("serialized blackboard default type mismatch"));
        }
        key_names.push_back(name);
        builder.add_blackboard_key(std::move(name), static_cast<BlackboardKeyType>(type),
                                   std::move(default_value));
    }

    for (u32 index = 0; index < node_count; ++index) {
        BtNode node;
        u8 type = 0;
        if (!reader.read_u8(type) || type > static_cast<u8>(NodeType::Service) ||
            !reader.read_string(node.name)) {
            return std::unexpected(format_error("serialized node header is invalid"));
        }
        node.type = static_cast<NodeType>(type);

        u32 child_count = 0;
        if (!reader.read_u32(child_count) || child_count > kMaxTreeNodes) {
            return std::unexpected(format_error("serialized node child list is invalid"));
        }
        for (u32 child = 0; child < child_count; ++child) {
            NodeId id = 0;
            if (!reader.read_u32(id)) {
                return std::unexpected(format_error("serialized node child list is truncated"));
            }
            node.children.push_back(id);
        }

        u32 service_count = 0;
        if (!reader.read_u32(service_count) || service_count > kMaxTreeNodes) {
            return std::unexpected(format_error("serialized node service list is invalid"));
        }
        for (u32 service = 0; service < service_count; ++service) {
            NodeId id = 0;
            if (!reader.read_u32(id)) {
                return std::unexpected(format_error("serialized node service list is truncated"));
            }
            node.services.push_back(id);
        }

        u8 composite = 0;
        u8 parallel = 0;
        if (!reader.read_u8(composite) || composite > static_cast<u8>(CompositeType::Parallel) ||
            !reader.read_u8(parallel) || parallel > static_cast<u8>(ParallelPolicy::RequireOne)) {
            return std::unexpected(format_error("serialized node composite data is invalid"));
        }
        node.composite = static_cast<CompositeType>(composite);
        node.parallel = static_cast<ParallelPolicy>(parallel);

        u8 task_type = 0;
        u8 target_from_key = 0;
        if (!reader.read_u8(task_type) || task_type > static_cast<u8>(TaskType::SetBlackboard) ||
            !reader.read_vec3(node.task.target) || !reader.read_u8(target_from_key) ||
            !reader.read_string(node.task.target_key) || !reader.read_f32(node.task.tolerance) ||
            !reader.read_f32(node.task.move_speed) || !reader.read_f32(node.task.duration) ||
            !reader.read_string(node.task.animation) || !reader.read_string(node.task.key) ||
            !reader.read_value(node.task.value)) {
            return std::unexpected(format_error("serialized task data is invalid"));
        }
        node.task.type = static_cast<TaskType>(task_type);
        node.task.target_from_key = target_from_key != 0;

        u8 decorator_type = 0;
        u8 condition_op = 0;
        u8 abort_on_failure = 0;
        if (!reader.read_u8(decorator_type) ||
            decorator_type > static_cast<u8>(DecoratorType::Loop) ||
            !reader.read_string(node.decorator.condition.key) ||
            !reader.read_u8(condition_op) ||
            condition_op > static_cast<u8>(CompareOp::IsNotSet) ||
            !reader.read_value(node.decorator.condition.value) ||
            !reader.read_f32(node.decorator.cooldown) || !reader.read_u32(node.decorator.loops) ||
            !reader.read_u8(abort_on_failure)) {
            return std::unexpected(format_error("serialized decorator data is invalid"));
        }
        node.decorator.type = static_cast<DecoratorType>(decorator_type);
        node.decorator.condition.op = static_cast<CompareOp>(condition_op);
        node.decorator.abort_on_condition_failure = abort_on_failure != 0;

        u8 service_type = 0;
        if (!reader.read_u8(service_type) ||
            service_type > static_cast<u8>(ServiceType::SetBlackboard) ||
            !reader.read_string(node.service.key) || !reader.read_value(node.service.value) ||
            !reader.read_f32(node.service.interval)) {
            return std::unexpected(format_error("serialized service data is invalid"));
        }
        // The runtime treats interval <= 0 as "due every tick"; a malformed or
        // edited asset must not smuggle in a 64-executions-per-tick node. The
        // inverted comparison also rejects a NaN payload.
        if (!(node.service.interval > 0.0f)) {
            return std::unexpected(format_error("service interval must be positive"));
        }
        node.service.type = static_cast<ServiceType>(service_type);

        builder.add_node(std::move(node));
    }

    builder.set_root(root);
    return std::move(builder).build();
}

} // namespace whale::ai
