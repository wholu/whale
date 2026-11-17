#include "whale/fuzz/Corpus.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace whale::fuzz {
namespace {

constexpr std::array<u64, 34> kBoundaryValues = {
    0ull,
    1ull,
    2ull,
    3ull,
    4ull,
    7ull,
    8ull,
    15ull,
    16ull,
    31ull,
    32ull,
    63ull,
    64ull,
    127ull,
    128ull,
    255ull,
    256ull,
    511ull,
    512ull,
    1023ull,
    1024ull,
    4095ull,
    4096ull,
    0x7FFFull,
    0x8000ull,
    0xFFFFull,
    0x10000ull,
    0x7FFFFFFFull,
    0x80000000ull,
    0xFFFFFFFFull,
    0x7FFFFFFFFFFFFFFFull,
    0x8000000000000000ull,
    0xFFFFFFFFFFFFFFFFull,
    0ull,
};

[[nodiscard]] u32 bounded_size(usize value) {
    constexpr usize kMax = 0xFFFFFFFFu;
    return static_cast<u32>(value > kMax ? kMax : value);
}

void store_le(std::vector<u8>& data, usize offset, u64 value, usize width) {
    for (usize index = 0; index < width && offset + index < data.size(); ++index) {
        data[offset + index] = static_cast<u8>((value >> (index * 8)) & 0xFFull);
    }
}

[[nodiscard]] u64 random_u64(Rng& rng) {
    const u64 high = rng.next();
    const u64 low = rng.next();
    return (high << 32) ^ low;
}

[[nodiscard]] usize choose_width(Rng& rng) {
    constexpr std::array<usize, 5> kWidths = {1, 1, 2, 4, 8};
    return kWidths[rng.below(static_cast<u32>(kWidths.size()))];
}

[[nodiscard]] usize random_offset(const std::vector<u8>& data, Rng& rng) {
    if (data.empty()) {
        return 0;
    }
    return rng.below(bounded_size(data.size()));
}

void insert_random(std::vector<u8>& data, Rng& rng, usize max_size) {
    if (data.size() >= max_size) {
        return;
    }
    usize length = 1 + rng.below(32);
    length = std::min(length, max_size - data.size());
    if (length == 0) {
        return;
    }
    const usize offset = rng.below(bounded_size(data.size()) + 1);
    std::vector<u8> chunk(length);
    for (u8& value : chunk) {
        value = rng.byte();
    }
    data.insert(data.begin() + static_cast<isize>(offset), chunk.begin(), chunk.end());
}

void insert_from_corpus(std::vector<u8>& data, Rng& rng, std::span<const std::vector<u8>> corpus,
                        usize max_size) {
    if (corpus.empty() || data.size() >= max_size) {
        insert_random(data, rng, max_size);
        return;
    }
    const std::vector<u8>& other = corpus[rng.below(bounded_size(corpus.size()))];
    if (other.empty()) {
        insert_random(data, rng, max_size);
        return;
    }
    const usize start = rng.below(bounded_size(other.size()));
    const usize available = other.size() - start;
    usize length = 1 + rng.below(static_cast<u32>(std::min<usize>(available, 64)));
    length = std::min(length, max_size - data.size());
    if (length == 0) {
        return;
    }
    const usize offset = rng.below(bounded_size(data.size()) + 1);
    std::vector<u8> chunk(other.begin() + static_cast<isize>(start),
                          other.begin() + static_cast<isize>(start + length));
    data.insert(data.begin() + static_cast<isize>(offset), chunk.begin(), chunk.end());
}

void op_flip(std::vector<u8>& data, Rng& rng) {
    if (data.empty()) {
        insert_random(data, rng, 64);
        return;
    }
    const usize offset = random_offset(data, rng);
    const u32 bit = rng.below(8);
    data[offset] = static_cast<u8>(data[offset] ^ (1u << bit));
}

void op_set_byte(std::vector<u8>& data, Rng& rng) {
    if (data.empty()) {
        insert_random(data, rng, 64);
        return;
    }
    constexpr std::string_view kAscii = "{}[]\":,0123456789abcdefghijklmnopqrstuvwxyz \t\n";
    const usize offset = random_offset(data, rng);
    data[offset] =
        rng.chance(1, 3) ? static_cast<u8>(kAscii[rng.below(static_cast<u32>(kAscii.size()))]) : rng.byte();
}

void op_write_boundary(std::vector<u8>& data, Rng& rng, std::span<const Site> sites) {
    if (data.empty()) {
        insert_random(data, rng, 64);
        return;
    }
    usize offset = random_offset(data, rng);
    if (!sites.empty() && rng.chance(3, 4)) {
        const Site& site = sites[rng.below(bounded_size(sites.size()))];
        if (site.offset < data.size()) {
            offset = site.offset;
        }
    }
    usize width = choose_width(rng);
    width = std::min(width, data.size() - offset);
    if (width == 0) {
        return;
    }
    u64 value = kBoundaryValues[rng.below(static_cast<u32>(kBoundaryValues.size()))];
    if (rng.chance(1, 2)) {
        switch (rng.below(5)) {
        case 0:
            value = data.size();
            break;
        case 1:
            value = data.size() > 0 ? data.size() - 1 : 0;
            break;
        case 2:
            value = data.size() + 1;
            break;
        case 3:
            value = data.size() / 2;
            break;
        default:
            value = random_u64(rng);
            break;
        }
    }
    store_le(data, offset, value, width);
}

void op_erase(std::vector<u8>& data, Rng& rng) {
    if (data.empty()) {
        return;
    }
    const usize limit = std::min<usize>(64, data.size());
    const usize length = 1 + rng.below(bounded_size(limit));
    const usize offset = rng.below(bounded_size(data.size() - length) + 1);
    data.erase(data.begin() + static_cast<isize>(offset), data.begin() + static_cast<isize>(offset + length));
}

void op_duplicate(std::vector<u8>& data, Rng& rng, usize max_size) {
    if (data.empty() || data.size() >= max_size) {
        return;
    }
    const usize limit = std::min<usize>(64, data.size());
    const usize length =
        std::min<usize>(static_cast<usize>(1 + rng.below(bounded_size(limit))), max_size - data.size());
    if (length == 0) {
        return;
    }
    const usize source = rng.below(bounded_size(data.size() - length) + 1);
    const usize offset = rng.below(bounded_size(data.size()) + 1);
    std::vector<u8> chunk(data.begin() + static_cast<isize>(source),
                          data.begin() + static_cast<isize>(source + length));
    data.insert(data.begin() + static_cast<isize>(offset), chunk.begin(), chunk.end());
}

void op_truncate(std::vector<u8>& data, Rng& rng, std::span<const Site> sites) {
    if (data.empty()) {
        return;
    }
    std::array<usize, 4> positions = {0, data.size() / 2, data.size() - 1, random_offset(data, rng)};
    if (!sites.empty()) {
        const usize site = sites[rng.below(bounded_size(sites.size()))].offset;
        if (site < data.size()) {
            positions[3] = site;
        }
    }
    data.resize(positions[rng.below(static_cast<u32>(positions.size()))]);
}

void op_zero(std::vector<u8>& data, Rng& rng) {
    if (data.empty()) {
        return;
    }
    const usize limit = std::min<usize>(32, data.size());
    const usize length = 1 + rng.below(bounded_size(limit));
    const usize offset = rng.below(bounded_size(data.size() - length) + 1);
    std::memset(data.data() + offset, 0, length);
}

void op_copy(std::vector<u8>& data, Rng& rng) {
    if (data.empty()) {
        return;
    }
    const usize limit = std::min<usize>(64, data.size());
    const usize length = 1 + rng.below(bounded_size(limit));
    const usize source = rng.below(bounded_size(data.size() - length) + 1);
    const usize target = rng.below(bounded_size(data.size() - length) + 1);
    std::memmove(data.data() + target, data.data() + source, length);
}

} // namespace

std::vector<Site> header_sites(usize size, usize limit) {
    std::vector<Site> sites;
    const usize end = std::min(size, limit);
    for (usize offset = 0; offset < end; offset += 4) {
        sites.push_back(Site{offset});
    }
    return sites;
}

std::vector<u8> mutate(Rng& rng, std::span<const u8> input, std::span<const Site> sites,
                       std::span<const std::vector<u8>> corpus, usize max_size, MutationRecord* record) {
    if (max_size == 0) {
        return {};
    }
    std::vector<u8> output(input.begin(), input.end());
    if (output.size() > max_size) {
        output.resize(max_size);
    }

    const u32 operations = 1 + rng.below(8);
    for (u32 operation = 0; operation < operations; ++operation) {
        switch (rng.below(10)) {
        case 0:
            op_flip(output, rng);
            break;
        case 1:
            op_set_byte(output, rng);
            break;
        case 2:
            op_write_boundary(output, rng, sites);
            break;
        case 3:
            insert_random(output, rng, max_size);
            break;
        case 4:
            op_erase(output, rng);
            break;
        case 5:
            op_duplicate(output, rng, max_size);
            break;
        case 6:
            op_truncate(output, rng, sites);
            break;
        case 7:
            insert_from_corpus(output, rng, corpus, max_size);
            break;
        case 8:
            op_zero(output, rng);
            break;
        default:
            op_copy(output, rng);
            break;
        }
        if (output.size() > max_size) {
            output.resize(max_size);
        }
    }

    if (record != nullptr) {
        record->operations = operations;
    }
    return output;
}

} // namespace whale::fuzz
