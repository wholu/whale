#pragma once

#include "whale/core/Config.h"

#include <string_view>

namespace whale::platform {

// Public console seam. This header lives in the public tree and must remain
// free of platform-holder SDK headers, types, and names. A first-party adapter
// is compiled outside this repository, supplies only the function table below,
// and is selected at configure time through WHALE_CONSOLE_ADAPTER_DIR. See
// docs/design/console-abstraction.md for the boundary rules.
//
// The interface is intentionally C-representable: fixed-width integers,
// opaque user pointers, and plain function pointers. P1 owns the versioned
// plugin ABI; this table is private to the engine and is not a plugin ABI.

// Bumped only for a layout-breaking change. Additive fields are appended and
// gated by ConsoleApi::struct_size, so an adapter built against a newer header
// is accepted as long as the fields this build reads are present.
inline constexpr u32 kConsoleApiVersion = 1;

enum class ConsoleStatus : u8 {
    Ok = 0,
    Unsupported,
    NotInitialized,
    SignedOut,
    NotFound,
    Busy,
    NoSpace,
    Denied,
    Offline,
    Corrupt,
    BufferTooSmall,
    InvalidArgument,
};

enum class ConsolePowerState : u8 {
    Unknown = 0,
    Running,
    Suspended,
    Terminating,
};

enum class ConsoleUserState : u8 {
    SignedOut = 0,
    Guest,
    SignedIn,
    Restricted,
};

struct ConsoleUser {
    u64 account_id = 0;
    ConsoleUserState state = ConsoleUserState::SignedOut;
    bool primary = false;
};

enum class ConsoleEventType : u8 {
    Suspend = 0,
    Resume,
    UserChanged,
    NetworkChanged,
    StorageLow,
    QuitRequested,
};

// One queued lifecycle or service event. Adapters may return a bounded number
// of events per call; the caller drains until poll_event() returns false.
struct ConsoleEvent {
    ConsoleEventType type = ConsoleEventType::Suspend;
    u64 account_id = 0;
};

// System UI surfaces a title may request. The adapter decides presentation and
// may return Unsupported for surfaces it does not expose.
enum class ConsoleSystemUi : u8 {
    AccountPicker = 0,
    Message,
    Keyboard,
    Store,
    Error,
};

struct ConsoleStorageInfo {
    u64 used_bytes = 0;
    u64 quota_bytes = 0;
    u32 slot_count = 0;
};

struct ConsoleNetworkInfo {
    bool connected = false;
    bool nat_restricted = false;
    u32 latency_ms = 0;
};

// Function table implemented by an adapter. Required entries are initialize()
// and shutdown(); every other pointer may be null and then reports
// ConsoleStatus::Unsupported. `user` is passed back untouched and must be safe
// to call from the main thread only. The adapter owns the table for the
// lifetime of the process; the engine never copies or frees it.
struct ConsoleApi {
    // Must be the first field so a host can validate layout before reading it.
    u32 struct_size = sizeof(ConsoleApi);
    u32 api_version = kConsoleApiVersion;
    const char* name = "unsupported";
    void* user = nullptr;

    ConsoleStatus (*initialize)(void* user) = nullptr;
    void (*shutdown)(void* user) = nullptr;
    ConsolePowerState (*power_state)(void* user) = nullptr;
    ConsoleStatus (*poll_event)(void* user, ConsoleEvent* event) = nullptr;
    ConsoleStatus (*current_user)(void* user, ConsoleUser* out) = nullptr;
    ConsoleStatus (*storage_info)(void* user, ConsoleStorageInfo* out) = nullptr;
    ConsoleStatus (*storage_read)(void* user, u32 slot, void* out, usize capacity,
                                  usize* bytes_read) = nullptr;
    ConsoleStatus (*storage_write)(void* user, u32 slot, const void* data, usize size) = nullptr;
    ConsoleStatus (*storage_remove)(void* user, u32 slot) = nullptr;
    ConsoleStatus (*network_info)(void* user, ConsoleNetworkInfo* out) = nullptr;
    ConsoleStatus (*show_system_ui)(void* user, ConsoleSystemUi ui) = nullptr;
};

enum class ConsoleRegistration : u8 {
    Accepted = 0,
    InvalidApi,
    VersionMismatch,
    LayoutMismatch,
    MissingEntryPoint,
    AlreadyInitialized,
};

// The null backend used when no adapter is registered. Every service call
// reports Unsupported; power_state() reports Running so a desktop boot never
// blocks on console lifecycle.
[[nodiscard]] const ConsoleApi& unsupported_console_api() noexcept;

// Installs an adapter table. Registration is rejected when the version does not
// match, the table is smaller than this build's ConsoleApi, a required entry
// point is missing, or Console::initialize() already ran. Registering again
// before initialization replaces the previous adapter.
[[nodiscard]] ConsoleRegistration register_console_api(const ConsoleApi* api) noexcept;

// Removes the adapter and restores the null backend. Calls shutdown() first
// when the adapter was initialized.
void unregister_console_api() noexcept;

// True once an adapter table is installed, even before initialize().
[[nodiscard]] bool console_adapter_registered() noexcept;

// Main-thread facade. Routes to the registered adapter or to the null backend.
// No method allocates, throws, or blocks; a failed call leaves state untouched.
class Console final {
public:
    Console() = delete;

    [[nodiscard]] static std::string_view adapter_name() noexcept;
    [[nodiscard]] static bool initialized() noexcept;

    // Calls the adapter once. Compiling with an out-of-tree adapter makes the
    // first call run the adapter's registration entry point.
    [[nodiscard]] static ConsoleStatus initialize() noexcept;
    static void shutdown() noexcept;

    [[nodiscard]] static ConsolePowerState power_state() noexcept;
    // Returns true when one event was written to `out`. Drains the queue when
    // called repeatedly.
    [[nodiscard]] static bool poll_event(ConsoleEvent& out) noexcept;

    [[nodiscard]] static ConsoleStatus current_user(ConsoleUser& out) noexcept;
    [[nodiscard]] static ConsoleStatus storage_info(ConsoleStorageInfo& out) noexcept;
    [[nodiscard]] static ConsoleStatus storage_read(u32 slot, void* out, usize capacity,
                                                    usize& bytes_read) noexcept;
    [[nodiscard]] static ConsoleStatus storage_write(u32 slot, const void* data, usize size) noexcept;
    [[nodiscard]] static ConsoleStatus storage_remove(u32 slot) noexcept;
    [[nodiscard]] static ConsoleStatus network_info(ConsoleNetworkInfo& out) noexcept;
    [[nodiscard]] static ConsoleStatus show_system_ui(ConsoleSystemUi ui) noexcept;
};

} // namespace whale::platform
