#include "whale/terrain/PageProvider.h"

#include "whale/core/AtomicFile.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <fstream>
#include <string_view>
#include <system_error>

namespace whale::terrain {
namespace {

constexpr const char* kPageFilePrefix = "page_l";
constexpr const char* kPageFileSuffix = ".ehpage";

[[nodiscard]] std::string i32_text(i32 value) {
    char buffer[16] = {};
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    if (result.ec != std::errc{}) {
        return "0";
    }
    return std::string(buffer, result.ptr);
}

[[nodiscard]] bool parse_u32(std::string_view text, u32& out) {
    if (text.empty()) {
        return false;
    }
    u32 value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
        return false;
    }
    out = value;
    return true;
}

[[nodiscard]] bool parse_i32(std::string_view text, i32& out) {
    if (text.empty()) {
        return false;
    }
    i32 value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
        return false;
    }
    out = value;
    return true;
}

} // namespace

std::string page_file_name(const PageKey& key) {
    std::string name = kPageFilePrefix;
    name += i32_text(static_cast<i32>(key.level));
    name += "_x";
    name += i32_text(key.x);
    name += "_z";
    name += i32_text(key.z);
    name += kPageFileSuffix;
    return name;
}

std::filesystem::path page_file_path(const std::filesystem::path& root, const PageKey& key) {
    return root / page_file_name(key);
}

bool parse_page_file_name(const std::string& name, PageKey& out) {
    if (name.size() <= std::char_traits<char>::length(kPageFilePrefix) +
                            std::char_traits<char>::length(kPageFileSuffix) ||
        name.rfind(kPageFilePrefix, 0) != 0 ||
        name.size() < std::char_traits<char>::length(kPageFileSuffix) ||
        name.compare(name.size() - std::char_traits<char>::length(kPageFileSuffix),
                     std::char_traits<char>::length(kPageFileSuffix), kPageFileSuffix) != 0) {
        return false;
    }
    const usize body_begin = std::char_traits<char>::length(kPageFilePrefix);
    const usize body_end = name.size() - std::char_traits<char>::length(kPageFileSuffix);
    const std::string_view body(name.data() + body_begin, body_end - body_begin);

    const usize x_marker = body.find("_x");
    if (x_marker == std::string_view::npos) {
        return false;
    }
    const usize z_marker = body.find("_z", x_marker + 2u);
    if (z_marker == std::string_view::npos) {
        return false;
    }

    PageKey key;
    u32 level = 0;
    if (!parse_u32(body.substr(0, x_marker), level) ||
        !parse_i32(body.substr(x_marker + 2u, z_marker - x_marker - 2u), key.x) ||
        !parse_i32(body.substr(z_marker + 2u), key.z)) {
        return false;
    }
    key.level = level;
    out = key;
    return true;
}

FileSystemPageProvider::FileSystemPageProvider(std::filesystem::path root)
    : root_(std::move(root)) {}

bool FileSystemPageProvider::initialize(std::string* error) {
    std::error_code code;
    std::filesystem::create_directories(root_, code);
    if (code) {
        if (error != nullptr) {
            *error = "failed to create the page provider directory: " + code.message();
        }
        return false;
    }
    return true;
}

bool FileSystemPageProvider::read_page(const PageKey& key, std::vector<u8>& out) {
    std::shared_lock lock(io_mutex_);
    const std::filesystem::path path = page_file_path(root_, key);
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return false;
    }
    const std::streamsize size = file.tellg();
    if (size != static_cast<std::streamsize>(kHeightPageEncodedBytes)) {
        return false;
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> bytes(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(bytes.data()), size)) {
        return false;
    }
    const std::optional<HeightPage> page = HeightPage::decode(bytes);
    if (!page.has_value() || page->key != key) {
        return false;
    }
    out = std::move(bytes);
    return true;
}

bool FileSystemPageProvider::write_page(const PageKey& key, std::span<const u8> bytes) {
    // Reuse the codec rules: only a valid, matching, hash-verified page may reach the disk.
    if (bytes.size() != kHeightPageEncodedBytes) {
        return false;
    }
    const std::optional<HeightPage> page = HeightPage::decode(bytes);
    if (!page.has_value() || page->key != key) {
        return false;
    }
    if (!initialize()) {
        return false;
    }

    std::unique_lock lock(io_mutex_);
    const std::filesystem::path final_path = page_file_path(root_, key);
    // The shared helper writes and flushes a process-unique sibling, then replaces the page in
    // one primitive. A crash never leaves a missing or half-written page.
    return whale::core::write_file_atomic(final_path, bytes, nullptr);
}

u32 FileSystemPageProvider::page_count() const {
    std::shared_lock lock(io_mutex_);
    std::error_code code;
    u32 count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(root_, code)) {
        if (code) {
            break;
        }
        if (!entry.is_regular_file(code) || code) {
            code.clear();
            continue;
        }
        PageKey key;
        if (parse_page_file_name(entry.path().filename().string(), key)) {
            ++count;
        }
    }
    return count;
}

} // namespace whale::terrain
