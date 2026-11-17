// whale_reflect_dump: emits the deterministic reflection manifest consumed by
// whale_bindgen. In production this executable registers the engine binding
// types; the M17.2 fixture keeps it graphics- and scene-independent.

#include "BindingFixture.h"
#include "whale/bindgen/Manifest.h"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

int main(int argc, char** argv) {
    std::string output_path;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        if (argument == "--output" || argument == "-o") {
            if (index + 1 >= argc) {
                std::cerr << "missing path after " << argument << "\n";
                return 2;
            }
            output_path = argv[++index];
        } else if (argument == "--help" || argument == "-h") {
            std::cout << "usage: whale_reflect_dump [--output <manifest.json>]\n";
            return 0;
        } else {
            std::cerr << "unknown argument: " << argument << "\n";
            return 2;
        }
    }

    const whale::bindgen::Manifest manifest = whale::bindgen::build_manifest(whale::bindgen_fixture::types());
    std::string error;
    if (!whale::bindgen::validate_manifest(manifest, error)) {
        std::cerr << "reflection dump validation failed: " << error << "\n";
        return 1;
    }
    const std::string json = whale::bindgen::manifest_to_json(manifest);

    if (output_path.empty()) {
        std::fwrite(json.data(), 1, json.size(), stdout);
        return 0;
    }

    std::ofstream stream(output_path, std::ios::binary);
    if (!stream) {
        std::cerr << "cannot write '" << output_path << "'\n";
        return 1;
    }
    stream.write(json.data(), static_cast<std::streamsize>(json.size()));
    if (!stream) {
        std::cerr << "write failed for '" << output_path << "'\n";
        return 1;
    }
    return 0;
}
