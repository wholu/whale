// Optional libFuzzer adapter. Build with:
//   -DWHALE_FUZZ_LIBFUZZER=ON
//   -DCMAKE_CXX_FLAGS="-fsanitize=fuzzer,address"
//   -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=fuzzer,address"
// The target is selected by WHALE_FUZZ_TARGET (default scene).

#include "whale/core/Log.h"
#include "whale/fuzz/AllocationLimit.h"
#include "whale/fuzz/Targets.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace {

std::vector<whale::fuzz::Target> g_targets;
const whale::fuzz::Target* g_target = nullptr;
whale::fuzz::RunContext g_context;
std::string g_error;
bool g_initialized = false;

void initialize() {
    if (g_initialized) {
        return;
    }
    g_initialized = true;

    whale::log_set_level(whale::LogLevel::Error);
    g_targets = whale::fuzz::make_targets();

    const char* name = std::getenv("WHALE_FUZZ_TARGET");
    if (name == nullptr || name[0] == '\0') {
        name = WHALE_FUZZ_LIBFUZZER_TARGET;
    }
    g_target = whale::fuzz::find_target(g_targets, name);
    if (g_target == nullptr || !g_target->available) {
        std::abort();
    }

    const char* memory_mb = std::getenv("WHALE_FUZZ_MEMORY_MB");
    if (memory_mb != nullptr) {
        const unsigned long long value = std::strtoull(memory_mb, nullptr, 10);
        if (value != 0) {
            whale::fuzz::set_allocation_limit(static_cast<whale::usize>(value) * 1024ull * 1024ull);
        }
    }

    g_context.work_dir = std::filesystem::temp_directory_path() / "whale-fuzz-libfuzzer" / g_target->name;
    std::error_code error;
    std::filesystem::create_directories(g_context.work_dir, error);
    if (error) {
        std::abort();
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    initialize();
    const std::span<const whale::u8> bytes(reinterpret_cast<const whale::u8*>(data), size);
    (void)g_target->run(bytes, g_context, &g_error);
    return 0;
}
