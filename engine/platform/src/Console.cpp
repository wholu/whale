#include "whale/platform/Console.h"

#include <atomic>
#include <mutex>

#if defined(WHALE_HAS_CONSOLE_ADAPTER)
// Implemented outside the public tree. Linking the adapter target without the
// symbol is a link error, which is the intended build gate.
extern "C" void whale_console_adapter_register();
#endif

namespace whale::platform {
namespace {

ConsoleStatus stub_initialize(void* /*user*/) {
    return ConsoleStatus::Unsupported;
}

void stub_shutdown(void* /*user*/) {}

ConsolePowerState stub_power_state(void* /*user*/) {
    return ConsolePowerState::Running;
}

ConsoleStatus stub_poll_event(void* /*user*/, ConsoleEvent* /*event*/) {
    return ConsoleStatus::NotFound;
}

ConsoleStatus stub_current_user(void* /*user*/, ConsoleUser* /*out*/) {
    return ConsoleStatus::Unsupported;
}

ConsoleStatus stub_storage_info(void* /*user*/, ConsoleStorageInfo* /*out*/) {
    return ConsoleStatus::Unsupported;
}

ConsoleStatus stub_storage_read(void* /*user*/, u32 /*slot*/, void* /*out*/, usize /*capacity*/,
                                usize* /*bytes_read*/) {
    return ConsoleStatus::Unsupported;
}

ConsoleStatus stub_storage_write(void* /*user*/, u32 /*slot*/, const void* /*data*/, usize /*size*/) {
    return ConsoleStatus::Unsupported;
}

ConsoleStatus stub_storage_remove(void* /*user*/, u32 /*slot*/) {
    return ConsoleStatus::Unsupported;
}

ConsoleStatus stub_network_info(void* /*user*/, ConsoleNetworkInfo* /*out*/) {
    return ConsoleStatus::Unsupported;
}

ConsoleStatus stub_show_system_ui(void* /*user*/, ConsoleSystemUi /*ui*/) {
    return ConsoleStatus::Unsupported;
}

// Static, process-lifetime table. Adapter tables are expected to have the same
// lifetime; only the pointer is stored.
const ConsoleApi g_unsupported_console_api{
    .struct_size = sizeof(ConsoleApi),
    .api_version = kConsoleApiVersion,
    .name = "unsupported",
    .user = nullptr,
    .initialize = stub_initialize,
    .shutdown = stub_shutdown,
    .power_state = stub_power_state,
    .poll_event = stub_poll_event,
    .current_user = stub_current_user,
    .storage_info = stub_storage_info,
    .storage_read = stub_storage_read,
    .storage_write = stub_storage_write,
    .storage_remove = stub_storage_remove,
    .network_info = stub_network_info,
    .show_system_ui = stub_show_system_ui,
};

std::atomic<const ConsoleApi*> g_console_api{nullptr};
std::atomic<bool> g_console_initialized{false};

[[nodiscard]] const ConsoleApi& active_api() noexcept {
    const ConsoleApi* api = g_console_api.load(std::memory_order_acquire);
    return api != nullptr ? *api : g_unsupported_console_api;
}

} // namespace

const ConsoleApi& unsupported_console_api() noexcept {
    return g_unsupported_console_api;
}

ConsoleRegistration register_console_api(const ConsoleApi* api) noexcept {
    if (api == nullptr || api->name == nullptr || api->name[0] == '\0') {
        return ConsoleRegistration::InvalidApi;
    }
    if (api->api_version != kConsoleApiVersion) {
        return ConsoleRegistration::VersionMismatch;
    }
    // A newer adapter may append fields. Reading only this build's prefix is
    // safe when the adapter reports at least that many bytes.
    if (api->struct_size < sizeof(ConsoleApi)) {
        return ConsoleRegistration::LayoutMismatch;
    }
    if (api->initialize == nullptr || api->shutdown == nullptr) {
        return ConsoleRegistration::MissingEntryPoint;
    }
    if (g_console_initialized.load(std::memory_order_acquire)) {
        return ConsoleRegistration::AlreadyInitialized;
    }
    g_console_api.store(api, std::memory_order_release);
    return ConsoleRegistration::Accepted;
}

void unregister_console_api() noexcept {
    if (g_console_initialized.exchange(false, std::memory_order_acq_rel)) {
        const ConsoleApi& api = active_api();
        if (api.shutdown != nullptr) {
            api.shutdown(api.user);
        }
    }
    g_console_api.store(nullptr, std::memory_order_release);
}

bool console_adapter_registered() noexcept {
    return g_console_api.load(std::memory_order_acquire) != nullptr;
}

std::string_view Console::adapter_name() noexcept {
    const ConsoleApi& api = active_api();
    return api.name != nullptr ? std::string_view(api.name) : std::string_view("unsupported");
}

bool Console::initialized() noexcept {
    return g_console_initialized.load(std::memory_order_acquire);
}

ConsoleStatus Console::initialize() noexcept {
#if defined(WHALE_HAS_CONSOLE_ADAPTER)
    // The out-of-tree adapter implements this entry point and calls
    // register_console_api(). Running it lazily avoids static initialization
    // order coupling between the adapter and this translation unit.
    static std::once_flag register_once;
    std::call_once(register_once, [] { ::whale_console_adapter_register(); });
#endif

    const ConsoleApi& api = active_api();
    if (g_console_api.load(std::memory_order_acquire) == nullptr) {
        return ConsoleStatus::Unsupported;
    }
    if (api.initialize == nullptr) {
        return ConsoleStatus::Unsupported;
    }

    const ConsoleStatus status = api.initialize(api.user);
    if (status == ConsoleStatus::Ok) {
        g_console_initialized.store(true, std::memory_order_release);
    }
    return status;
}

void Console::shutdown() noexcept {
    if (!g_console_initialized.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    const ConsoleApi& api = active_api();
    if (api.shutdown != nullptr) {
        api.shutdown(api.user);
    }
}

ConsolePowerState Console::power_state() noexcept {
    const ConsoleApi& api = active_api();
    if (api.power_state == nullptr) {
        return ConsolePowerState::Running;
    }
    return api.power_state(api.user);
}

bool Console::poll_event(ConsoleEvent& out) noexcept {
    const ConsoleApi& api = active_api();
    if (api.poll_event == nullptr) {
        return false;
    }
    ConsoleEvent event{};
    if (api.poll_event(api.user, &event) != ConsoleStatus::Ok) {
        return false;
    }
    out = event;
    return true;
}

ConsoleStatus Console::current_user(ConsoleUser& out) noexcept {
    const ConsoleApi& api = active_api();
    if (api.current_user == nullptr) {
        return ConsoleStatus::Unsupported;
    }
    ConsoleUser user{};
    const ConsoleStatus status = api.current_user(api.user, &user);
    if (status == ConsoleStatus::Ok) {
        out = user;
    }
    return status;
}

ConsoleStatus Console::storage_info(ConsoleStorageInfo& out) noexcept {
    const ConsoleApi& api = active_api();
    if (api.storage_info == nullptr) {
        return ConsoleStatus::Unsupported;
    }
    ConsoleStorageInfo info{};
    const ConsoleStatus status = api.storage_info(api.user, &info);
    if (status == ConsoleStatus::Ok) {
        out = info;
    }
    return status;
}

ConsoleStatus Console::storage_read(u32 slot, void* out, usize capacity, usize& bytes_read) noexcept {
    const ConsoleApi& api = active_api();
    if (api.storage_read == nullptr || out == nullptr) {
        return ConsoleStatus::Unsupported;
    }
    usize read = 0;
    const ConsoleStatus status = api.storage_read(api.user, slot, out, capacity, &read);
    if (status == ConsoleStatus::Ok) {
        bytes_read = read;
    }
    return status;
}

ConsoleStatus Console::storage_write(u32 slot, const void* data, usize size) noexcept {
    const ConsoleApi& api = active_api();
    if (api.storage_write == nullptr || (data == nullptr && size != 0)) {
        return ConsoleStatus::Unsupported;
    }
    return api.storage_write(api.user, slot, data, size);
}

ConsoleStatus Console::storage_remove(u32 slot) noexcept {
    const ConsoleApi& api = active_api();
    if (api.storage_remove == nullptr) {
        return ConsoleStatus::Unsupported;
    }
    return api.storage_remove(api.user, slot);
}

ConsoleStatus Console::network_info(ConsoleNetworkInfo& out) noexcept {
    const ConsoleApi& api = active_api();
    if (api.network_info == nullptr) {
        return ConsoleStatus::Unsupported;
    }
    ConsoleNetworkInfo info{};
    const ConsoleStatus status = api.network_info(api.user, &info);
    if (status == ConsoleStatus::Ok) {
        out = info;
    }
    return status;
}

ConsoleStatus Console::show_system_ui(ConsoleSystemUi ui) noexcept {
    const ConsoleApi& api = active_api();
    if (api.show_system_ui == nullptr) {
        return ConsoleStatus::Unsupported;
    }
    return api.show_system_ui(api.user, ui);
}

} // namespace whale::platform
