#include "whale/scriptvm/HotReload.h"

#include <cstddef>
#include <format>
#include <fstream>
#include <string_view>
#include <utility>

namespace whale::scriptvm {
namespace {

constexpr u64 kFnvOffset = 1469598103934665603ull;
constexpr u64 kFnvPrime = 1099511628211ull;
constexpr std::streamoff kMaxSourceBytes = 8 * 1024 * 1024;

u64 fnv1a64(std::string_view text) noexcept {
    u64 hash = kFnvOffset;
    for (const char value : text) {
        hash ^= static_cast<u8>(value);
        hash *= kFnvPrime;
    }
    return hash;
}

std::string describe_diagnostics(const std::vector<Diagnostic>& diagnostics) {
    for (const Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.severity == Severity::Error) {
            return std::format("{}:{}: {}", diagnostic.span.line, diagnostic.span.column, diagnostic.message);
        }
    }
    return "compilation failed";
}

} // namespace

bool HotReloader::load(std::string& error) {
    ReloadReport report = apply(true);
    error = report.error;
    return report.state == ReloadState::Swapped;
}

ReloadReport HotReloader::poll() {
    return apply(false);
}

ReloadReport HotReloader::reload() {
    return apply(true);
}

ReloadReport HotReloader::apply(bool force) {
    ReloadReport report;
    std::ifstream file(path_, std::ios::binary | std::ios::ate);
    if (!file) {
        report.state = ReloadState::Missing;
        report.error = std::format("cannot open '{}'", path_);
        return report;
    }
    const std::streamoff size = file.tellg();
    if (size < 0 || size > kMaxSourceBytes) {
        report.state = ReloadState::Missing;
        report.error = std::format("'{}' is larger than the {} byte source limit", path_, kMaxSourceBytes);
        return report;
    }
    file.seekg(0, std::ios::beg);
    std::string source(static_cast<usize>(size), '\0');
    if (size > 0 && !file.read(source.data(), static_cast<std::streamsize>(size))) {
        report.state = ReloadState::Missing;
        report.error = std::format("cannot read '{}'", path_);
        return report;
    }

    const u64 hash = fnv1a64(source);
    report.content_hash = hash;
    if (!force && has_hash_ && hash == last_hash_) {
        report.state = ReloadState::Unchanged;
        return report;
    }
    last_hash_ = hash;
    has_hash_ = true;

    CompileResult compiled = compile_source(source, hosts_, options_);
    if (!compiled.ok()) {
        report.state = ReloadState::Failed;
        report.diagnostics = std::move(compiled.diagnostics);
        report.error = describe_diagnostics(report.diagnostics);
        return report;
    }

    program_ = std::move(compiled.program);
    report.state = ReloadState::Swapped;
    return report;
}

} // namespace whale::scriptvm
