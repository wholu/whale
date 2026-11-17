#pragma once

#include "whale/core/Config.h"

#include <memory>

namespace whale::platform {

enum class NetworkStatus : u8 {
    Unknown = 0,
    Online,
    Offline,
};

struct NetworkInfo {
    NetworkStatus status = NetworkStatus::Unknown;
    u32 latency_ms = 0;
    u32 packet_loss_per_mille = 0;
    bool nat_restricted = false;
    bool suspended = false;
};

// Connectivity seam for certification flows. Calls never block on the OS,
// offline play is always reachable, and suspend/resume is modelled so the
// runtime can stop and restart sessions without a modal dialog. Real sockets
// stay in the M18 networking module; this is the P4 stub.
class NetworkService {
public:
    virtual ~NetworkService() = default;

    [[nodiscard]] virtual NetworkInfo info() const = 0;
    // Console suspend/resume. Must not wait for a server response.
    virtual void set_suspended(bool suspended) = 0;
    [[nodiscard]] virtual bool reachable() const = 0;
};

// Desktop stub. Reports online by default and never touches a socket. The
// forced-offline switch exists so offline play can be exercised on a dev box
// without unplugging the network.
class DesktopNetworkService final : public NetworkService {
public:
    explicit DesktopNetworkService(bool online = true) noexcept;

    [[nodiscard]] NetworkInfo info() const override;
    void set_suspended(bool suspended) override;
    [[nodiscard]] bool reachable() const override;

    void set_online(bool online) noexcept;
    [[nodiscard]] bool online() const noexcept;

private:
    bool online_ = true;
    bool suspended_ = false;
};

// Adapter-backed network status when a console adapter is registered; null on
// desktop. The adapter's network_info() entry point supplies connectivity,
// NAT state, and latency; suspend state is tracked locally.
[[nodiscard]] std::unique_ptr<NetworkService> make_console_network_service();

} // namespace whale::platform
