#pragma once

// The header prologue every cooked product's parser repeats.
//
// A cooked product is a byte span whose first bytes are a header carrying a magic, a
// version pair, the header's own size, and the file size. Before any body field is
// trusted, all six of those have to hold, and every parser in this module used to
// spell that out inline: the same size check, the same budget check, the same magic
// compare, the same major/minor compare, the same header-size compare, differing only
// in the product name that goes into the message. That is seven checks and one
// message format, written once per product.
//
// What this does NOT do is decide anything. The rule struct carries the product's
// constants, the values struct carries what the caller's own header decode produced,
// and the check reports the first failure with the message the caller would have
// written itself. Products with extra header rules (a flag mask, a format enum, a mip
// chain) keep those after this call, exactly where they were.

#include "whale/core/Config.h"

#include <span>
#include <string>

namespace whale::asset {

// What one product's header must satisfy. `name` appears verbatim in every message, so
// a caller passes the same noun its own errors already use ("Strata", "virtual
// texture").
struct CookedHeaderRule {
    const char* name = "";
    u64 magic = 0;                   // magic word, compared as a 64-bit value
    std::span<const u8> magic_bytes; // when non-empty, the magic is compared as bytes
    u16 major = 0;
    u16 minor = 0;
    u32 header_size = 0;
    // Size budget in bytes; 0 means the product has no cap and the check is skipped.
    u64 max_bytes = 0;
};

// What the caller's own header decode produced. Reading a header is product-specific
// (a `memcpy` of its own struct), so it stays at the call site; only the comparison
// against the rule is shared.
struct CookedHeaderValues {
    u64 magic = 0;
    u16 major = 0;
    u16 minor = 0;
    u32 header_size = 0;
    u64 file_size = 0;
};

// Runs the prologue in the order the parsers always used: too small, over budget,
// magic, major, minor newer than supported, header size. The first failure returns
// false and leaves `error` describing it; on success `error` is left untouched.
//
// `minor` older than the rule's is deliberately NOT rejected: Strata does reject it and
// every other product accepts it, so a shared check that refused it would silently
// tighten three parsers. That check stays where it was, with its own message.
[[nodiscard]] bool validate_cooked_header(std::span<const u8> bytes, const CookedHeaderRule& rule,
                                          const CookedHeaderValues& values, std::string& error);

} // namespace whale::asset