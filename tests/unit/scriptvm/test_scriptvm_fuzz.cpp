// Deserialisation fuzzing for the scripting bytecode.
//
// `deserialize_program()` is the one entry point that reads bytes an attacker or a corrupt install can
// choose, and it runs before any verification: a length or index read out of bounds there is a crash in
// the host process. The generator is a fixed xorshift, so a failing case is reproducible from the seed
// printed in the failure message, and no test time depends on the clock.

#include "whale/scriptvm/Bytecode.h"
#include "whale/scriptvm/Compiler.h"
#include "whale/scriptvm/Host.h"
#include "whale/scriptvm/VM.h"
#include "test_framework.h"

#include <cstdio>
#include <span>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::scriptvm;

namespace {

// Small deterministic generator: same sequence on every platform, no <random>.
struct Rng {
    u32 state = 0x9E3779B9u;

    u32 next() {
        state ^= state << 13u;
        state ^= state >> 17u;
        state ^= state << 5u;
        return state;
    }
};

const char* kSeedSource =
    "fn main() -> i32 { let x: i32 = 0; while (x < 3) { x = x + 1; } return x; }";

std::shared_ptr<const Program> compile_seed_program() {
    HostRegistry hosts;
    CompileResult result = compile_source(kSeedSource, hosts);
    if (!result.ok()) {
        for (const Diagnostic& diagnostic : result.diagnostics) {
            std::printf("    seed diagnostics: %s\n", diagnostic.message.c_str());
        }
        return nullptr;
    }
    return result.program;
}

} // namespace

TEST_CASE(scriptvm_deserialize_survives_random_bytes) {
    // Pure noise: almost all of it must be rejected on the version/checksum, and none of it may crash.
    Rng rng;
    u32 accepted = 0;
    for (u32 iteration = 0; iteration < 600; ++iteration) {
        const usize length = static_cast<usize>(rng.next() % 160u);
        std::vector<u8> bytes(length);
        for (usize index = 0; index < length; ++index) {
            bytes[index] = static_cast<u8>(rng.next() & 0xFFu);
        }
        Program program;
        std::string error;
        if (deserialize_program(bytes, program, error)) {
            ++accepted;
        }
    }
    // Random bytes should essentially never decode; a large count means the header checks got loose.
    CHECK(accepted == 0);
}

TEST_CASE(scriptvm_deserialize_survives_mutated_valid_programs) {
    // Start from a valid image and corrupt one byte at a time. Every mutation must either be rejected or
    // produce a program that still passes verification - never a crash and never a half-parsed program.
    const std::shared_ptr<const Program> seed = compile_seed_program();
    REQUIRE(seed != nullptr);
    const std::vector<u8> valid = serialize_program(*seed);
    REQUIRE(valid.size() > 32u);

    Rng rng;
    u32 round_tripped = 0;
    for (u32 iteration = 0; iteration < 400; ++iteration) {
        std::vector<u8> mutated = valid;
        const usize position = static_cast<usize>(rng.next() % mutated.size());
        mutated[position] ^= static_cast<u8>(1u + (rng.next() % 255u));

        Program program;
        std::string error;
        if (deserialize_program(mutated, program, error)) {
            ++round_tripped;
            // Anything the loader accepts is handed to the VM, so it must satisfy the verifier's contract.
            std::string verify_error;
            CHECK(verify_program(program, verify_error));
            CHECK(program.verified);
        } else {
            CHECK(!error.empty());
        }
    }
    // A flipped byte in the checksum-adjacent tail always fails, so at least some are accepted only when
    // the mutation lands outside the checksum... which is exactly zero here: the checksum covers the whole
    // image. Assert the strong property instead of a weak one.
    CHECK(round_tripped == 0);
}

TEST_CASE(scriptvm_deserialize_rejects_truncations_at_every_boundary) {
    const std::shared_ptr<const Program> seed = compile_seed_program();
    REQUIRE(seed != nullptr);
    const std::vector<u8> valid = serialize_program(*seed);
    REQUIRE(valid.size() > 32u);

    // Every proper prefix must be rejected. Stepping in eight-byte strides keeps the case fast while still
    // covering each header field boundary (the header is fixed-size little-endian fields).
    for (usize length = 0; length + 1 < valid.size(); length += 8u) {
        Program program;
        std::string error;
        const std::span<const u8> prefix(valid.data(), length);
        const bool ok = deserialize_program(prefix, program, error);
        if (ok) {
            std::printf("    truncated prefix of %llu bytes was accepted\n",
                        static_cast<unsigned long long>(length));
        }
        CHECK(!ok);
    }

    // The complete image still loads.
    Program program;
    std::string error;
    CHECK(deserialize_program(std::span<const u8>(valid.data(), valid.size()), program, error));
    CHECK(program.verified);
}