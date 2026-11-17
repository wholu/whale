#pragma once

#include <cstddef>

namespace whale::fuzz {

// Installs signal / unhandled-exception handlers that print the last input path
// and terminate non-zero. Handlers only use async-signal-safe writes.
void install_crash_handler();

// Updates the path printed on a fatal signal. Call this before executing a case
// that was pre-written to disk, so a crash leaves a usable artifact.
void set_crash_input(const char* path);

// Registers the bytes currently being parsed. If the process dies from a
// signal, the handler writes them to `path` before terminating. The pointer
// must stay valid until the next call or until the case finishes.
void set_crash_payload(const void* data, std::size_t size, const char* path);

} // namespace whale::fuzz
