#pragma once



// Everything here observes the current process and never
// changes it.

#include <string>
#include <string_view>

#include "whale/core/Config.h"

namespace whale::diagnostics {


// sampled at the instant process_memory_stats() is called; no background
// collector exists.
//
// Cross-platform semantics (field by field):
//   used_physical        Windows: working set (GetProcessMemoryInfo). Unix:
//                        resident set size (RSS, /proc/self/statm on Linux).
//                        Apple: resident_size from task_info(TASK_BASIC_INFO).
//   peak_physical        High-water mark of used_physical. On Windows this is
//                        PeakWorkingSetSize, on Linux VmHWM from
//                        /proc/self/status, and elsewhere a process-local
//                        high-water mark sampled on each read.
//   used_private_physical  Windows: PrivateUsage (private commit/physical).
//                        Zero on Linux and Apple; those platforms do not
//                        expose a cheap per-process private-physical counter.
//   peak_private_physical  High-water mark of used_private_physical, sampled
//                        on each read. Zero where used_private_physical is 0.
//   used_virtual         Windows: commit charge (PagefileUsage, not the whole
//                        address space). Linux: total program size from
//                        /proc/self/statm (whole mapped address space). Apple:
//                        virtual_size from task_info(TASK_BASIC_INFO).
//   peak_virtual         High-water mark of used_virtual. Windows:
//                        PeakPagefileUsage. Linux: VmPeak from
//                        /proc/self/status. Apple: sampled process-local mark.
//   available_physical   Physical memory available to the system. Windows:
//                        GlobalMemoryStatusEx.ullAvailPhys. Linux: MemAvailable
//                        (or MemFree) from /proc/meminfo. Apple: reported as 0

//   total_physical       Physical memory installed. Windows: ullTotalPhys.
//                        Linux: MemTotal from /proc/meminfo (fallback
//                        sysconf(_SC_PHYS_PAGES) * page size). Apple:
//                        hw.memsize via sysctlbyname (fallback _SC_PHYS_PAGES).
//
// Peaks are sampled, not pushed by the OS: a short spike between two reads can
// be missed. A sampled peak never decreases across reads in one process.
struct ProcessMemoryStats {
    u64 used_physical = 0;
    u64 peak_physical = 0;
    u64 used_private_physical = 0;
    u64 peak_private_physical = 0;
    u64 used_virtual = 0;
    u64 peak_virtual = 0;
    u64 available_physical = 0;
    u64 total_physical = 0;
};

// Read-path guidance: prefer used_private_physical when it is nonzero (Windows),
// otherwise fall back to used_physical. This is a policy for callers, not a
// transformation performed by the sampler; the snapshot always reports the raw
// counters. The telemetry bridge deliberately mirrors used_physical.
[[nodiscard]] u64 preferred_used_physical(const ProcessMemoryStats& stats) noexcept;

// Samples the real current process through platform APIs:
//   Windows - GetProcessMemoryInfo (psapi, already linked by whale_diagnostics)
//             plus GlobalMemoryStatusEx.
//   Linux   - /proc/self/statm + /proc/self/status (VmHWM/VmPeak) + /proc/meminfo.
//   macOS   - task_info(TASK_BASIC_INFO) + sysctlbyname("hw.memsize").
// Never throws. On failure (unsupported platform or API error) it returns a
// zeroed snapshot. A successful read mirrors used_physical into
// global_telemetry().set_cpu_memory_estimate() so publish() and installed sinks
// observe real process data; a failed read leaves telemetry untouched.
[[nodiscard]] ProcessMemoryStats process_memory_stats() noexcept;

// Deterministic JSON for a snapshot (schema 1, all eight fields, byte values as
// decimal numbers). from_json accepts the same schema, ignores unknown keys,
// rejects trailing content, and leaves `out` zeroed on failure.
[[nodiscard]] std::string to_json(const ProcessMemoryStats& stats);
[[nodiscard]] bool from_json(std::string_view json, ProcessMemoryStats& out);

} // namespace whale::diagnostics
