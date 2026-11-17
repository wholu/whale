#include "RtGpuPasses.h"

#include <fstream>
#include <vector>

namespace whale::renderer {

// Shared SPIR-V reader for the ray-traced passes. Kept in its own unit so every pass file can use
// it without a duplicate definition, and so a file-not-found is one place to reason about.
std::vector<u8> read_rt_binary(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

} // namespace whale::renderer
