#pragma once

#include "whale/asset/AssetId.h"
#include "whale/core/Config.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {

// Stable machine-readable validation reasons. The editor's validation panel
// filters on the enum; logs and test assertions use the text name.
enum class AssetIssueCode : u8 {
    MissingSource = 0,
    MissingProduct = 1,
    BrokenDependency = 2,
    PathTraversal = 3,
    DuplicateId = 4,
    UnreadableProduct = 5,
    BudgetOverrun = 6,
    Cycle = 7,
    ParseError = 8,
};

inline constexpr usize kAssetIssueCodeCount = 9;

[[nodiscard]] std::string_view asset_issue_name(AssetIssueCode code);
[[nodiscard]] bool parse_asset_issue(std::string_view text, AssetIssueCode& code);

struct AssetIssue {
    AssetIssueCode code = AssetIssueCode::ParseError;
    asset::AssetId asset;
    std::string path;   // project-relative path, or the sidecar path for parse errors
    std::string detail; // machine-readable explanation with concrete values
    u64 bytes = 0;      // measured size for budget/unreadable findings
    u64 budget = 0;     // configured limit for budget findings
};

struct AssetValidationOptions {
    // Zero disables the corresponding budget.
    u64 max_source_bytes = 256ull * 1024ull * 1024ull;
    u64 max_product_bytes = 512ull * 1024ull * 1024ull;
    u64 max_total_product_bytes = 4ull * 1024ull * 1024ull * 1024ull;
    u32 max_products_per_asset = 64;
    u32 max_dependencies_per_asset = 256;
};

struct AssetValidationResult {
    std::vector<AssetIssue> issues;

    [[nodiscard]] bool ok() const { return issues.empty(); }
    [[nodiscard]] u32 count(AssetIssueCode code) const;
    [[nodiscard]] bool has(AssetIssueCode code) const { return count(code) != 0; }
    [[nodiscard]] std::array<u32, kAssetIssueCodeCount> counts() const;
};

struct AssetIssueFilter {
    std::optional<AssetIssueCode> code;
    asset::AssetId asset;
    std::string path_contains;
};

// Returns issues in stable (code, path, detail) order. An empty filter returns
// every issue, which is what the panel's "All" mode uses.
[[nodiscard]] std::vector<AssetIssue> filter_asset_issues(const std::vector<AssetIssue>& issues,
                                                          const AssetIssueFilter& filter = {});

} // namespace whale::editor
