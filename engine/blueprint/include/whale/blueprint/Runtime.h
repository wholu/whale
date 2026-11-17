#pragma once

#include "whale/blueprint/Compiler.h"
#include "whale/blueprint/Debugger.h"
#include "whale/blueprint/Graph.h"
#include "whale/blueprint/VM.h"

#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace whale::blueprint {

struct BlueprintAsset {
    u64 id = 0;
    std::string name;
    Graph graph;
    std::shared_ptr<const Program> program;
    std::vector<Diagnostic> diagnostics;
    u64 hash = 0;
    u32 generation = 1;
};

struct BlueprintInstance {
    InstanceId id = 0;
    u64 asset_id = 0;
    std::string name;
    VM vm;
    bool disabled = false;
    u32 watchdog_trips = 0;
};

struct RunReport {
    u32 instances = 0;
    u32 completed = 0;
    u32 instructions = 0;
    bool paused = false;
    bool watchdog = false;
    std::vector<std::string> errors;
};

struct ReloadReport {
    bool ok = false;
    bool from_cache = false;
    u64 old_hash = 0;
    u64 new_hash = 0;
    u32 preserved_values = 0;
    u32 reset_values = 0;
    std::vector<Diagnostic> diagnostics;
    std::vector<std::string> warnings;
};

// Compile readiness is an opt-in, read-only view of the last compile attempt.

// Python edit exposes this as a read-only query

// asynchronous Compiling value is declared for parity but never produced.
enum class CompileReadiness {
    UpToDate = 0,
    Stale,    // Authoring hash changed after the last successful compile.
    Failed,   // Last compile latched an error; the last-good program is kept.
    Excluded,  // No compiled program (disabled emitter / no entry).
    Compiling, // Never produced: Whale has no asynchronous compile step.
};

[[nodiscard]] constexpr std::string_view compile_readiness_name(CompileReadiness state) noexcept {
    switch (state) {
    case CompileReadiness::UpToDate:
        return "UpToDate";
    case CompileReadiness::Stale:
        return "Stale";
    case CompileReadiness::Failed:
        return "Failed";
    case CompileReadiness::Excluded:
        return "Excluded";
    case CompileReadiness::Compiling:
        return "Compiling";
    }
    return "Unknown";
}

struct CompileReadinessCounts {
    u32 up_to_date = 0;
    u32 stale = 0;
    u32 failed = 0;
    u32 excluded = 0;
};

struct CompileReadinessSummary {
 // Worst-of ranking: Stale > Failed > UpToDate > Excluded. Compiling is not
 // reachable in Whale and is ignored by the aggregate.
    CompileReadiness worst = CompileReadiness::Excluded;
    CompileReadinessCounts counts;
};

// Snapshot of the side-table row backing one query, for diagnostics/tests.
struct CompileReadinessState {
    u64 authored_hash = 0;  // Hash of the last authoring graph accepted by the runtime.
    u64 compiled_hash = 0;  // Hash of the code that produced the current program.
    bool last_compile_ok = false;
    bool has_program = false;
};

// Owns compiled assets, instances, the native registry and the graph-hash
// bytecode cache. Graphs are compiled on load/reload; tick and dispatch never
// interpret authoring nodes.
class Runtime {
public:
    Runtime() = default;
    ~Runtime() = default;

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    [[nodiscard]] NativeLibrary& natives() noexcept { return natives_; }
    [[nodiscard]] const NativeLibrary& natives() const noexcept { return natives_; }

    void set_debugger(Debugger* debugger) noexcept { debugger_ = debugger; }
    [[nodiscard]] Debugger* debugger() const noexcept { return debugger_; }

 // Adds an asset even when compilation fails; the asset then keeps its
 // diagnostics and a null program so the editor can show errors.
    [[nodiscard]] u64 add_asset(std::string name, Graph graph);
    [[nodiscard]] BlueprintAsset* find_asset(u64 id) noexcept;
    [[nodiscard]] const BlueprintAsset* find_asset(u64 id) const noexcept;
    [[nodiscard]] const std::vector<std::unique_ptr<BlueprintAsset>>& assets() const noexcept {
        return assets_;
    }

 // Recompiles and swaps the program. Matching variables keep their values by
 // GUID (falling back to name+type); mismatched or new variables reset to
 // their defaults with a warning. Compilation failure keeps the last good
 // program and instance state untouched.
    [[nodiscard]] ReloadReport reload_asset(u64 id, Graph graph);

 // Opt-in compile-readiness tracking. Off by default: while off there are
 // no side-table writes and every query below is a no-op (single-asset
 // queries return Excluded, aggregates return zeroed counts).
    void set_compile_readiness_enabled(bool enabled) noexcept {
        readiness_enabled_ = enabled;
    }
    [[nodiscard]] bool compile_readiness_enabled() const noexcept { return readiness_enabled_; }

 // Records an authoring edit without compiling, rebinding or touching the
 // program. Only writes the side table, and only while opted in.
    void note_authored_graph(u64 id, const Graph& graph);

 // Pure queries: they never compile, reload, bind, change generation or
 // diagnostics. The single-argument form reads the asset's current graph;
 // the two-argument form lets a host pass its own authoring graph hash.
    [[nodiscard]] CompileReadiness compile_state(u64 id) const;
    [[nodiscard]] CompileReadiness compile_state(u64 id, u64 authored_hash) const noexcept;
    [[nodiscard]] CompileReadinessSummary compile_state_summary() const;
    [[nodiscard]] bool compile_readiness_state(u64 id, CompileReadinessState& out) const noexcept;

 // Instrumentation only; reload_asset/bind behaviour is unchanged.
    [[nodiscard]] u64 reload_count() const noexcept { return reload_count_; }
    [[nodiscard]] u64 bind_count() const noexcept { return bind_count_; }

    [[nodiscard]] InstanceId spawn(u64 asset_id, std::string name = {});
    [[nodiscard]] bool destroy_instance(InstanceId id);
    [[nodiscard]] BlueprintInstance* find_instance(InstanceId id) noexcept;
    [[nodiscard]] const BlueprintInstance* find_instance(InstanceId id) const noexcept;
    [[nodiscard]] const std::vector<std::unique_ptr<BlueprintInstance>>& instances() const noexcept {
        return instances_;
    }

 // Fires the event for every instance (target = 0) or one instance. Stops at
 // the first debugger pause; remaining instances keep their pending state and
 // are picked up by the next tick.
    [[nodiscard]] RunReport dispatch(EventKind kind, const Value* args = nullptr, u32 count = 0,
                                     InstanceId target = 0);
    [[nodiscard]] RunReport dispatch_custom(std::string_view name, const Value* args = nullptr,
                                            u32 count = 0, InstanceId target = 0);
    [[nodiscard]] RunReport begin_play();
    [[nodiscard]] RunReport tick(f32 delta_seconds);
 // Continues (or single-steps) the instance paused at a breakpoint.
    [[nodiscard]] RunReport resume_paused(bool step);

 // Executes a function-graph chunk on an existing instance. `out` receives
 // the returned value when the call completes.
    [[nodiscard]] bool call_function(InstanceId id, const Value* args, u32 count, Value& out,
                                     std::string* error = nullptr);

    [[nodiscard]] usize program_cache_size() const noexcept { return cache_.size(); }
    void clear_program_cache();
    void clear();

private:
    [[nodiscard]] RunReport run_event(BlueprintInstance& instance, EventKind kind,
                                      std::string_view custom, const Value* args, u32 count);

    struct ReadinessEntry {
        CompileReadinessState state;
    };

    [[nodiscard]] CompileReadiness evaluate_readiness(const ReadinessEntry& entry,
                                                      u64 authored_hash) const noexcept;
    void write_readiness(u64 id, const CompileReadinessState& state);

    NativeLibrary natives_;
    Debugger* debugger_ = nullptr;
    std::vector<std::unique_ptr<BlueprintAsset>> assets_;
    std::vector<std::unique_ptr<BlueprintInstance>> instances_;
    std::unordered_map<u64, std::shared_ptr<const Program>> cache_;
    u64 next_asset_id_ = 1;
    u64 next_instance_id_ = 1;
 // Side table: no BlueprintAsset fields were added, so the asset/wire/GPU
 // and ABI layout is untouched.
    std::unordered_map<u64, ReadinessEntry> readiness_;
    bool readiness_enabled_ = false;
    u64 reload_count_ = 0;
    u64 bind_count_ = 0;
};

} // namespace whale::blueprint
