/* Generated from engine/safety/src/lib.rs by cbindgen. */

#ifndef WHALE_SAFETY_ABI_H
#define WHALE_SAFETY_ABI_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

/**
 * ABI version. Bumped whenever the struct layout or the function set changes.
 */
#define WHALE_SAFETY_ABI_VERSION 1

/**
 * The C-visible report. Every field is plain data, so the C++ side owns the
 * memory and the Rust side writes into it exactly once.
 */
typedef struct {
  uint32_t version;
  uint32_t size;
  int32_t status;
  int32_t strict;
  uint32_t format;
  uint64_t size_bytes;
  uint64_t fingerprint;
  uint32_t files;
  uint32_t ok;
  uint32_t invalid;
  uint32_t io_errors;
  uint32_t warnings;
} WhaleSafetyReport;

#ifdef __cplusplus
extern "C" {
#endif // __cplusplus

/**
 * A small link-time probe used by the C++ smoke test.
 */
uint32_t whale_safety_hello(void);

/**
 * ABI version this library was built from.
 */
uint32_t whale_safety_abi_version(void);

/**
 * `sizeof(WhaleSafetyReport)` on the Rust side.
 */
uint32_t whale_safety_report_size(void);

/**
 * Audits a caller-owned buffer into a caller-owned report.
 *
 * # Safety
 * A non-null `bytes` with nonzero `len` must point to `len` readable bytes.
 * Null input with nonzero length, null output, and misaligned output pointers
 * are rejected.
 * A non-null, aligned `out` must point to writable storage for one report and
 * must not overlap the input byte range.
 */
int32_t whale_safety_audit_bytes(const uint8_t *bytes,
                                 size_t len,
                                 uint32_t format,
                                 int32_t strict,
                                 WhaleSafetyReport *out);

#ifdef __cplusplus
}  // extern "C"
#endif  // __cplusplus

#endif  /* WHALE_SAFETY_ABI_H */
