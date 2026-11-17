#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace whale {

using i8 = std::int8_t;
using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

using f32 = float;
using f64 = double;

using usize = std::size_t;
using isize = std::ptrdiff_t;

static_assert(sizeof(void*) == 8, "whale requires a 64-bit target");
static_assert(sizeof(f32) == 4, "f32 must be 32-bit");
static_assert(sizeof(f64) == 8, "f64 must be 64-bit");
static_assert(std::endian::native == std::endian::little,
              "whale currently supports little-endian targets only");

#if defined(_WIN32)
inline constexpr bool kPlatformWindows = true;
#else
inline constexpr bool kPlatformWindows = false;
#endif

#if defined(__APPLE__)
inline constexpr bool kPlatformApple = true;
#else
inline constexpr bool kPlatformApple = false;
#endif

#if defined(__linux__)
inline constexpr bool kPlatformLinux = true;
#else
inline constexpr bool kPlatformLinux = false;
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
inline constexpr bool kArchArm64 = true;
#else
inline constexpr bool kArchArm64 = false;
#endif

#if defined(__x86_64__) || defined(_M_X64)
inline constexpr bool kArchX64 = true;
#else
inline constexpr bool kArchX64 = false;
#endif

#if defined(NDEBUG)
inline constexpr bool kDebugBuild = false;
#else
inline constexpr bool kDebugBuild = true;
#endif

} // namespace whale

#if defined(_MSC_VER)
#define WHALE_DEBUG_BREAK() __debugbreak()
#else
#define WHALE_DEBUG_BREAK() __builtin_trap()
#endif

namespace whale::detail {

[[noreturn]] void assert_failed(std::string_view expression,
                                std::string_view message,
                                std::string_view file,
                                int line);

} // namespace whale::detail

#if !defined(NDEBUG)
#define WHALE_ASSERT(condition, message)                                                                       \
    do {                                                                                                     \
        if (!(condition)) {                                                                                  \
            ::whale::detail::assert_failed(#condition, (message), __FILE__, __LINE__);                          \
        }                                                                                                    \
    } while (false)
#else
#define WHALE_ASSERT(condition, message) ((void)0)
#endif

// Always evaluated, even in release builds. Use for conditions that must never be skipped.
#define WHALE_VERIFY(condition)                                                                                \
    do {                                                                                                     \
        if (!(condition)) {                                                                                  \
            ::whale::detail::assert_failed(#condition, "verification failed", __FILE__, __LINE__);              \
        }                                                                                                    \
    } while (false)
