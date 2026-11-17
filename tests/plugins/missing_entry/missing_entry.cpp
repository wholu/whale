// Negative fixture: exports no query entry point at all.

#include <stdint.h>

#if defined(_WIN32)
#define FIXTURE_EXPORT __declspec(dllexport)
#elif defined(__GNUC__)
#define FIXTURE_EXPORT __attribute__((visibility("default")))
#else
#define FIXTURE_EXPORT
#endif

extern "C" FIXTURE_EXPORT int32_t fixture_missing_entry(void) {
    return 0;
}
