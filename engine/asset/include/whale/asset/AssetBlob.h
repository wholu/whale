#pragma once

#include "whale/asset/Hash.h"

#include <memory>
#include <string>
#include <vector>

namespace whale::asset {

// Immutable CPU-side product bytes. A reload publishes a new Blob and keeps the
// previous one alive until retire() is called, so a consumer that holds a
// handle can finish the frame that used the old bytes.
struct AssetBlob {
    std::string path; // relative to the cooked root, forward slashes
    std::vector<u8> bytes;
    Hash128 hash;
    u64 generation = 0;
};

using AssetBlobHandle = std::shared_ptr<const AssetBlob>;

} // namespace whale::asset
