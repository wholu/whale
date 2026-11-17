#pragma once

#include "whale/asset/Hash.h"
#include "whale/core/Config.h"
#include "whale/editor/MaterialGraph.h"
#include "whale/math/Vec.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace whale::editor {

// Cascade converter parameter
// distributions sharing a name keep their own type and unset fallback. Whale has no
// Cascade/ converter, so the analogue below is a sanitized-identifier collision
// map on the compile path plus a per-node fallback swap kept inside generated source
// and layout defaults. No converter subsystem is faked.

// Opt-in process-wide parameter-name collision guard (default OFF). With it on, two
// authored names that sanitize to the same GLSL identifier are resolved explicitly
// instead of silently sharing a uniform. The gate-off path is byte-identical.
void set_material_parameter_collision_guard(bool enabled);
[[nodiscard]] bool material_parameter_collision_guard_enabled();

// Resettable process-wide counters for the gated decisions.
void reset_material_parameter_collision_stats();
[[nodiscard]] u64 material_parameter_collision_cross_type_renames();
[[nodiscard]] u64 material_parameter_collision_sentinel_layouts();
[[nodiscard]] u64 material_parameter_collision_divergent_reads();

// The R8 material graph compiler is not merged at the E3 base commit. The editor talks
// to this boundary only: (graph IR, switch map, collection hashes) in,
// (stages, parameter layout, source hash, diagnostics) out, with no UI types crossing.
// `StubMaterialCompiler` below is the stand-in; swapping in R8's compiler is a rebase,
// not an editor change.
enum class MaterialParameterType : u8 {
    Scalar,
    Vector,
    Texture,
    StaticSwitch,
};

[[nodiscard]] const char* material_parameter_type_name(MaterialParameterType type);
[[nodiscard]] bool parse_material_parameter_type(std::string_view name, MaterialParameterType& type);

enum class MaterialDiagnosticSeverity : u8 {
    Info,
    Warning,
    Error,
};

[[nodiscard]] const char* material_severity_name(MaterialDiagnosticSeverity severity);

// A finding tied to a node and optionally a pin, so the canvas can focus the offending
// node on click (Lumina's FCompilationError / FMaterialGraphCompileResult shape).
struct MaterialDiagnostic {
    MaterialDiagnosticSeverity severity = MaterialDiagnosticSeverity::Error;
    MaterialGuid node = kInvalidMaterialGuid;
    MaterialGuid pin = kInvalidMaterialGuid;
    std::string code;
    std::string message;
};

// One entry of the shader parameter block. Slots are assigned in name order so a
// recompile with unchanged parameters keeps the same layout.
struct MaterialParameterLayout {
    std::string name;
    MaterialParameterType type = MaterialParameterType::Scalar;
    Vec4 default_value{0.0f, 0.0f, 0.0f, 0.0f};
    std::string default_texture;
    u32 slot = 0;
    MaterialGuid source_node = kInvalidMaterialGuid;
};

struct MaterialStageSource {
    std::string name; // "pixel" or "vertex"
    std::string language;
    std::string source;
};

struct MaterialCollectionHash {
    std::string name;
    asset::Hash128 hash;
};

struct MaterialCompileRequest {
    const MaterialGraph* graph = nullptr;
    // Named static-switch values; an absent switch takes its node default.
    std::vector<std::pair<std::string, bool>> switch_overrides;
    // Hash of every referenced collection. Editing a collection changes this and thus
    // the source hash, which invalidates the dependent material's artifact.
    std::vector<MaterialCollectionHash> collections;
    u32 generation = 0;
};

struct MaterialCompileResult {
    bool success = false;
    u32 generation = 0;
    asset::Hash128 source_hash;
    u64 permutation_key = 0;
    std::vector<MaterialStageSource> stages;
    std::vector<MaterialParameterLayout> parameters;
    std::vector<MaterialDiagnostic> diagnostics;

    [[nodiscard]] bool has_errors() const;
    [[nodiscard]] const MaterialDiagnostic* first_error() const;
    [[nodiscard]] const MaterialStageSource* stage(std::string_view name) const;
};

// Everything the compiler needs, copied so a worker can outlive the editor's edit.
// The job deliberately owns its graph: UI mutations never race a compile.
struct MaterialCompileJob {
    MaterialGraph graph;
    std::vector<std::pair<std::string, bool>> switch_overrides;
    std::vector<MaterialCollectionHash> collections;
    u32 generation = 0;
};

class MaterialCompiler {
public:
    virtual ~MaterialCompiler() = default;
    [[nodiscard]] virtual const char* backend_name() const = 0;
    [[nodiscard]] virtual MaterialCompileResult compile(const MaterialCompileRequest& request) = 0;
};

// Deterministic stand-in. It validates the graph, packs the parameter block, resolves
// static switches into a permutation key, and emits readable GLSL-shaped source. The
// goal is to exercise everything the editor owns; the real R8 backend replaces it.
class StubMaterialCompiler final : public MaterialCompiler {
public:
    [[nodiscard]] const char* backend_name() const override { return "stub-r8-boundary"; }
    [[nodiscard]] MaterialCompileResult compile(const MaterialCompileRequest& request) override;
};

// Debounced compile with an optional worker thread. The editor starts the worker; unit
// tests call request()/run_due() with an explicit clock so 300 ms is deterministic.
class MaterialCompileScheduler {
public:
    static constexpr f64 kDebounceSeconds = 0.3;

    MaterialCompileScheduler();
    ~MaterialCompileScheduler();

    MaterialCompileScheduler(const MaterialCompileScheduler&) = delete;
    MaterialCompileScheduler& operator=(const MaterialCompileScheduler&) = delete;

    void set_compiler(std::shared_ptr<MaterialCompiler> compiler);
    [[nodiscard]] MaterialCompiler* compiler() const { return compiler_.get(); }

    // Replaces any pending job. Returns the generation assigned to this request.
    u32 request(MaterialCompileJob job, f64 now_seconds);

    void start_worker();
    void stop_worker();
    [[nodiscard]] bool worker_running() const { return worker_.joinable(); }

    [[nodiscard]] bool pending() const;
    [[nodiscard]] u32 pending_generation() const;
    [[nodiscard]] bool due(f64 now_seconds) const;

    // Synchronous path for tests and for hosts that do not want a thread. Compiles the
    // pending job when its deadline has elapsed and stores it for take_result().
    bool run_due(f64 now_seconds);

    // Moves a completed result out, if any. Safe to call every frame.
    [[nodiscard]] std::optional<MaterialCompileResult> take_result();

private:
    struct Job {
        MaterialCompileJob job;
        f64 deadline = 0.0;
        u32 generation = 0;
        std::chrono::steady_clock::time_point ready_at;
    };

    void worker_main();

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::shared_ptr<MaterialCompiler> compiler_;
    std::optional<Job> pending_;
    std::optional<MaterialCompileResult> completed_;
    u32 next_generation_ = 1;
    bool stopping_ = false;
    std::thread worker_;
};

} // namespace whale::editor
