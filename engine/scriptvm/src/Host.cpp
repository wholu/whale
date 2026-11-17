#include "whale/scriptvm/Host.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdio>
#include <limits>
#include <utility>

namespace whale::scriptvm {
namespace {

// Process-wide kill switch. v1 dispatch is the default so no existing caller
// observes a behaviour change unless it explicitly opts in.
std::atomic<bool> g_host_rebuild_guard_enabled{false};

[[nodiscard]] bool has_name(const std::vector<std::unique_ptr<HostFunction>>& functions,
                            std::string_view name) {
    return std::any_of(
        functions.begin(), functions.end(),
        [name](const std::unique_ptr<HostFunction>& function) { return function->name == name; });
}

[[nodiscard]] bool resolve_string(const HostCallContext& context, const Value& value, std::string_view& out) {
    if (value.type != Type::String || value.as_string_index() >= context.strings.size()) {
        return false;
    }
    out = context.strings[value.as_string_index()];
    return true;
}

} // namespace

bool HostRegistry::add(std::string name, std::vector<Type> parameters, Type return_type,
                       HostFunctionFn callback) {
    if (name.empty() || !callback || has_name(functions_, name)) {
        return false;
    }
    auto function = std::make_unique<HostFunction>();
    function->name = std::move(name);
    function->parameters = std::move(parameters);
    function->return_type = return_type;
    function->callback = std::move(callback);
    functions_.push_back(std::move(function));
    ++generation_;
    return true;
}

bool HostRegistry::add(std::string name, std::initializer_list<Type> parameters, Type return_type,
                       HostFunctionFn callback) {
    return add(std::move(name), std::vector<Type>(parameters), return_type, std::move(callback));
}

const HostFunction* HostRegistry::find(std::string_view name) const noexcept {
    for (const std::unique_ptr<HostFunction>& function : functions_) {
        if (function->name == name) {
            return function.get();
        }
    }
    return nullptr;
}

const HostFunction& HostRegistry::at(usize index) const {
    return *functions_.at(index);
}

void HostRegistry::clear() {
    functions_.clear();
    ++generation_;
}

void set_host_rebuild_guard_enabled(bool enabled) noexcept {
    g_host_rebuild_guard_enabled.store(enabled, std::memory_order_relaxed);
}

bool host_rebuild_guard_enabled() noexcept {
    return g_host_rebuild_guard_enabled.load(std::memory_order_relaxed);
}

void register_demo_hosts(HostRegistry& registry) {
    (void)registry.add(
        "host_add", {Type::I32, Type::I32}, Type::I32,
        [](const HostCallContext&, std::span<const Value> arguments, std::string& error) -> Value {
            if (arguments.size() != 2 || arguments[0].type != Type::I32 || arguments[1].type != Type::I32) {
                error = "host_add expects two i32 arguments";
                return Value::unit();
            }
            const u32 sum =
                std::bit_cast<u32>(arguments[0].as_i32()) + std::bit_cast<u32>(arguments[1].as_i32());
            return Value::i32_value(std::bit_cast<i32>(sum));
        });

    (void)registry.add(
        "host_mul", {Type::I32, Type::I32}, Type::I32,
        [](const HostCallContext&, std::span<const Value> arguments, std::string& error) -> Value {
            if (arguments.size() != 2 || arguments[0].type != Type::I32 || arguments[1].type != Type::I32) {
                error = "host_mul expects two i32 arguments";
                return Value::unit();
            }
            const u32 product =
                std::bit_cast<u32>(arguments[0].as_i32()) * std::bit_cast<u32>(arguments[1].as_i32());
            return Value::i32_value(std::bit_cast<i32>(product));
        });

    (void)registry.add(
        "host_strlen", {Type::String}, Type::I32,
        [](const HostCallContext& context, std::span<const Value> arguments, std::string& error) -> Value {
            std::string_view text;
            if (arguments.size() != 1 || !resolve_string(context, arguments[0], text)) {
                error = "host_strlen expects one string argument";
                return Value::unit();
            }
            if (text.size() > static_cast<usize>(std::numeric_limits<i32>::max())) {
                error = "host_strlen result does not fit i32";
                return Value::unit();
            }
            return Value::i32_value(static_cast<i32>(text.size()));
        });

    (void)registry.add(
        "host_log", {Type::String}, Type::Unit,
        [](const HostCallContext& context, std::span<const Value> arguments, std::string& error) -> Value {
            std::string_view text;
            if (arguments.size() != 1 || !resolve_string(context, arguments[0], text)) {
                error = "host_log expects one string argument";
                return Value::unit();
            }
            std::fwrite(text.data(), 1, text.size(), stdout);
            std::fputc('\n', stdout);
            std::fflush(stdout);
            return Value::unit();
        });
}

} // namespace whale::scriptvm
