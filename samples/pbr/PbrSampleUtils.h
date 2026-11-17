#pragma once

// Shared private helpers for the whale_pbr sample translation units. Never
// installed: this header lives next to the sources it serves.
//
// Moved verbatim out of samples/pbr/main.cpp by the module-layout split lane;
// the behavior is unchanged (the shader-loading helper is shared by the
// atmosphere, shadow-debug and shader setup owners).

#include <filesystem>
#include <fstream>
#include <vector>

namespace whale::pbr_sample {

// Reads a whole file into a byte vector. An empty vector means "missing or
// empty", which every caller treats as a hard error or a skip.
[[nodiscard]] inline std::vector<whale::u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<whale::u8> data(static_cast<std::size_t>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

} // namespace whale::pbr_sample
