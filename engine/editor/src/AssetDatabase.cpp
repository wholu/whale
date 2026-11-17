#include "whale/editor/AssetDatabase.h"

#include "whale/core/AtomicFile.h"
#include "whale/editor/ImportPipeline.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <fstream>
#include <map>
#include <set>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace whale::editor {
namespace {

// Process-wide opt-in switch for the ranked matcher. Mirrors the posture of the
// `memory.get` gate: a free function instead of a new config field, so existing
// callers keep their ABI and their byte-identical results.
std::atomic<bool> g_ranked_asset_search_enabled{false};

// the reference PaletteSearchKey-style normalization: case-fold and drop spaces, so queries
// like "delay fx" and "DELAYFX" share one key with a "DelayFX" asset.
std::string palette_search_key(std::string_view text) {
    std::string key;
    key.reserve(text.size());
    for (const char c : text) {
        const unsigned char byte = static_cast<unsigned char>(c);
        if (std::isspace(byte) != 0) {
            continue;
        }
        key.push_back(static_cast<char>(std::tolower(byte)));
    }
    return key;
}

std::string lower_extension(const std::filesystem::path& path) {
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension;
}

bool has_dotdot_component(const std::filesystem::path& path) {
    for (const std::filesystem::path& part : path) {
        if (part == "..") {
            return true;
        }
    }
    return false;
}

std::string normalized_generic(const std::filesystem::path& path) {
    return path.lexically_normal().generic_string();
}

bool readable_file(const std::filesystem::path& path, std::error_code& code) {
    code.clear();
    if (!std::filesystem::is_regular_file(path, code) || code) {
        return false;
    }
    std::ifstream file(path, std::ios::binary);
    return file.good();
}

void add_issue(AssetValidationResult& result, AssetIssueCode code, const asset::AssetId& id, std::string path,
               std::string detail, u64 bytes = 0, u64 budget = 0) {
    AssetIssue issue;
    issue.code = code;
    issue.asset = id;
    issue.path = std::move(path);
    issue.detail = std::move(detail);
    issue.bytes = bytes;
    issue.budget = budget;
    result.issues.push_back(std::move(issue));
}

void sort_issues(AssetValidationResult& result) {
    std::sort(result.issues.begin(), result.issues.end(), [](const AssetIssue& a, const AssetIssue& b) {
        if (a.code != b.code) {
            return a.code < b.code;
        }
        if (a.path != b.path) {
            return a.path < b.path;
        }
        return a.detail < b.detail;
    });
}

} // namespace

std::string_view reimport_state_name(ReimportState state) {
    switch (state) {
    case ReimportState::Unchanged:
        return "unchanged";
    case ReimportState::Changed:
        return "changed";
    case ReimportState::Missing:
        return "missing";
    case ReimportState::Orphaned:
        return "orphaned";
    }
    return "unchanged";
}

std::string_view reimport_reason_name(ReimportReason reason) {
    switch (reason) {
    case ReimportReason::SourceHashChanged:
        return "source_hash_changed";
    case ReimportReason::SourceSizeChanged:
        return "source_size_changed";
    case ReimportReason::ImporterVersionChanged:
        return "importer_version_changed";
    case ReimportReason::OptionsHashMismatch:
        return "options_hash_mismatch";
    case ReimportReason::ProductMissing:
        return "product_missing";
    case ReimportReason::ProductChanged:
        return "product_changed";
    case ReimportReason::ProductUnreadable:
        return "product_unreadable";
    case ReimportReason::SourceMissing:
        return "source_missing";
    case ReimportReason::NoProducts:
        return "no_products";
    case ReimportReason::DanglingRecord:
        return "dangling_record";
    }
    return "dangling_record";
}

void AssetDatabase::set_root(std::filesystem::path root) {
    root_ = std::move(root);
    refresh();
}

void AssetDatabase::refresh() {
    entries_.clear();
    records_.clear();
    sidecar_errors_.clear();
    graph_.clear();
    if (root_.empty()) {
        return;
    }
    std::error_code error;
    if (!std::filesystem::is_directory(root_, error)) {
        return;
    }

    std::filesystem::recursive_directory_iterator iterator(
        root_, std::filesystem::directory_options::skip_permission_denied, error);
    const std::filesystem::recursive_directory_iterator end;
    while (!error && iterator != end) {
        const std::filesystem::directory_entry& entry = *iterator;
        if (entry.is_directory(error)) {
            const std::string name = entry.path().filename().string();
            if (!name.empty() && name.front() == '.') {
                iterator.disable_recursion_pending();
            }
            iterator.increment(error);
            continue;
        }
        if (entry.is_regular_file(error)) {
 // An interrupted atomic write leaves a temp sibling; it is not content and must not
 // appear in the browser or the dependency scan. A temp older than an hour cannot be
 // an in-flight write (the flush+rename publishes within milliseconds), so sweep it.
            if (whale::core::is_atomic_temp(entry.path())) {
                std::error_code time_error;
                const auto written = std::filesystem::last_write_time(entry.path(), time_error);
                if (!time_error &&
                    std::filesystem::file_time_type::clock::now() - written >
                        std::chrono::hours(1)) {
                    std::error_code remove_error;
                    std::filesystem::remove(entry.path(), remove_error);
                }
                iterator.increment(error);
                continue;
            }
            AssetEntry asset;
            asset.path = entry.path();
            asset.relative = std::filesystem::relative(entry.path(), root_, error);
            asset.kind = classify(entry.path());
            asset.size = entry.file_size(error);
            entries_.push_back(std::move(asset));
        }
        iterator.increment(error);
    }

    std::sort(entries_.begin(), entries_.end(), [](const AssetEntry& a, const AssetEntry& b) {
        return a.relative.generic_string() < b.relative.generic_string();
    });
    rebuild_records();
    rebuild_graph();
}

void AssetDatabase::rebuild_records() {
    records_.clear();
    sidecar_errors_.clear();
    std::vector<std::filesystem::path> sidecars;
    for (const AssetEntry& entry : entries_) {
        if (entry.relative.extension() == ".whalemeta") {
            sidecars.push_back(entry.path);
        }
    }
    std::sort(sidecars.begin(), sidecars.end());

    for (const std::filesystem::path& sidecar : sidecars) {
        AssetRecord record;
        std::string error;
        if (!load_asset_meta(sidecar, record.meta, &error)) {
            sidecar_errors_.push_back({sidecar, std::move(error)});
            continue;
        }
        record.meta_path = sidecar;
        record.source_path = resolve_meta_path(record.meta.source_path);
        record.staged_path = resolve_meta_path(record.meta.staged_path);
        record.kind = classify(record.staged_path.empty() ? record.source_path : record.staged_path);
        record.source_exists = std::filesystem::is_regular_file(record.source_path);
        if (record.source_exists) {
            (void)hash_source_file(record.source_path, record.source_hash, record.source_size, nullptr);
        }
        records_.push_back(std::move(record));
    }
    std::sort(records_.begin(), records_.end(), [](const AssetRecord& a, const AssetRecord& b) {
        return a.meta_path.generic_string() < b.meta_path.generic_string();
    });
}

std::filesystem::path AssetDatabase::resolve_meta_path(const std::string& relative) const {
    if (relative.empty()) {
        return {};
    }
    const std::filesystem::path path(relative);
    return path.is_absolute() || path.has_root_name() ? path : root_ / path;
}

std::vector<std::string> AssetDatabase::products_of(const AssetMeta& meta) const {
    std::vector<std::string> products;
    for (const AssetProduct& product : meta.products) {
        if (!product.path.empty()) {
            products.push_back(product.path);
        }
    }
    if (products.empty() && !meta.staged_path.empty()) {
        products.push_back(meta.staged_path);
    }
    std::sort(products.begin(), products.end());
    products.erase(std::unique(products.begin(), products.end()), products.end());
    return products;
}

void AssetDatabase::rebuild_graph() {
    graph_.clear();
    std::unordered_map<std::string, AssetNodeId> product_nodes;

 // Products first so a reference can resolve to the produced file rather than
 // an unrelated source with the same path.
    for (const AssetRecord& record : records_) {
        for (const std::string& product : products_of(record.meta)) {
            const std::string path = normalized_generic(product);
            const AssetNodeId id = graph_.add_node(AssetNodeKind::Product, path, record.meta.id);
            if (id != kInvalidAssetNode) {
                product_nodes.emplace(path, id);
            }
        }
    }

    for (const AssetRecord& record : records_) {
        const std::string source = normalized_generic(
            record.meta.source_path.empty() ? record.meta.staged_path : record.meta.source_path);
        if (source.empty()) {
            continue;
        }
        const AssetNodeId source_node = graph_.add_node(AssetNodeKind::Source, source, record.meta.id);
        for (const std::string& product : products_of(record.meta)) {
            const std::string path = normalized_generic(product);
            const auto found = product_nodes.find(path);
            if (found != product_nodes.end() && source_node != kInvalidAssetNode) {
                (void)graph_.add_edge(source_node, found->second, nullptr);
            }
        }
    }

    for (const AssetRecord& record : records_) {
        const std::vector<std::string> products = products_of(record.meta);
        if (products.empty()) {
            continue;
        }
        const std::string main_path = normalized_generic(products.front());
        const auto main_product = product_nodes.find(main_path);
        if (main_product == product_nodes.end()) {
            continue;
        }
        for (const std::string& reference : record.meta.references) {
            const std::string path = normalized_generic(reference);
            if (path.empty() || path == main_path) {
                continue;
            }
            AssetNodeId target = graph_.find(AssetNodeKind::Product, path);
            if (target == kInvalidAssetNode) {
                target = graph_.find(AssetNodeKind::Source, path);
            }
            if (target == kInvalidAssetNode) {
                target = graph_.add_node(AssetNodeKind::Asset, path, asset::make_asset_id(path));
            }
            if (target != kInvalidAssetNode) {
                (void)graph_.add_edge(main_product->second, target, nullptr);
            }
        }
    }
}

usize AssetDatabase::count(AssetKind kind) const {
    usize total = 0;
    for (const AssetEntry& entry : entries_) {
        if (entry.kind == kind) {
            ++total;
        }
    }
    return total;
}

std::vector<const AssetRecord*> AssetDatabase::records_for(asset::AssetId id) const {
    std::vector<const AssetRecord*> matches;
    for (const AssetRecord& record : records_) {
        if (record.meta.id == id) {
            matches.push_back(&record);
        }
    }
    return matches;
}

ReimportReport AssetDatabase::detect_reimport() const {
    ReimportReport report;
    report.scanned = static_cast<u32>(records_.size());
    for (const AssetRecord& record : records_) {
        ReimportStatus status;
        status.asset = record.meta.id;
        status.meta_path = record.meta_path;
        status.source_path = record.meta.source_path;
        status.staged_path = record.meta.staged_path;

        const std::vector<std::string> products = products_of(record.meta);
        bool any_product = false;
        for (const std::string& product : products) {
            const std::filesystem::path path = resolve_meta_path(product);
            std::error_code code;
            if (std::filesystem::is_regular_file(path, code)) {
                any_product = true;
            }
        }

        if (!record.source_exists || !std::filesystem::is_regular_file(record.source_path)) {
            status.state = any_product ? ReimportState::Missing : ReimportState::Orphaned;
            status.reasons.push_back(any_product ? ReimportReason::SourceMissing
                                                 : ReimportReason::DanglingRecord);
        } else {
            asset::Hash128 source_hash;
            u64 source_size = 0;
            std::string hash_error;
            if (!hash_source_file(record.source_path, source_hash, source_size, &hash_error)) {
                status.state = ReimportState::Missing;
                status.reasons.push_back(ReimportReason::SourceMissing);
            } else {
                if (source_hash != record.meta.content_hash) {
                    status.reasons.push_back(ReimportReason::SourceHashChanged);
                }
                if (source_size != record.meta.source_size) {
                    status.reasons.push_back(ReimportReason::SourceSizeChanged);
                }
                if (record.meta.importer_version != kAssetImporterVersion) {
                    status.reasons.push_back(ReimportReason::ImporterVersionChanged);
                }
                if (record.meta.options_hash != ImportPipeline::options_hash(record.meta.options)) {
                    status.reasons.push_back(ReimportReason::OptionsHashMismatch);
                }
                if (products.empty()) {
                    status.reasons.push_back(ReimportReason::NoProducts);
                }

                for (const AssetProduct& product : record.meta.products) {
                    const std::filesystem::path path = resolve_meta_path(product.path);
                    std::error_code code;
                    if (!std::filesystem::exists(path, code)) {
                        status.reasons.push_back(ReimportReason::ProductMissing);
                        continue;
                    }
                    asset::Hash128 product_hash;
                    u64 product_size = 0;
                    if (!hash_source_file(path, product_hash, product_size, nullptr)) {
                        status.reasons.push_back(ReimportReason::ProductUnreadable);
                    } else if (product_hash != product.hash || product_size != product.size) {
                        status.reasons.push_back(ReimportReason::ProductChanged);
                    }
                }
 // Legacy sidecars have no product list. The implicit staged file
 // still has to exist, otherwise the next cook has nothing to read.
                if (record.meta.products.empty() && !any_product) {
                    status.reasons.push_back(ReimportReason::ProductMissing);
                }
                status.state = status.reasons.empty() ? ReimportState::Unchanged : ReimportState::Changed;
            }
        }

        std::sort(status.reasons.begin(), status.reasons.end());
        status.reasons.erase(std::unique(status.reasons.begin(), status.reasons.end()), status.reasons.end());
        switch (status.state) {
        case ReimportState::Unchanged:
            ++report.unchanged;
            break;
        case ReimportState::Changed:
            ++report.changed;
            break;
        case ReimportState::Missing:
            ++report.missing;
            break;
        case ReimportState::Orphaned:
            ++report.orphaned;
            break;
        }
        report.assets.push_back(std::move(status));
    }
    std::sort(report.assets.begin(), report.assets.end(),
              [](const ReimportStatus& a, const ReimportStatus& b) {
                  return a.meta_path.generic_string() < b.meta_path.generic_string();
              });
    return report;
}

ReimportRun AssetDatabase::reimport(ImportPipeline& pipeline,
                                    const std::vector<std::filesystem::path>& meta_paths,
                                    std::string* error) {
    ReimportRun run;
    std::vector<std::filesystem::path> paths = meta_paths;
    std::sort(paths.begin(), paths.end(), [](const std::filesystem::path& a, const std::filesystem::path& b) {
        return a.generic_string() < b.generic_string();
    });
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
    run.requested = static_cast<u32>(paths.size());
    for (const std::filesystem::path& meta_path : paths) {
        ImportResult result;
        std::string reimport_error;
        if (!pipeline.reimport_meta(meta_path, result, &reimport_error)) {
            ++run.failed;
            run.errors.push_back(meta_path.generic_string() + ": " + reimport_error);
            if (error != nullptr && error->empty()) {
 *error = reimport_error;
            }
            continue;
        }
        if (result.reimported) {
            ++run.reimported;
            run.reimported_meta.push_back(meta_path);
        } else {
            ++run.skipped;
        }
    }
 // Products may have been replaced even when a later record failed, so always
 // refresh the index and graph before returning.
    refresh();
    return run;
}

ReimportRun AssetDatabase::reimport_changed(ImportPipeline& pipeline, std::string* error) {
    const ReimportReport report = detect_reimport();
    std::vector<std::filesystem::path> changed;
    for (const ReimportStatus& status : report.assets) {
        if (status.needs_reimport()) {
            changed.push_back(status.meta_path);
        }
    }
    return reimport(pipeline, changed, error);
}

ReimportRun AssetDatabase::reimport_changed_with_dependents(ImportPipeline& pipeline,
                                                            std::string* error) {
 // Wave 0 is exactly the set reimport_changed() would run; wave k+1 holds the
 // records whose references name a product a wave-k reimport rebuilt. reimport()
 // refreshes the index and graph before returning, so a dependent always
 // stages against the products its predecessors wrote in the same call.
    ReimportRun run;
    std::unordered_set<std::string> visited;

    const ReimportReport report = detect_reimport();
    std::vector<std::filesystem::path> frontier;
    for (const ReimportStatus& status : report.assets) {
        if (status.needs_reimport()) {
            frontier.push_back(status.meta_path);
        }
    }

    while (!frontier.empty()) {
        const ReimportRun wave = reimport(pipeline, frontier, error);
        run.requested += wave.requested;
        run.reimported += wave.reimported;
        run.skipped += wave.skipped;
        run.failed += wave.failed;
        run.errors.insert(run.errors.end(), wave.errors.begin(), wave.errors.end());
        run.reimported_meta.insert(run.reimported_meta.end(), wave.reimported_meta.begin(),
                                   wave.reimported_meta.end());
        for (const std::filesystem::path& meta_path : frontier) {
            visited.insert(meta_path.generic_string());
        }

 // Only rebuilt products ripple: a skipped record kept its products and a
 // failed one must not cook dependents against its stale output.
        std::unordered_map<std::string, const AssetRecord*> record_by_meta;
        std::unordered_map<std::string, std::vector<const AssetRecord*>> referencer_index;
        for (const AssetRecord& record : records_) {
            record_by_meta.emplace(record.meta_path.generic_string(), &record);
            for (const std::string& reference : record.meta.references) {
                referencer_index[normalized_generic(reference)].push_back(&record);
            }
        }

        std::vector<std::filesystem::path> next;
        for (const std::filesystem::path& meta_path : wave.reimported_meta) {
            const auto found = record_by_meta.find(meta_path.generic_string());
            if (found == record_by_meta.end()) {
                continue;
            }
            const std::string reimported_key = meta_path.generic_string();
            for (const std::string& product : products_of(found->second->meta)) {
                const auto dependents = referencer_index.find(normalized_generic(product));
                if (dependents == referencer_index.end()) {
                    continue;
                }
                for (const AssetRecord* dependent : dependents->second) {
                    const std::string key = dependent->meta_path.generic_string();
 // A record referencing its own product (a mesh and its buffer)
 // is not its own dependent, and the visited set keeps a
 // reference cycle from passing any record twice.
                    if (key != reimported_key && visited.insert(key).second) {
                        next.push_back(dependent->meta_path);
                    }
                }
            }
        }
        std::sort(next.begin(), next.end(), [](const std::filesystem::path& a,
                                               const std::filesystem::path& b) {
            return a.generic_string() < b.generic_string();
        });
        next.erase(std::unique(next.begin(), next.end(),
                               [](const std::filesystem::path& a, const std::filesystem::path& b) {
                                   return a.generic_string() == b.generic_string();
                               }),
                   next.end());
        frontier = std::move(next);
    }
    return run;
}

AssetValidationResult AssetDatabase::validate(const AssetValidationOptions& options) const {
    AssetValidationResult result;

    for (const SidecarError& failure : sidecar_errors_) {
        std::string path = failure.path.generic_string();
        const std::filesystem::path relative = std::filesystem::relative(failure.path, root_);
        if (!relative.empty()) {
            path = relative.generic_string();
        }
        add_issue(result, AssetIssueCode::ParseError, {}, path, failure.message);
    }

    const auto path_is_contained = [this](const std::string& text) {
        if (text.empty()) {
            return true;
        }
        const std::filesystem::path path(text);
        if (has_dotdot_component(path)) {
            return false;
        }
        if (path.is_absolute() || path.has_root_name()) {
            return ImportPipeline::is_within(root_, path);
        }
        return ImportPipeline::is_within(root_, (root_ / path).lexically_normal());
    };

    std::map<asset::AssetId, std::string> first_id_path;
    for (const AssetRecord& record : records_) {
        const std::string record_path =
            record.meta.staged_path.empty() ? record.meta.source_path : record.meta.staged_path;
        if (!record.meta.id.valid()) {
            add_issue(result, AssetIssueCode::DuplicateId, record.meta.id, record_path, "invalid asset id");
        } else {
            const auto inserted = first_id_path.emplace(record.meta.id, record_path);
            if (!inserted.second) {
                add_issue(result, AssetIssueCode::DuplicateId, record.meta.id, record_path,
                          "duplicate asset id also used by '" + inserted.first->second + "'");
            }
        }

 // The original source may legitimately live outside the project (a
 // dropped file). Path containment applies to everything the importer
 // writes: staged product and reference paths.
        const std::vector<std::pair<std::string, const char*>> paths = {
            {record.meta.staged_path, "staged"},
        };
        for (const auto& [path, field] : paths) {
            if (!path.empty() && !path_is_contained(path)) {
                add_issue(result, AssetIssueCode::PathTraversal, record.meta.id, path,
                          std::string(field) + " path escapes the asset root");
            }
        }
        for (const AssetProduct& product : record.meta.products) {
            if (!product.path.empty() && !path_is_contained(product.path)) {
                add_issue(result, AssetIssueCode::PathTraversal, record.meta.id, product.path,
                          "product path escapes the asset root");
            }
        }
        for (const std::string& reference : record.meta.references) {
            if (!reference.empty() && !path_is_contained(reference)) {
                add_issue(result, AssetIssueCode::PathTraversal, record.meta.id, reference,
                          "reference path escapes the asset root");
            }
        }

        std::error_code source_code;
        const bool source_exists = std::filesystem::is_regular_file(record.source_path, source_code);
        if (!source_exists) {
            add_issue(result, AssetIssueCode::MissingSource, record.meta.id, record.meta.source_path,
                      "source file is missing");
        } else {
            const u64 source_size = std::filesystem::file_size(record.source_path, source_code);
            if (options.max_source_bytes != 0 && !source_code && source_size > options.max_source_bytes) {
                add_issue(result, AssetIssueCode::BudgetOverrun, record.meta.id, record.meta.source_path,
                          "source size exceeds the per-asset budget", source_size, options.max_source_bytes);
            }
        }

        const std::vector<std::string> products = products_of(record.meta);
        if (products.size() > options.max_products_per_asset && options.max_products_per_asset != 0) {
            add_issue(result, AssetIssueCode::BudgetOverrun, record.meta.id, record_path,
                      "product count exceeds the per-asset budget", products.size(),
                      options.max_products_per_asset);
        }
        for (const std::string& product : products) {
            const std::filesystem::path path = resolve_meta_path(product);
            std::error_code code;
            if (!std::filesystem::exists(path, code)) {
                add_issue(result, AssetIssueCode::MissingProduct, record.meta.id, product,
                          "staged product is missing");
                continue;
            }
            std::error_code read_code;
            if (!readable_file(path, read_code)) {
                add_issue(result, AssetIssueCode::UnreadableProduct, record.meta.id, product,
                          "staged product is not a readable regular file");
                continue;
            }
            const u64 size = std::filesystem::file_size(path, code);
            if (code) {
                add_issue(result, AssetIssueCode::UnreadableProduct, record.meta.id, product,
                          "staged product size is unreadable");
                continue;
            }
            if (options.max_product_bytes != 0 && size > options.max_product_bytes) {
                add_issue(result, AssetIssueCode::BudgetOverrun, record.meta.id, product,
                          "product size exceeds the per-product budget", size, options.max_product_bytes);
            }
        }

        if (record.meta.references.size() > options.max_dependencies_per_asset &&
            options.max_dependencies_per_asset != 0) {
            add_issue(result, AssetIssueCode::BudgetOverrun, record.meta.id, record_path,
                      "dependency count exceeds the per-asset budget", record.meta.references.size(),
                      options.max_dependencies_per_asset);
        }
        for (const std::string& reference : record.meta.references) {
            const std::filesystem::path path = resolve_meta_path(reference);
            std::error_code code;
            if (reference.empty() || !std::filesystem::is_regular_file(path, code)) {
                add_issue(result, AssetIssueCode::BrokenDependency, record.meta.id, reference,
                          "referenced asset is missing or unreadable");
            }
        }
    }

    if (options.max_total_product_bytes != 0) {
        u64 total = 0;
        for (const AssetRecord& record : records_) {
            for (const std::string& product : products_of(record.meta)) {
                const std::filesystem::path path = resolve_meta_path(product);
                std::error_code code;
                if (!std::filesystem::is_regular_file(path, code)) {
                    continue;
                }
                const u64 size = std::filesystem::file_size(path, code);
                if (!code) {
                    total += size;
                }
            }
        }
        if (total > options.max_total_product_bytes) {
            add_issue(result, AssetIssueCode::BudgetOverrun, {}, {},
                      "total product bytes exceed the project budget", total,
                      options.max_total_product_bytes);
        }
    }

    const GraphValidation graph_validation = graph_.validate();
    for (const GraphDiagnostic& diagnostic : graph_validation.issues) {
        if (diagnostic.issue == GraphIssue::Cycle) {
            add_issue(result, AssetIssueCode::Cycle, diagnostic.asset, diagnostic.path, diagnostic.detail);
        }
    }

    sort_issues(result);
    return result;
}

AssetKind AssetDatabase::classify(const std::filesystem::path& path) {
    const std::string extension = lower_extension(path);
    if (extension == ".gltf" || extension == ".glb") {
        return AssetKind::Gltf;
    }
    if (extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".tga" ||
        extension == ".hdr") {
        return AssetKind::Image;
    }
    if (extension == ".scene") {
        return AssetKind::Scene;
    }
    if (extension == ".prefab") {
        return AssetKind::Prefab;
    }
    if (extension == ".mat") {
        return AssetKind::Material;
    }
    if (extension == ".txt" || extension == ".md" || extension == ".json") {
        return AssetKind::Text;
    }
    return AssetKind::Unknown;
}

std::string_view AssetDatabase::kind_name(AssetKind kind) {
    switch (kind) {
    case AssetKind::Gltf:
        return "Mesh";
    case AssetKind::Image:
        return "Image";
    case AssetKind::Scene:
        return "Scene";
    case AssetKind::Prefab:
        return "Prefab";
    case AssetKind::Material:
        return "Material";
    case AssetKind::Text:
        return "Text";
    case AssetKind::Unknown:
        return "File";
    }
    return "File";
}

void set_ranked_asset_search_enabled(bool enabled) noexcept {
    g_ranked_asset_search_enabled.store(enabled, std::memory_order_relaxed);
}

bool ranked_asset_search_enabled() noexcept {
    return g_ranked_asset_search_enabled.load(std::memory_order_relaxed);
}




// otherwise sort past a caller's cutoff (a limit/N visible-items window).
//
// For each candidate:
// reference key = full relative path (also the displayed text),
// menu name = filename stem.
// Keys are normalized with palette_search_key. An entry is included when the
// normalized query appears in either the menu name or the reference key, then
// placed in the first matching bucket:
// 0: menu name == query or reference key == query
// 1: menu name starts with query
// 2: every other substring match
// Buckets are concatenated in order and candidate/palette order is stable
// inside each bucket, so a cutoff keeps the most relevant entries.
std::vector<const AssetEntry*> ranked_asset_entries(
    const std::vector<const AssetEntry*>& candidates, std::string_view query) {
    const std::string needle = palette_search_key(query);
    if (needle.empty()) {
 // No ranking meaning for an empty key; keep the incoming path order.
        return candidates;
    }

    std::vector<const AssetEntry*> exact;
    std::vector<const AssetEntry*> prefix;
    std::vector<const AssetEntry*> substring;
    exact.reserve(candidates.size());
    for (const AssetEntry* entry : candidates) {
        if (entry == nullptr) {
            continue;
        }
        const std::string reference = palette_search_key(entry->relative.generic_string());
        const std::string menu = palette_search_key(entry->relative.stem().generic_string());
        if (menu == needle || reference == needle) {
            exact.push_back(entry);
        } else if (menu.rfind(needle, 0) == 0) {
            prefix.push_back(entry);
        } else if (menu.find(needle) != std::string::npos ||
                   reference.find(needle) != std::string::npos) {
            substring.push_back(entry);
        }
    }
    exact.insert(exact.end(), prefix.begin(), prefix.end());
    exact.insert(exact.end(), substring.begin(), substring.end());
    return exact;
}

} // namespace whale::editor
