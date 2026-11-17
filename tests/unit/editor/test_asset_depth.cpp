#include "whale/editor/AssetDatabase.h"
#include "whale/editor/AssetGraph.h"
#include "whale/editor/AssetMeta.h"
#include "whale/editor/AssetValidation.h"
#include "whale/editor/ImportPipeline.h"
#include "whale/editor/ImportSettingsSession.h"
#include "whale/editor/ThumbnailCache.h"
#include "whale/editor/UndoStack.h"
#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

namespace fs = std::filesystem;

std::string unique_suffix() {
    static u64 counter = 0;
    ++counter;
    return std::to_string(
               static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count())) +
           "_" + std::to_string(counter);
}

struct TempDir {
    fs::path path;

    explicit TempDir(const std::string& name) {
        path = fs::temp_directory_path() / ("whale_depth_" + name + "_" + unique_suffix());
        std::error_code code;
        fs::remove_all(path, code);
        fs::create_directories(path, code);
    }
    ~TempDir() {
        std::error_code code;
        fs::remove_all(path, code);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

fs::path data_file(const char* name) {
    return test::absolute_path(WHALE_TEST_COOK_DATA_DIR) / name;
}

bool write_text(const fs::path& path, std::string_view text) {
    std::error_code code;
    fs::create_directories(path.parent_path(), code);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    return file.good();
}

std::string read_text(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return std::string{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

bool copy_asset_file(const fs::path& source, const fs::path& destination) {
    std::error_code code;
    fs::create_directories(destination.parent_path(), code);
    fs::copy_file(source, destination, fs::copy_options::overwrite_existing, code);
    return !code;
}

void write_sidecar(const fs::path& root, const asset::AssetId& id, std::string name, std::string source,
                   std::string staged, std::vector<std::string> products,
                   std::vector<std::string> references) {
    AssetMeta meta;
    meta.name = std::move(name);
    meta.id = id;
    meta.source_path = std::move(source);
    meta.staged_path = std::move(staged);
    meta.importer = "mesh";
    meta.importer_version = 1;
    meta.options_hash = ImportPipeline::options_hash(meta.options);
    for (const std::string& product : products) {
        AssetProduct entry;
        entry.path = product;
        entry.hash = asset::hash128(product);
        entry.size = 1;
        meta.products.push_back(std::move(entry));
    }
    meta.references = std::move(references);
    // The sidecar name is independent of the recorded staged path so the
    // traversal fixture can keep a malicious path inside a scanned sidecar.
    const std::string sidecar_name = meta.name + ".whalemeta";
    write_text(root / sidecar_name, serialize_asset_meta(meta));
}

const ReimportStatus* find_status(const ReimportReport& report, std::string_view staged) {
    for (const ReimportStatus& status : report.assets) {
        if (status.staged_path == staged) {
            return &status;
        }
    }
    return nullptr;
}

bool has_reason(const ReimportStatus& status, ReimportReason reason) {
    return std::find(status.reasons.begin(), status.reasons.end(), reason) != status.reasons.end();
}

} // namespace

TEST_CASE(editor_asset_sidecar_products_references_and_settings_round_trip) {
    AssetMeta meta;
    meta.name = "cube";
    meta.id = asset::make_asset_id("cube");
    meta.source_path = "imported/cube.gltf";
    meta.staged_path = "imported/cube.gltf";
    meta.importer = "mesh";
    meta.options.material.material_class = MaterialClass::Unlit;
    meta.options.mesh.lod_bias = 0.75f;
    meta.options_hash = ImportPipeline::options_hash(meta.options);
    meta.products.push_back({"imported/cube.gltf", asset::hash128("gltf"), 12});
    meta.products.push_back({"imported/cube.bin", asset::hash128("bin"), 34});
    meta.references.push_back("imported/cube.bin");

    const std::string text = serialize_asset_meta(meta);
    CHECK(text.find("product=imported/cube.gltf|") != std::string::npos);
    CHECK(text.find("reference=imported/cube.bin") != std::string::npos);
    CHECK(text.find("option.material.class=unlit") != std::string::npos);
    CHECK(text.find("option.mesh.lod_bias=") != std::string::npos);

    AssetMeta parsed;
    std::string error;
    REQUIRE(parse_asset_meta(text, parsed, &error));
    CHECK(error.empty());
    REQUIRE(parsed.products.size() == 2);
    CHECK(parsed.products[0].path == "imported/cube.gltf");
    CHECK(parsed.products[0].hash == asset::hash128("gltf"));
    CHECK(parsed.products[0].size == 12);
    CHECK(parsed.products[1].path == "imported/cube.bin");
    REQUIRE(parsed.references.size() == 1);
    CHECK(parsed.references.front() == "imported/cube.bin");
    CHECK(parsed.options.material.material_class == MaterialClass::Unlit);
    CHECK_NEAR(parsed.options.mesh.lod_bias, 0.75, 1.0e-6);
    CHECK(parsed.options_hash == meta.options_hash);
}

TEST_CASE(editor_asset_graph_edges_reverse_cycles_and_stable_order) {
    AssetGraph graph;
    const asset::AssetId source_id = asset::make_asset_id("source");
    const asset::AssetId texture_id = asset::make_asset_id("texture");

    const AssetNodeId source = graph.add_node(AssetNodeKind::Source, "a/source.gltf", source_id);
    const AssetNodeId product = graph.add_node(AssetNodeKind::Product, "a/source.gltf", source_id);
    const AssetNodeId texture = graph.add_node(AssetNodeKind::Asset, "b/texture.png", texture_id);
    REQUIRE(source != kInvalidAssetNode);
    REQUIRE(product != kInvalidAssetNode);
    REQUIRE(texture != kInvalidAssetNode);
    CHECK(source != product);

    REQUIRE(graph.add_edge(source, product));
    REQUIRE(graph.add_edge(product, texture));

    const GraphCounts counts = graph.counts();
    CHECK(counts.sources == 1);
    CHECK(counts.products == 1);
    CHECK(counts.assets == 1);
    CHECK(counts.edges == 2);
    CHECK(counts.roots == 1);
    CHECK(counts.leaves == 1);

    REQUIRE(graph.dependencies(source).size() == 1);
    CHECK(graph.dependencies(source).front() == product);
    REQUIRE(graph.referencers(texture).size() == 1);
    CHECK(graph.referencers(texture).front() == product);

    const std::vector<AssetNodeId> order = graph.topological_order();
    REQUIRE(order.size() == 3);
    CHECK(order[0] == source);
    CHECK(order[1] == product);
    CHECK(order[2] == texture);

    const GraphValidation clean = graph.validate();
    CHECK(clean.ok());
    CHECK(clean.cycle_count == 0);

    // Same (kind, path) is one node; the graph never grows duplicate entries
    // during a refresh.
    CHECK(graph.add_node(AssetNodeKind::Asset, "b/texture.png", texture_id) == texture);

    REQUIRE(graph.add_edge(texture, source));
    const GraphValidation cyclic = graph.validate();
    CHECK(!cyclic.ok());
    CHECK(cyclic.cycle_count >= 1);
    CHECK(!cyclic.cycle.empty());
    CHECK(graph.topological_order().size() < 3);
}

TEST_CASE(editor_asset_database_builds_graph_from_imported_sidecars) {
    TempDir temp("db_graph");
    const fs::path root = temp.path / "assets";
    fs::create_directories(root);

    ImportPipeline pipeline;
    pipeline.set_root(root);
    ImportRequest png_request;
    png_request.source = data_file("checker.png");
    png_request.destination = "imported";
    png_request.name = "checker";
    ImportResult png_result;
    std::string error;
    REQUIRE(pipeline.import_file(png_request, png_result, &error));

    ImportRequest mesh_request;
    mesh_request.source = data_file("cube.gltf");
    mesh_request.destination = "imported";
    mesh_request.name = "cube";
    ImportResult mesh_result;
    REQUIRE(pipeline.import_file(mesh_request, mesh_result, &error));
    REQUIRE(!mesh_result.meta.products.empty());

    AssetDatabase database;
    database.set_root(root);
    REQUIRE(database.records().size() == 2);
    CHECK(database.sidecar_errors().empty());

    const AssetGraph& graph = database.graph();
    const GraphCounts counts = graph.counts();
    CHECK(counts.sources == 2);
    CHECK(counts.products >= 3);
    CHECK(counts.edges >= counts.products);

    const AssetRecord* cube_record = nullptr;
    for (const AssetRecord& record : database.records()) {
        if (record.meta.staged_path == "imported/cube.gltf") {
            cube_record = &record;
        }
    }
    REQUIRE(cube_record != nullptr);
    const std::string source_path =
        std::filesystem::path(cube_record->meta.source_path).lexically_normal().generic_string();
    const AssetNodeId source = graph.find(AssetNodeKind::Source, source_path);
    REQUIRE(source != kInvalidAssetNode);
    const AssetNodeId product = graph.find(AssetNodeKind::Product, "imported/cube.gltf");
    REQUIRE(product != kInvalidAssetNode);
    const std::vector<AssetNodeId>& dependencies = graph.dependencies(source);
    CHECK(std::find(dependencies.begin(), dependencies.end(), product) != dependencies.end());

    const std::vector<AssetNodeId>& source_referencers = graph.referencers(product);
    CHECK(std::find(source_referencers.begin(), source_referencers.end(), source) !=
          source_referencers.end());

    // The staged .bin is both a product of the source and a referenced asset of
    // the main glTF product.
    const AssetNodeId binary = graph.find(AssetNodeKind::Product, "imported/cube.bin");
    REQUIRE(binary != kInvalidAssetNode);
    CHECK(!graph.referencers(binary).empty());

    const GraphValidation validation = graph.validate();
    CHECK(validation.ok());
    CHECK(database.validate().ok());
}

TEST_CASE(editor_asset_reimport_matrix_and_affected_products_only) {
    TempDir temp("reimport_matrix");
    const fs::path root = temp.path / "assets";
    const fs::path source_dir = temp.path / "source";
    fs::create_directories(root);
    fs::create_directories(source_dir);
    const fs::path png_source = source_dir / "maybe.png";
    REQUIRE(copy_asset_file(data_file("checker.png"), png_source));
    const fs::path mesh_source = source_dir / "cube.gltf";
    REQUIRE(copy_asset_file(data_file("cube.gltf"), mesh_source));
    REQUIRE(copy_asset_file(data_file("cube.bin"), source_dir / "cube.bin"));

    ImportPipeline pipeline;
    pipeline.set_root(root);

    ImportRequest png_request;
    png_request.source = png_source;
    png_request.destination = "imported";
    png_request.name = "maybe";
    ImportResult png_result;
    std::string error;
    REQUIRE(pipeline.import_file(png_request, png_result, &error));
    const asset::AssetId png_id = png_result.meta.id;

    ImportRequest mesh_request;
    mesh_request.source = mesh_source;
    mesh_request.destination = "imported";
    mesh_request.name = "cube";
    mesh_request.conflict = ConflictPolicy::KeepBoth;
    ImportResult mesh_result;
    REQUIRE(pipeline.import_file(mesh_request, mesh_result, &error));
    const asset::AssetId mesh_id = mesh_result.meta.id;
    REQUIRE(!mesh_result.meta.products.empty());

    AssetDatabase database;
    database.set_root(root);
    ReimportReport report = database.detect_reimport();
    CHECK(report.scanned == 2);
    CHECK(report.unchanged == 2);
    CHECK(report.changed == 0);
    CHECK(report.missing == 0);
    CHECK(report.orphaned == 0);

    // A modified product alone is a reimport because the recorded hash no longer
    // matches, even though the source is untouched.
    {
        std::ofstream product(png_result.staged_path, std::ios::binary | std::ios::app);
        product.put('\n');
    }
    database.refresh();
    report = database.detect_reimport();
    const ReimportStatus* changed = find_status(report, "imported/maybe.png");
    REQUIRE(changed != nullptr);
    CHECK(changed->state == ReimportState::Changed);
    CHECK(has_reason(*changed, ReimportReason::ProductChanged));
    CHECK(report.changed == 1);

    ReimportRun run = database.reimport_changed(pipeline, &error);
    CHECK(run.requested == 1);
    CHECK(run.reimported == 1);
    CHECK(run.failed == 0);

    AssetMeta after_product;
    REQUIRE(load_asset_meta(png_result.meta_path, after_product, &error));
    CHECK(after_product.id == png_id);
    CHECK(after_product.reimport_count == 1);
    asset::Hash128 product_hash;
    u64 product_size = 0;
    REQUIRE(hash_source_file(png_result.staged_path, product_hash, product_size));
    CHECK(product_hash == after_product.content_hash);

    // The untouched mesh sidecar keeps its id and counter.
    AssetMeta mesh_before;
    REQUIRE(load_asset_meta(mesh_result.meta_path, mesh_before, &error));
    CHECK(mesh_before.id == mesh_id);
    CHECK(mesh_before.reimport_count == 0);

    // Importer version drift is detected independently of the source bytes.
    {
        std::string sidecar = read_text(mesh_result.meta_path);
        const std::size_t position = sidecar.find("importer_version=1");
        REQUIRE(position != std::string::npos);
        sidecar.replace(position, std::string("importer_version=1").size(), "importer_version=0");
        REQUIRE(write_text(mesh_result.meta_path, sidecar));
    }
    database.refresh();
    report = database.detect_reimport();
    const ReimportStatus* versioned = find_status(report, "imported/cube.gltf");
    REQUIRE(versioned != nullptr);
    CHECK(versioned->state == ReimportState::Changed);
    CHECK(has_reason(*versioned, ReimportReason::ImporterVersionChanged));

    run = database.reimport(pipeline, {mesh_result.meta_path}, &error);
    CHECK(run.reimported == 1);
    AssetMeta mesh_after;
    REQUIRE(load_asset_meta(mesh_result.meta_path, mesh_after, &error));
    CHECK(mesh_after.id == mesh_id);
    CHECK(mesh_after.importer_version == kAssetImporterVersion);

    // Missing keeps the product visible; orphaned has neither a source nor a
    // staged product left.
    {
        std::error_code code;
        fs::remove(png_source, code);
    }
    database.refresh();
    report = database.detect_reimport();
    const ReimportStatus* missing = find_status(report, "imported/maybe.png");
    REQUIRE(missing != nullptr);
    CHECK(missing->state == ReimportState::Missing);
    CHECK(has_reason(*missing, ReimportReason::SourceMissing));

    // Remove the mesh source and every staged product so only the sidecar is
    // left; that record is orphaned rather than merely missing.
    {
        std::error_code code;
        fs::remove(mesh_source, code);
        fs::remove(source_dir / "cube.bin", code);
        fs::remove(mesh_result.staged_path, code);
        std::filesystem::path sidecar = mesh_result.staged_path;
        sidecar += ".whalemeta";
        for (const AssetProduct& product : mesh_result.meta.products) {
            fs::remove(root / product.path, code);
        }
        CHECK(fs::is_regular_file(sidecar));
    }
    database.refresh();
    report = database.detect_reimport();
    const ReimportStatus* orphaned = find_status(report, "imported/cube.gltf");
    REQUIRE(orphaned != nullptr);
    CHECK(orphaned->state == ReimportState::Orphaned);
    CHECK(has_reason(*orphaned, ReimportReason::DanglingRecord));
    CHECK(report.orphaned == 1);
}

TEST_CASE(editor_asset_reimport_changed_with_dependents_recooks_referencers) {
    TempDir temp("reimport_dependents");
    const fs::path root = temp.path / "assets";
    const fs::path source_dir = temp.path / "source";
    fs::create_directories(root);
    fs::create_directories(source_dir);
    REQUIRE(copy_asset_file(data_file("checker.png"), source_dir / "maybe.png"));
    REQUIRE(copy_asset_file(data_file("cube.gltf"), source_dir / "cube.gltf"));
    REQUIRE(copy_asset_file(data_file("cube.bin"), source_dir / "cube.bin"));

    ImportPipeline pipeline;
    pipeline.set_root(root);

    ImportRequest png_request;
    png_request.source = source_dir / "maybe.png";
    png_request.destination = "imported";
    png_request.name = "maybe";
    ImportResult png_result;
    std::string error;
    REQUIRE(pipeline.import_file(png_request, png_result, &error));

    ImportRequest mesh_request;
    mesh_request.source = source_dir / "cube.gltf";
    mesh_request.destination = "imported";
    mesh_request.name = "cube";
    ImportResult mesh_result;
    REQUIRE(pipeline.import_file(mesh_request, mesh_result, &error));

    // References are normally derived by the importer, but a texture referenced
    // by a staged mesh is the same shape. Point the png record at the mesh's
    // buffer product so the png becomes a dependent of the mesh record.
    std::string png_sidecar = read_text(png_result.meta_path);
    REQUIRE(png_sidecar.find("reference=") == std::string::npos);
    png_sidecar += "reference=imported/cube.bin\n";
    REQUIRE(write_text(png_result.meta_path, png_sidecar));

    AssetDatabase database;
    database.set_root(root);
    database.refresh();
    REQUIRE(database.records().size() == 2);

    // The graph sees the png product as a referencer of the buffer product.
    const AssetNodeId binary = database.graph().find(AssetNodeKind::Product, "imported/cube.bin");
    REQUIRE(binary != kInvalidAssetNode);
    const AssetNodeId png_product =
        database.graph().find(AssetNodeKind::Product, "imported/maybe.png");
    REQUIRE(png_product != kInvalidAssetNode);
    const std::vector<AssetNodeId>& buffer_referencers = database.graph().referencers(binary);
    CHECK(std::find(buffer_referencers.begin(), buffer_referencers.end(), png_product) !=
          buffer_referencers.end());

    // A clean tree is a no-op.
    ReimportRun run = database.reimport_changed_with_dependents(pipeline, &error);
    CHECK(run.requested == 0);
    CHECK(run.reimported == 0);
    CHECK(run.failed == 0);
    CHECK(error.empty());

    const auto corrupt_buffer = [&root, &mesh_result]() {
        for (const AssetProduct& product : mesh_result.meta.products) {
            if (fs::path(product.path).extension() == ".bin") {
                std::ofstream staged(root / product.path, std::ios::binary | std::ios::app);
                staged.put('\n');
                return staged.good();
            }
        }
        return false;
    };

    // A corrupted staged buffer changes only the mesh record: detect sees the
    // png as Unchanged because its own source and product still match.
    REQUIRE(corrupt_buffer());
    database.refresh();
    ReimportReport report = database.detect_reimport();
    CHECK(report.changed == 1);
    const ReimportStatus* png_status = find_status(report, "imported/maybe.png");
    REQUIRE(png_status != nullptr);
    CHECK(png_status->state == ReimportState::Unchanged);

    // The flat reimport therefore requests only the mesh record; the png is
    // left cooked against the corrupt buffer. This is the documented gap the
    // dependent-aware path closes.
    run = database.reimport_changed(pipeline, &error);
    CHECK(run.requested == 1);
    CHECK(run.reimported == 1);

    // Corrupt again so the dependent-aware path sees the same change.
    REQUIRE(corrupt_buffer());
    database.refresh();
    report = database.detect_reimport();
    CHECK(report.changed == 1);

    error.clear();
    run = database.reimport_changed_with_dependents(pipeline, &error);
    CHECK(run.requested == 2);
    CHECK(run.reimported == 1);
    CHECK(run.skipped == 1);
    CHECK(run.failed == 0);
    CHECK(error.empty());
    REQUIRE(run.reimported_meta.size() == 1);
    CHECK(run.reimported_meta.front() == mesh_result.meta_path);

    // The png was passed to the pipeline but its own source and product still
    // match, so it is skipped and its sidecar counter never moves.
    AssetMeta png_after;
    REQUIRE(load_asset_meta(png_result.meta_path, png_after, &error));
    CHECK(png_after.reimport_count == 0);
}

TEST_CASE(editor_asset_reimport_changed_with_dependents_reports_failed_dependent) {
    TempDir temp("reimport_dependents_failed");
    const fs::path root = temp.path / "assets";
    const fs::path source_dir = temp.path / "source";
    fs::create_directories(root);
    fs::create_directories(source_dir);
    REQUIRE(copy_asset_file(data_file("checker.png"), source_dir / "maybe.png"));
    REQUIRE(copy_asset_file(data_file("cube.gltf"), source_dir / "cube.gltf"));
    REQUIRE(copy_asset_file(data_file("cube.bin"), source_dir / "cube.bin"));

    ImportPipeline pipeline;
    pipeline.set_root(root);

    ImportRequest png_request;
    png_request.source = source_dir / "maybe.png";
    png_request.destination = "imported";
    png_request.name = "maybe";
    ImportResult png_result;
    std::string error;
    REQUIRE(pipeline.import_file(png_request, png_result, &error));

    ImportRequest mesh_request;
    mesh_request.source = source_dir / "cube.gltf";
    mesh_request.destination = "imported";
    mesh_request.name = "cube";
    ImportResult mesh_result;
    REQUIRE(pipeline.import_file(mesh_request, mesh_result, &error));

    std::string png_sidecar = read_text(png_result.meta_path);
    png_sidecar += "reference=imported/cube.bin\n";
    REQUIRE(write_text(png_result.meta_path, png_sidecar));

    AssetDatabase database;
    database.set_root(root);
    database.refresh();
    REQUIRE(database.records().size() == 2);

    // The dependent's source disappears before the wave runs: the record is
    // still requested (only rebuilt products ripple into the wave set), but the
    // pipeline must fail it without losing the upstream reimport or crashing.
    std::error_code code;
    fs::remove(source_dir / "maybe.png", code);
    for (const AssetProduct& product : mesh_result.meta.products) {
        if (fs::path(product.path).extension() == ".bin") {
            std::ofstream staged(root / product.path, std::ios::binary | std::ios::app);
            staged.put('\n');
            REQUIRE(staged.good());
        }
    }
    database.refresh();

    ReimportReport report = database.detect_reimport();
    CHECK(report.changed == 1);
    CHECK(report.missing == 1);

    ReimportRun run = database.reimport_changed_with_dependents(pipeline, &error);
    CHECK(run.requested == 2);
    CHECK(run.reimported == 1);
    CHECK(run.skipped == 0);
    CHECK(run.failed == 1);
    REQUIRE(run.errors.size() == 1);
    CHECK(error.find("source file is missing") != std::string::npos);
}

TEST_CASE(editor_asset_thumbnail_cache_key_hit_and_eviction) {
    TempDir temp("thumbs");
    ThumbnailCache cache(temp.path / "thumbs");
    ThumbnailCacheLimits limits;
    limits.max_memory_bytes = 32 * 32 * 4;
    limits.max_entries = 1;
    limits.max_disk_bytes = 0; // count-bound disk cache
    limits.max_disk_files = 1;
    cache.set_limits(limits);

    const asset::AssetId id = asset::make_asset_id("thumb");
    const ThumbnailKey first{id, asset::hash128("same-content"), 100};
    const ThumbnailKey second{id, asset::hash128("same-content"), 200};
    CHECK(cache.path_for(first) != cache.path_for(second));

    const ThumbnailImage generated = cache.get_or_generate(first, AssetKind::Gltf, 32);
    REQUIRE(generated.valid());
    ThumbnailCacheStats stats = cache.stats();
    CHECK(stats.generations == 1);
    CHECK(stats.misses == 1);

    const ThumbnailImage again = cache.get_or_generate(first, AssetKind::Gltf, 32);
    CHECK(again.rgba == generated.rgba);
    stats = cache.stats();
    CHECK(stats.generations == 1);
    CHECK(stats.hits >= 1);

    const ThumbnailImage other = cache.get_or_generate(second, AssetKind::Gltf, 32);
    REQUIRE(other.valid());
    stats = cache.stats();
    CHECK(stats.memory_entries <= 1);
    CHECK(stats.memory_evictions >= 1);
    CHECK(stats.disk_files <= 1);
    CHECK(stats.disk_evictions >= 1);
    CHECK(stats.generations == 2);

    // A second cache instance starts with an empty memory tier and reads the
    // surviving disk file without generating anything.
    ThumbnailCache fresh(temp.path / "thumbs");
    ThumbnailImage loaded;
    CHECK(fresh.load(second, loaded));
    CHECK(loaded.rgba == other.rgba);
    const ThumbnailCacheStats fresh_stats = fresh.stats();
    CHECK(fresh_stats.generations == 0);
    CHECK(fresh_stats.hits == 1);

    cache.invalidate(second);
    CHECK(!fs::exists(cache.path_for(second)));
}

TEST_CASE(editor_asset_validation_reasons_and_filtering) {
    TempDir temp("validation");
    const fs::path root = temp.path / "assets";
    fs::create_directories(root);
    REQUIRE(write_text(root / "good.gltf", "gltf-bytes"));
    REQUIRE(write_text(root / "good.bin", "bin-bytes"));
    REQUIRE(write_text(root / "dup1.gltf", "one"));
    REQUIRE(write_text(root / "dup2.gltf", "two"));
    REQUIRE(write_text(root / "cycle_a.gltf", "a"));
    REQUIRE(write_text(root / "cycle_b.gltf", "b"));

    write_sidecar(root, asset::make_asset_id("good"), "good", "good.gltf", "good.gltf",
                  {"good.gltf", "good.bin"}, {"good.bin"});
    write_sidecar(root, asset::make_asset_id("dup"), "dup1", "dup1.gltf", "dup1.gltf", {"dup1.gltf"}, {});
    write_sidecar(root, asset::make_asset_id("dup"), "dup2", "dup2.gltf", "dup2.gltf", {"dup2.gltf"}, {});
    write_sidecar(root, asset::make_asset_id("missing"), "missing", "missing_source.gltf", "missing.gltf",
                  {"missing.gltf"}, {});
    write_sidecar(root, asset::make_asset_id("broken"), "broken", "broken.gltf", "broken.gltf",
                  {"broken.gltf"}, {"missing_reference.png"});
    write_sidecar(root, asset::make_asset_id("traversal"), "traversal", "traversal.gltf", "../escape.gltf",
                  {"../escape.gltf"}, {"../secret.png"});

    // An existing directory at the product path is not a readable product.
    fs::create_directories(root / "unreadable.gltf");
    write_sidecar(root, asset::make_asset_id("unreadable"), "unreadable", "unreadable.gltf",
                  "unreadable.gltf", {"unreadable.gltf"}, {});

    // Two products referencing each other are a graph cycle.
    write_sidecar(root, asset::make_asset_id("cycle_a"), "cycle_a", "cycle_a.gltf", "cycle_a.gltf",
                  {"cycle_a.gltf"}, {"cycle_b.gltf"});
    write_sidecar(root, asset::make_asset_id("cycle_b"), "cycle_b", "cycle_b.gltf", "cycle_b.gltf",
                  {"cycle_b.gltf"}, {"cycle_a.gltf"});

    REQUIRE(write_text(root / "invalid.whalemeta", "not a sidecar\n"));

    AssetDatabase database;
    database.set_root(root);
    AssetValidationOptions options;
    options.max_source_bytes = 4;
    options.max_product_bytes = 4;
    options.max_total_product_bytes = 8;
    options.max_products_per_asset = 1;
    options.max_dependencies_per_asset = 1;

    const AssetValidationResult validation = database.validate(options);
    CHECK(!validation.ok());
    for (const AssetIssueCode code :
         {AssetIssueCode::MissingSource, AssetIssueCode::MissingProduct, AssetIssueCode::BrokenDependency,
          AssetIssueCode::PathTraversal, AssetIssueCode::DuplicateId, AssetIssueCode::UnreadableProduct,
          AssetIssueCode::BudgetOverrun, AssetIssueCode::Cycle, AssetIssueCode::ParseError}) {
        CHECK(validation.has(code));
        CHECK(!asset_issue_name(code).empty());
    }
    CHECK(validation.count(AssetIssueCode::MissingSource) >= 1);
    CHECK(validation.count(AssetIssueCode::Cycle) >= 1);

    AssetIssueFilter filter;
    filter.code = AssetIssueCode::PathTraversal;
    const std::vector<AssetIssue> traversal = filter_asset_issues(validation.issues, filter);
    REQUIRE(!traversal.empty());
    for (const AssetIssue& issue : traversal) {
        CHECK(issue.code == AssetIssueCode::PathTraversal);
    }

    filter.code.reset();
    filter.path_contains = "escape";
    const std::vector<AssetIssue> escaped = filter_asset_issues(validation.issues, filter);
    REQUIRE(!escaped.empty());
    for (const AssetIssue& issue : escaped) {
        CHECK(issue.path.find("escape") != std::string::npos);
    }

    AssetIssueCode parsed = AssetIssueCode::ParseError;
    CHECK(parse_asset_issue("broken_dependency", parsed));
    CHECK(parsed == AssetIssueCode::BrokenDependency);
    CHECK(!parse_asset_issue("not_a_reason", parsed));
}

TEST_CASE(editor_asset_import_settings_undo_and_failed_import_rollback) {
    TempDir temp("settings");
    const fs::path root = temp.path / "assets";
    fs::create_directories(root);

    ImportPipeline pipeline;
    pipeline.set_root(root);
    ImportRequest request;
    request.source = data_file("checker.png");
    request.destination = "imported";
    request.name = "settings";
    ImportResult imported;
    std::string error;
    REQUIRE(pipeline.import_file(request, imported, &error));
    const asset::AssetId stable_id = imported.meta.id;

    UndoStack undo;
    ImportSettingsSession session(pipeline, undo);
    REQUIRE(session.open(imported.meta_path, &error));

    REQUIRE(session.set_mesh_scale(2.0f, &error));
    CHECK_NEAR(session.options().mesh.scale, 2.0, 1.0e-6);
    CHECK(undo.undo_size() == 1);
    {
        AssetMeta disk;
        REQUIRE(load_asset_meta(imported.meta_path, disk, &error));
        CHECK(disk.id == stable_id);
        CHECK_NEAR(disk.options.mesh.scale, 2.0, 1.0e-6);
    }

    REQUIRE(session.undo());
    CHECK_NEAR(session.options().mesh.scale, 1.0, 1.0e-6);
    {
        AssetMeta disk;
        REQUIRE(load_asset_meta(imported.meta_path, disk, &error));
        CHECK_NEAR(disk.options.mesh.scale, 1.0, 1.0e-6);
    }
    REQUIRE(session.redo());
    CHECK_NEAR(session.options().mesh.scale, 2.0, 1.0e-6);

    REQUIRE(session.set_material_class(MaterialClass::Masked, &error));
    CHECK(session.options().material.material_class == MaterialClass::Masked);
    REQUIRE(session.set_lod_bias(0.5f, &error));
    CHECK_NEAR(session.options().mesh.lod_bias, 0.5, 1.0e-6);
    CHECK(undo.undo_size() == 3);

    const std::string sidecar_before = read_text(imported.meta_path);
    const std::string product_before = read_text(imported.staged_path);
    bool fail = false;
    pipeline.set_cook_hook([&fail](const ImportResult&) {
        if (fail) {
            throw std::runtime_error("forced import failure");
        }
    });

    fail = true;
    error.clear();
    CHECK(!session.set_mesh_scale(3.0f, &error));
    CHECK(error.find("forced import failure") != std::string::npos);
    CHECK_NEAR(session.options().mesh.scale, 2.0, 1.0e-6);
    CHECK(read_text(imported.meta_path) == sidecar_before);
    CHECK(read_text(imported.staged_path) == product_before);
    CHECK(undo.undo_size() == 3);
    CHECK(session.meta().id == stable_id);

    fail = false;
    REQUIRE(session.set_lod_bias(1.0f, &error));
    CHECK_NEAR(session.options().mesh.lod_bias, 1.0, 1.0e-6);
    REQUIRE(session.undo());
    CHECK_NEAR(session.options().mesh.lod_bias, 0.5, 1.0e-6);
}
