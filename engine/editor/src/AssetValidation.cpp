#include "whale/editor/AssetValidation.h"

#include <algorithm>
#include <cctype>

namespace whale::editor {

std::string_view asset_issue_name(AssetIssueCode code) {
    switch (code) {
    case AssetIssueCode::MissingSource:
        return "missing_source";
    case AssetIssueCode::MissingProduct:
        return "missing_product";
    case AssetIssueCode::BrokenDependency:
        return "broken_dependency";
    case AssetIssueCode::PathTraversal:
        return "path_traversal";
    case AssetIssueCode::DuplicateId:
        return "duplicate_id";
    case AssetIssueCode::UnreadableProduct:
        return "unreadable_product";
    case AssetIssueCode::BudgetOverrun:
        return "budget_overrun";
    case AssetIssueCode::Cycle:
        return "cycle";
    case AssetIssueCode::ParseError:
        return "parse_error";
    }
    return "parse_error";
}

bool parse_asset_issue(std::string_view text, AssetIssueCode& code) {
    constexpr std::array<AssetIssueCode, kAssetIssueCodeCount> kCodes = {
        AssetIssueCode::MissingSource, AssetIssueCode::MissingProduct, AssetIssueCode::BrokenDependency,
        AssetIssueCode::PathTraversal, AssetIssueCode::DuplicateId,    AssetIssueCode::UnreadableProduct,
        AssetIssueCode::BudgetOverrun, AssetIssueCode::Cycle,          AssetIssueCode::ParseError};
    for (const AssetIssueCode candidate : kCodes) {
        if (asset_issue_name(candidate) == text) {
            code = candidate;
            return true;
        }
    }
    return false;
}

u32 AssetValidationResult::count(AssetIssueCode code) const {
    const usize index = static_cast<usize>(code);
    if (index >= kAssetIssueCodeCount) {
        return 0;
    }
    u32 total = 0;
    for (const AssetIssue& issue : issues) {
        if (issue.code == code) {
            ++total;
        }
    }
    return total;
}

std::array<u32, kAssetIssueCodeCount> AssetValidationResult::counts() const {
    std::array<u32, kAssetIssueCodeCount> result{};
    for (const AssetIssue& issue : issues) {
        const usize index = static_cast<usize>(issue.code);
        if (index < result.size()) {
            ++result[index];
        }
    }
    return result;
}

std::vector<AssetIssue> filter_asset_issues(const std::vector<AssetIssue>& issues,
                                            const AssetIssueFilter& filter) {
    std::string needle = filter.path_contains;
    std::transform(needle.begin(), needle.end(), needle.begin(),
                   [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    std::vector<AssetIssue> visible;
    visible.reserve(issues.size());
    for (const AssetIssue& issue : issues) {
        if (filter.code.has_value() && issue.code != *filter.code) {
            continue;
        }
        if (filter.asset.valid() && issue.asset != filter.asset) {
            continue;
        }
        if (!needle.empty()) {
            std::string path = issue.path;
            std::transform(path.begin(), path.end(), path.begin(), [](unsigned char character) {
                return static_cast<char>(std::tolower(character));
            });
            if (path.find(needle) == std::string::npos) {
                continue;
            }
        }
        visible.push_back(issue);
    }
    std::sort(visible.begin(), visible.end(), [](const AssetIssue& a, const AssetIssue& b) {
        if (a.code != b.code) {
            return a.code < b.code;
        }
        if (a.path != b.path) {
            return a.path < b.path;
        }
        return a.detail < b.detail;
    });
    return visible;
}

} // namespace whale::editor
