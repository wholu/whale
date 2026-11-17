#include "whale/bindgen/Manifest.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct Arguments {
    std::string manifest;
    std::string header;
    std::string source;
    std::string csharp_dir;
    std::string include = "BindingFixture.h";
    std::string namespace_name = "Whale.Scripting.Generated";
    std::string descriptor_prefix = "whale_";
    bool check = false;
};

[[nodiscard]] bool read_file(const std::string& path, std::string& contents, std::string& error) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        error = "cannot open '" + path + "'";
        return false;
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    contents = buffer.str();
    return true;
}

[[nodiscard]] bool write_file(const std::string& path, std::string_view contents, std::string& error) {
    const std::filesystem::path target(path);
    if (target.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(target.parent_path(), ec);
        if (ec) {
            error = "cannot create directory for '" + path + "': " + ec.message();
            return false;
        }
    }
    std::ofstream stream(target, std::ios::binary);
    if (!stream) {
        error = "cannot write '" + path + "'";
        return false;
    }
    stream.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    return static_cast<bool>(stream);
}

[[nodiscard]] bool publish(const std::string& path, std::string_view contents, bool check,
                           std::string& error) {
    if (!check) {
        return write_file(path, contents, error);
    }
    std::string existing;
    if (!read_file(path, existing, error)) {
        return false;
    }
    if (existing != contents) {
        error = "generated output is stale: '" + path + "'";
        return false;
    }
    return true;
}

void usage() {
    std::cerr << "usage: whale_bindgen --manifest <file> [--header <file>] [--source <file>]\n"
                 "                  [--csharp <dir>] [--include <header>] [--namespace <name>]\n"
                 "                  [--descriptor-prefix <prefix>] [--check]\n";
}

} // namespace

int main(int argc, char** argv) {
    Arguments arguments;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        const auto next = [&](std::string& out) {
            if (index + 1 >= argc) {
                return false;
            }
            out = argv[++index];
            return true;
        };
        if (argument == "--manifest") {
            if (!next(arguments.manifest)) {
                usage();
                return 2;
            }
        } else if (argument == "--header") {
            if (!next(arguments.header)) {
                usage();
                return 2;
            }
        } else if (argument == "--source") {
            if (!next(arguments.source)) {
                usage();
                return 2;
            }
        } else if (argument == "--csharp") {
            if (!next(arguments.csharp_dir)) {
                usage();
                return 2;
            }
        } else if (argument == "--include") {
            if (!next(arguments.include)) {
                usage();
                return 2;
            }
        } else if (argument == "--namespace") {
            if (!next(arguments.namespace_name)) {
                usage();
                return 2;
            }
        } else if (argument == "--descriptor-prefix") {
            if (!next(arguments.descriptor_prefix)) {
                usage();
                return 2;
            }
        } else if (argument == "--check") {
            arguments.check = true;
        } else if (argument == "--help" || argument == "-h") {
            usage();
            return 0;
        } else {
            std::cerr << "unknown argument: " << argument << "\n";
            usage();
            return 2;
        }
    }

    if (arguments.manifest.empty()) {
        usage();
        return 2;
    }

    std::string error;
    std::string json;
    if (!read_file(arguments.manifest, json, error)) {
        std::cerr << error << "\n";
        return 1;
    }

    whale::bindgen::Manifest manifest;
    if (!whale::bindgen::manifest_from_json(json, manifest, error)) {
        std::cerr << "manifest parse failed: " << error << "\n";
        return 1;
    }
    if (!whale::bindgen::validate_manifest(manifest, error)) {
        std::cerr << "manifest validation failed: " << error << "\n";
        return 1;
    }

    whale::bindgen::EmitOptions options;
    options.source_include = arguments.include;
    options.namespace_name = arguments.namespace_name;
    options.descriptor_prefix = arguments.descriptor_prefix;
    if (!arguments.header.empty()) {
        options.header_include = std::filesystem::path(arguments.header).filename().string();
    }

    bool ok = true;
    if (!arguments.header.empty()) {
        ok = publish(arguments.header, whale::bindgen::emit_cpp_header(manifest, options), arguments.check,
                     error) &&
             ok;
    }
    if (!arguments.source.empty()) {
        ok = publish(arguments.source, whale::bindgen::emit_cpp_source(manifest, options), arguments.check,
                     error) &&
             ok;
    }
    if (!arguments.csharp_dir.empty()) {
        const std::filesystem::path directory(arguments.csharp_dir);
        ok = publish((directory / "Math.g.cs").string(), whale::bindgen::emit_csharp_math(options),
                     arguments.check, error) &&
             ok;
        ok = publish((directory / "Components.g.cs").string(),
                     whale::bindgen::emit_csharp_components(manifest, options), arguments.check, error) &&
             ok;
    }
    if (!ok) {
        std::cerr << error << "\n";
        return 1;
    }

    std::printf("bindgen: %zu types, manifest hash 0x%016llx\n", manifest.types.size(),
                static_cast<unsigned long long>(manifest.manifest_hash));
    return 0;
}
