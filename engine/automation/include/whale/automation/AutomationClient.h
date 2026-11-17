#pragma once

#include "whale/core/Config.h"

#include <memory>
#include <string>
#include <string_view>

namespace whale::automation {

// Blocking line client for the automation endpoint. Used by the unit tests and
// by small host tools; the MCP adapter speaks the same protocol in Python.
class AutomationClient {
public:
    AutomationClient();
    ~AutomationClient();

    AutomationClient(const AutomationClient&) = delete;
    AutomationClient& operator=(const AutomationClient&) = delete;

    [[nodiscard]] bool connect(std::string_view host, u16 port, u32 timeout_ms, std::string* error = nullptr);
    void close();
    [[nodiscard]] bool connected() const noexcept;

    // Sends one request line and reads one response line. The timeout applies
    // to each socket wait, not to the whole session.
    [[nodiscard]] bool call(std::string_view line, std::string& response, std::string* error = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace whale::automation
