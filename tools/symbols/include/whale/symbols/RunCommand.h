#pragma once

#include <string>
#include <vector>

namespace whale::symbols {

// Runs a helper process and captures stdout+stderr. The symbol tool intentionally
// has no HTTP or cloud dependency; debug-info extraction is the only external
// process it starts (llvm-pdbutil). Returns false on spawn failure or a non-zero
// exit, with the captured output in `output` for diagnosis.
[[nodiscard]] bool run_process(const std::string& executable,
                               const std::vector<std::string>& arguments,
                               std::string& output,
                               std::string& error);

} // namespace whale::symbols
