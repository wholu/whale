// whale_gameplay_dump: emits the reflection manifest for the real gameplay
// binding surface. Unlike the M17.2 fixture dump this registers the scene
// storage types (Transform, Name) and the sample SpinnerComponent.
//
// The tool is a build-time executable. It links scene so the registry sees the
// same component types the runtime writes; no generated code is required.

#include "whale/bindgen/Manifest.h"
#include "whale/scripting/gameplay/GameplayTypes.h"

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
            std::cout << "usage: whale_gameplay_dump [--output <manifest.json>]\n";
            return 0;
        } else {
            std::cerr << "unknown argument: " << argument << "\n";
            return 2;
        }
    }

    const whale::bindgen::Manifest manifest =
        whale::bindgen::build_manifest(whale::gameplay::gameplay_types());
    std::string error;
    if (!whale::bindgen::validate_manifest(manifest, error)) {
        std::cerr << "gameplay manifest validation failed: " << error << "\n";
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
