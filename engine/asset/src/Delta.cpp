#include "whale/asset/Delta.h"

#include <cstring>
#include <zstd.h>

namespace whale::asset {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

void write_u64(std::vector<u8>& bytes, u64 value) {
    for (u32 index = 0; index < 8; ++index) {
        bytes.push_back(static_cast<u8>(value >> (index * 8)));
    }
}

void write_hash(std::vector<u8>& bytes, const Hash128& hash) {
    write_u64(bytes, hash.hi);
    write_u64(bytes, hash.lo);
}

[[nodiscard]] u64 read_u64(std::span<const u8> bytes, usize offset) {
    u64 value = 0;
    for (u32 index = 0; index < 8; ++index) {
        value |= static_cast<u64>(bytes[offset + index]) << (index * 8);
    }
    return value;
}

[[nodiscard]] Hash128 read_hash(std::span<const u8> bytes, usize offset) {
    return Hash128{read_u64(bytes, offset), read_u64(bytes, offset + 8)};
}

} // namespace

bool parse_delta_header(std::span<const u8> delta, DeltaInfo& info, std::string* error) {
    info = DeltaInfo{};
    if (delta.size() < kDeltaHeaderSize) {
        set_error(error, "delta is smaller than its header");
        return false;
    }
    if (std::memcmp(delta.data(), kDeltaMagic.data(), kDeltaMagic.size()) != 0) {
        set_error(error, "delta magic mismatch");
        return false;
    }
    if (delta[4] != kDeltaVersion) {
        set_error(error, "unsupported delta version " + std::to_string(delta[4]));
        return false;
    }
    if (delta[5] != kDeltaMethodZstdPrefix) {
        set_error(error, "unsupported delta method " + std::to_string(delta[5]));
        return false;
    }
    const u16 flags = static_cast<u16>(delta[6]) | static_cast<u16>(delta[7]) << 8;
    if (flags != 0) {
        set_error(error, "delta header flags are invalid");
        return false;
    }
    const u64 base_size = read_u64(delta, 8);
    const u64 raw_size = read_u64(delta, 16);
    const Hash128 base_hash = read_hash(delta, 24);
    const u64 payload_size = read_u64(delta, 40);
    if (read_u64(delta, 48) != 0 || read_u64(delta, 56) != 0) {
        set_error(error, "delta header reserved fields are not zero");
        return false;
    }
    if (base_size > kDeltaMaxSize || raw_size > kDeltaMaxSize) {
        set_error(error, "delta exceeds the size limit");
        return false;
    }
    if (payload_size != delta.size() - kDeltaHeaderSize) {
        set_error(error, "delta payload size does not match the file");
        return false;
    }
    info.method = delta[5];
    info.base_size = base_size;
    info.raw_size = raw_size;
    info.base_hash = base_hash;
    info.payload_size = payload_size;
    return true;
}

bool make_delta(std::span<const u8> old_bytes, std::span<const u8> new_bytes, i32 level,
                std::vector<u8>& delta, std::string* error) {
    delta.clear();
    if (level < 1 || level > 19) {
        set_error(error, "zstd level must be in [1, 19]");
        return false;
    }
    if (new_bytes.size() > kDeltaMaxSize || old_bytes.size() > kDeltaMaxSize) {
        set_error(error, "delta input exceeds the size limit");
        return false;
    }

    std::vector<u8> payload(ZSTD_compressBound(new_bytes.size()));
    ZSTD_CCtx* context = ZSTD_createCCtx();
    if (context == nullptr) {
        set_error(error, "failed to create a zstd compression context");
        return false;
    }
    const auto release = [&]() { ZSTD_freeCCtx(context); };

    static const u8 kEmptyPrefix = 0;
    const void* prefix = old_bytes.empty() ? static_cast<const void*>(&kEmptyPrefix) : old_bytes.data();
    const void* source = new_bytes.empty() ? static_cast<const void*>(&kEmptyPrefix) : new_bytes.data();

    size_t result = ZSTD_CCtx_setParameter(context, ZSTD_c_compressionLevel, level);
    if (ZSTD_isError(result) != 0) {
        release();
        set_error(error, std::string("zstd level failed: ") + ZSTD_getErrorName(result));
        return false;
    }
    result = ZSTD_CCtx_setParameter(context, ZSTD_c_checksumFlag, 1);
    if (ZSTD_isError(result) == 0) {
        result = ZSTD_CCtx_setParameter(context, ZSTD_c_contentSizeFlag, 1);
    }
    if (ZSTD_isError(result) == 0) {
        result = ZSTD_CCtx_setPledgedSrcSize(context, new_bytes.size());
    }
    if (ZSTD_isError(result) == 0) {
        result = ZSTD_CCtx_refPrefix(context, prefix, old_bytes.size());
    }
    if (ZSTD_isError(result) != 0) {
        release();
        set_error(error, std::string("zstd delta setup failed: ") + ZSTD_getErrorName(result));
        return false;
    }

    result = ZSTD_compress2(context, payload.data(), payload.size(), source, new_bytes.size());
    release();
    if (ZSTD_isError(result) != 0) {
        set_error(error, std::string("zstd delta compression failed: ") + ZSTD_getErrorName(result));
        return false;
    }
    payload.resize(result);

    delta.reserve(kDeltaHeaderSize + payload.size());
    delta.insert(delta.end(), kDeltaMagic.begin(), kDeltaMagic.end());
    delta.push_back(kDeltaVersion);
    delta.push_back(kDeltaMethodZstdPrefix);
    delta.push_back(0);
    delta.push_back(0);
    write_u64(delta, old_bytes.size());
    write_u64(delta, new_bytes.size());
    write_hash(delta, hash128(old_bytes));
    write_u64(delta, payload.size());
    write_u64(delta, 0);
    write_u64(delta, 0);
    delta.insert(delta.end(), payload.begin(), payload.end());
    return true;
}

bool apply_delta(std::span<const u8> old_bytes, std::span<const u8> delta, std::vector<u8>& new_bytes,
                 std::string* error) {
    new_bytes.clear();
    DeltaInfo info;
    if (!parse_delta_header(delta, info, error)) {
        return false;
    }
    if (old_bytes.size() != info.base_size) {
        set_error(error, "delta base size mismatch");
        return false;
    }
    if (hash128(old_bytes) != info.base_hash) {
        set_error(error, "delta base hash mismatch");
        return false;
    }

    std::vector<u8> decoded(static_cast<usize>(info.raw_size));
    // ZSTD_decompressDCtx accepts a zero-capacity destination only with a
    // non-null pointer on some allocators; keep one scratch byte for empty
    // products.
    std::vector<u8> scratch;
    void* destination = decoded.data();
    usize capacity = decoded.size();
    if (destination == nullptr) {
        scratch.resize(1);
        destination = scratch.data();
        capacity = 0;
    }

    ZSTD_DCtx* context = ZSTD_createDCtx();
    if (context == nullptr) {
        set_error(error, "failed to create a zstd decompression context");
        return false;
    }
    static const u8 kEmptyPrefix = 0;
    const void* prefix = old_bytes.empty() ? static_cast<const void*>(&kEmptyPrefix) : old_bytes.data();
    size_t result = ZSTD_DCtx_refPrefix(context, prefix, old_bytes.size());
    if (ZSTD_isError(result) == 0) {
        result = ZSTD_decompressDCtx(context, destination, capacity, delta.data() + kDeltaHeaderSize,
                                     static_cast<size_t>(info.payload_size));
    }
    ZSTD_freeDCtx(context);
    if (ZSTD_isError(result) != 0) {
        set_error(error, std::string("zstd delta decompression failed: ") + ZSTD_getErrorName(result));
        return false;
    }
    if (result != info.raw_size) {
        set_error(error, "delta decompressed to an unexpected size");
        return false;
    }
    new_bytes = std::move(decoded);
    return true;
}

} // namespace whale::asset
