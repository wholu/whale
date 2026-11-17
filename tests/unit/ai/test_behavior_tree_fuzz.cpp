// Deserialisation fuzzing for authored behaviour trees.
//
// A `.whalebt` file arrives from a mod folder or a content patch, so `BehaviorTree::deserialize` reads
// bytes nobody validated. The reader indexes a node table from lengths stored in the file; a missing
// bound check there is a crash in the runtime, not a rejected asset. The generator is a fixed xorshift so
// every case is reproducible from the seed alone.

#include "whale/ai/BehaviorTree.h"
#include "whale/ai/Blackboard.h"
#include "test_framework.h"

#include <span>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::ai;

namespace {

struct Rng {
    u32 state = 0x85EBCA6Bu;

    u32 next() {
        state ^= state << 13u;
        state ^= state >> 17u;
        state ^= state << 5u;
        return state;
    }
};

Array<u8> serialize_sample_tree() {
    TreeBuilder builder;
    builder.add_blackboard_key("ready", BlackboardKeyType::Bool);

    const NodeId root = builder.add_composite(CompositeType::Selector, "root");
    const NodeId sequence = builder.add_composite(CompositeType::Sequence, "sequence");

    TaskSpec move;
    move.type = TaskType::MoveTo;
    move.target = Vec3{1.0f, 0.0f, 2.0f};
    move.tolerance = 0.25f;
    move.move_speed = 2.0f;
    const NodeId walk = builder.add_task(move, "walk");

    TaskSpec wait;
    wait.type = TaskType::Wait;
    wait.duration = 0.5f;
    const NodeId pause = builder.add_task(wait, "pause");

    builder.add_child(sequence, walk);
    builder.add_child(sequence, pause);
    builder.add_child(root, sequence);
    builder.set_root(root);

    auto built = std::move(builder).build();
    if (!built.has_value()) {
        std::printf("    sample tree failed to build\n");
        return {};
    }
    return built->serialize();
}

} // namespace

TEST_CASE(ai_tree_deserialize_survives_random_bytes) {
    Rng rng;
    u32 accepted = 0;
    for (u32 iteration = 0; iteration < 600; ++iteration) {
        const usize length = static_cast<usize>(rng.next() % 200u);
        std::vector<u8> bytes(length);
        for (usize index = 0; index < length; ++index) {
            bytes[index] = static_cast<u8>(rng.next() & 0xFFu);
        }
        const auto parsed = BehaviorTree::deserialize(std::span<const u8>(bytes.data(), bytes.size()));
        if (parsed.has_value()) {
            ++accepted;
            // Anything the loader accepts must also survive structural validation, because the runtime
            // trusts a deserialised tree the same way it trusts an authored one.
            CHECK(parsed->validate().has_value());
        }
    }
    CHECK(accepted == 0);
}

TEST_CASE(ai_tree_deserialize_rejects_every_single_byte_mutation) {
    const Array<u8> valid = serialize_sample_tree();
    REQUIRE(!valid.empty());
    REQUIRE(valid.size() > 24u);

    Rng rng;
    u32 accepted = 0;
    for (u32 iteration = 0; iteration < 400; ++iteration) {
        Array<u8> mutated = valid;
        const usize position = static_cast<usize>(rng.next() % mutated.size());
        mutated[position] ^= static_cast<u8>(1u + (rng.next() % 255u));

        const auto parsed = BehaviorTree::deserialize(std::span<const u8>(mutated.data(), mutated.size()));
        if (parsed.has_value()) {
            ++accepted;
            CHECK(parsed->validate().has_value());
        }
    }
    // The trailer checksum covers the whole image, so no single-byte mutation may be accepted.
    CHECK(accepted == 0);
}

TEST_CASE(ai_tree_deserialize_rejects_every_truncation) {
    const Array<u8> valid = serialize_sample_tree();
    REQUIRE(!valid.empty());
    REQUIRE(valid.size() > 24u);

    for (usize length = 0; length < valid.size(); ++length) {
        const auto parsed = BehaviorTree::deserialize(std::span<const u8>(valid.data(), length));
        if (parsed.has_value()) {
            std::printf("    truncated prefix of %llu bytes was accepted\n",
                        static_cast<unsigned long long>(length));
        }
        CHECK(!parsed.has_value());
    }

    // The intact image still loads and validates.
    const auto parsed = BehaviorTree::deserialize(std::span<const u8>(valid.data(), valid.size()));
    REQUIRE(parsed.has_value());
    CHECK(parsed->validate().has_value());
    CHECK(parsed->root() == 0u);
}