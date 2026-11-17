#include "whale/platform/Network.h"

#include "whale/platform/Console.h"

namespace whale::platform {
namespace {

// Forwards status to a registered console adapter. Suspend state is local so a
// suspend request never waits on the adapter to answer.
class ConsoleNetworkService final : public NetworkService {
public:
    [[nodiscard]] NetworkInfo info() const override {
        NetworkInfo result{};
        result.suspended = suspended_;
        ConsoleNetworkInfo console_info{};
        if (Console::network_info(console_info) != ConsoleStatus::Ok) {
            result.status = NetworkStatus::Unknown;
            return result;
        }
        result.status = console_info.connected ? NetworkStatus::Online : NetworkStatus::Offline;
        result.latency_ms = console_info.latency_ms;
        result.nat_restricted = console_info.nat_restricted;
        return result;
    }

    void set_suspended(bool suspended) override { suspended_ = suspended; }

    [[nodiscard]] bool reachable() const override {
        const NetworkInfo current = info();
        return current.status == NetworkStatus::Online && !current.suspended;
    }

private:
    bool suspended_ = false;
};

} // namespace

DesktopNetworkService::DesktopNetworkService(bool online) noexcept : online_(online) {}

NetworkInfo DesktopNetworkService::info() const {
    NetworkInfo result{};
    result.status = online_ ? NetworkStatus::Online : NetworkStatus::Offline;
    result.suspended = suspended_;
    return result;
}

void DesktopNetworkService::set_suspended(bool suspended) {
    suspended_ = suspended;
}

bool DesktopNetworkService::reachable() const {
    return online_ && !suspended_;
}

void DesktopNetworkService::set_online(bool online) noexcept {
    online_ = online;
}

bool DesktopNetworkService::online() const noexcept {
    return online_;
}

std::unique_ptr<NetworkService> make_console_network_service() {
    if (!console_adapter_registered()) {
        return nullptr;
    }
    return std::make_unique<ConsoleNetworkService>();
}

} // namespace whale::platform
