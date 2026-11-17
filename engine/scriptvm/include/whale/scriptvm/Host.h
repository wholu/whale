#pragma once

#include "whale/scriptvm/Types.h"

#include <functional>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::scriptvm {

// Host callbacks receive only the arguments the VM placed on the stack plus the
// program's immutable string pool. There is no pointer into VM memory, so a
// host function cannot read or write registers, locals or code.
struct HostCallContext {
    std::span<const std::string> strings;
};

using HostFunctionFn = std::function<Value(const HostCallContext& context, std::span<const Value> arguments,
                                           std::string& error)>;

struct HostFunction {
    std::string name;
    std::vector<Type> parameters;
    Type return_type = Type::Unit;
    HostFunctionFn callback;
};



// Blueprint recompiled during binding. Whale has no Python wrapper types or GC,
// so the equivalent rebuild seam is HostRegistry::add/clear. Deviations:
// * type/layout identity -> a registry generation counter plus a by-value
//     metadata snapshot (name, signature, return type);
// * NumCallsInProgress -> a per-call pinned metadata scope;
// * ValidateInternalState -> a still-registered check before the return
//     value is committed.
// The opt-in switch is process-wide and defaults OFF: existing callers run the
// original dispatch unchanged.
void set_host_rebuild_guard_enabled(bool enabled) noexcept;
[[nodiscard]] bool host_rebuild_guard_enabled() noexcept;

// Single source of truth for the rejection text shared by the VM and tests.
inline constexpr std::string_view host_rebuild_error_message =
    "host registry rebuilt during host call; recompile and retry";

class HostRegistry {
public:
    HostRegistry() = default;
    HostRegistry(const HostRegistry&) = delete;
    HostRegistry& operator=(const HostRegistry&) = delete;

    [[nodiscard]] bool add(std::string name, std::vector<Type> parameters, Type return_type,
                           HostFunctionFn callback);
    [[nodiscard]] bool add(std::string name, std::initializer_list<Type> parameters, Type return_type,
                           HostFunctionFn callback);

    [[nodiscard]] const HostFunction* find(std::string_view name) const noexcept;
    [[nodiscard]] const HostFunction& at(usize index) const;
    [[nodiscard]] usize size() const noexcept { return functions_.size(); }
    // Additive: bumped by every successful add() and by clear(). The VM's
    // opt-in guard snapshots it before a callback and checks it afterwards.
    [[nodiscard]] u64 generation() const noexcept { return generation_; }
    void clear();

private:
    // unique_ptr keeps HostFunction addresses stable while the host registers
    // more functions after a program has been compiled.
    std::vector<std::unique_ptr<HostFunction>> functions_;
    u64 generation_ = 0;
};

// Registers the small demo surface used by the CLI and the sample script:
// `host_add(i32,i32)->i32`, `host_mul(i32,i32)->i32`, `host_strlen(string)->i32`
// and `host_log(string)->unit`. Hosts embed their own registry in production.
void register_demo_hosts(HostRegistry& registry);

} // namespace whale::scriptvm
