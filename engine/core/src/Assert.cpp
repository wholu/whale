#include <cstdlib>
#include <format>

#include "whale/core/Config.h"
#include "whale/core/Log.h"

namespace whale::detail {

void assert_failed(std::string_view expression,
                   std::string_view message,
                   std::string_view file,
                   int line) {
    log_write(LogLevel::Fatal,
              "assert",
              std::format("{}:{}: assertion failed: {} ({})", file, line, expression, message));

    WHALE_DEBUG_BREAK();
    std::abort();
}

} // namespace whale::detail
