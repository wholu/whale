#pragma once

// Fuzz targets that exercise the Rust safety leaf through its C ABI.
//
// Kept in its own unit so `Targets.cpp` stays the glTF/scene/input harness and
// the Rust bridge gets its own seeds, generator and availability check. The
// whole unit is compiled away when the engine was built without the Rust
// staticlib (`WHALE_FUZZ_HAVE_RUST_SAFETY == 0`).

#include "whale/core/Config.h"
#include "whale/fuzz/Targets.h"

#include <vector>

namespace whale::fuzz {

// True when the Rust staticlib is linked into this binary and the ABI probe
// answers, i.e. `whale_safety_audit_bytes` is really callable.
[[nodiscard]] bool rust_safety_available();

// One target per interesting property of the ABI:
//   * "rust-safety-bytes": mutated cooked-asset containers must audit to a
//     status, never to a panic status, and the report layout must stay stable;
//   * "rust-safety-pointer": deliberately invalid FFI arguments must be
//     rejected before any dereference.
[[nodiscard]] std::vector<Target> make_rust_safety_targets();

} // namespace whale::fuzz
