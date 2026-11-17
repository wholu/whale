#pragma once

// GPU test fixture for the R0 RHI v2 tests. Creates a hidden SDL window and a real Vulkan
// device. When no device is available the fixture reports a skip and the test returns
// without failing, so headless CI stays green.

#include "whale/rhi/Device.h"
#include "test_paths.h"
#include "test_framework.h"

#include <SDL3/SDL.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace whale_gpu_test {

namespace detail {

// Serializes GPU work across test processes.
//
// CI lanes and local developer runs can start several `whale_tests` instances at once. Each GPU
// test case creates a Vulkan device, and the Intel UHD driver this project validates on crashes
// intermittently during device creation when multiple processes create/destroy devices at the
// same time (0xC0000005, no validation output). The lock is process-wide and held from the first
// GPU test until the process exits, so a suite's device churn, frame submissions, and sample
// subprocesses never overlap with another suite's GPU section. The OS releases the underlying
// file handle if a process crashes, so a failed lane cannot deadlock the others.
class GpuTestLock {
public:
    GpuTestLock() {
        std::error_code error;
        lock_path_ = std::filesystem::temp_directory_path(error) / "whale-gpu-test.lock";
#if !defined(_WIN32)
        fd_ = open(lock_path_.c_str(), O_CREAT | O_RDWR, 0600);
        if (fd_ < 0) {
            return;
        }
#endif
        bool announced = false;
        // Wait for the other suite. The OS releases the handle when the holding
        // process exits, so a crash cannot deadlock this loop; an unattended
        // process is bounded by the CTest timeout. Never continue unsynchronized:
        // the device-creation race this lock exists to prevent is silent and
        // intermittent.
        auto next_notice = std::chrono::steady_clock::now();
        for (;;) {
#if defined(_WIN32)
            fd_ = -1;
            const errno_t result = _sopen_s(&fd_, lock_path_.string().c_str(), _O_CREAT | _O_RDWR,
                                            _SH_DENYRW, _S_IREAD | _S_IWRITE);
            if (result == 0) {
                held_ = true;
                return;
            }
            if (result != EACCES) {
                // The lock file is unusable. Report it to the caller so GPU tests
                // skip instead of racing another suite.
                fd_ = -1;
                return;
            }
#else
            if (flock(fd_, LOCK_EX | LOCK_NB) == 0) {
                held_ = true;
                return;
            }
            if (errno != EWOULDBLOCK && errno != EAGAIN) {
                // Locking is unsupported on this filesystem; skip GPU tests.
                close(fd_);
                fd_ = -1;
                return;
            }
#endif
            const auto now = std::chrono::steady_clock::now();
            if (!announced || now >= next_notice) {
                std::printf("    GPU test lock is busy; waiting for the other suite to finish\n");
                std::fflush(stdout);
                announced = true;
                next_notice = now + std::chrono::minutes(1);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
    }

    [[nodiscard]] bool acquired() const { return held_; }

    ~GpuTestLock() {
#if !defined(_WIN32)
        if (held_ && fd_ >= 0) {
            flock(fd_, LOCK_UN);
        }
#endif
        if (fd_ >= 0) {
#if defined(_WIN32)
            _close(fd_);
#else
            close(fd_);
#endif
        }
    }

    GpuTestLock(const GpuTestLock&) = delete;
    GpuTestLock& operator=(const GpuTestLock&) = delete;

private:
    int fd_ = -1;
    std::filesystem::path lock_path_;
    bool held_ = false;
};

} // namespace detail

// Acquires the process-wide GPU test lock lazily. Returns false when the lock
// file cannot be created or locked; callers must then skip their GPU work rather
// than run unsynchronized against another suite.
//
// This must stay out-of-line. A function-local static inside an inline function can be emitted
// once per translation unit on some toolchains, which made a suite open the lock file twice and
// wait on itself forever. The definition lives in gpu_test_context.cpp.
[[nodiscard]] bool ensure_gpu_test_lock();

class GpuContext {
public:
    GpuContext() { initialize(false, 2); }
    // Requests the asynchronous-compute ring at device creation. Existing call sites keep the
    // single-queue device they always had.
    explicit GpuContext(bool enable_async_compute) { initialize(enable_async_compute, 2); }
    // Selects the submission ring depth (clamped by the device to [2, 3]).
    GpuContext(bool enable_async_compute, whale::u32 frames_in_flight) {
        initialize(enable_async_compute, frames_in_flight);
    }
    // Opens the device against a capped Vulkan API version. Used by the version-gating tests.
    explicit GpuContext(whale::rhi::ApiVersion api_version) {
        initialize(false, 2, api_version, false);
    }
    // Same, with the multi-draw fallback forced on for the loop-path test.
    GpuContext(whale::rhi::ApiVersion api_version, bool force_multi_draw_loop) {
        initialize(false, 2, api_version, force_multi_draw_loop);
    }

    ~GpuContext() {
        if (valid_) {
            device_.destroy();
        }
        if (window_ != nullptr) {
            SDL_DestroyWindow(window_);
        }
        if (sdl_initialized_) {
            SDL_Quit();
        }
    }

    GpuContext(const GpuContext&) = delete;
    GpuContext& operator=(const GpuContext&) = delete;

    [[nodiscard]] bool valid() const { return valid_; }
    [[nodiscard]] whale::rhi::Device& device() { return device_; }
    [[nodiscard]] const std::string& reason() const { return reason_; }

    void skip(const char* test_name) const {
        test::report_gpu_skip(test_name, reason_.c_str());
    }

private:
    void initialize(bool enable_async_compute, whale::u32 frames_in_flight,
                    whale::rhi::ApiVersion api_version = whale::rhi::ApiVersion::Latest,
                    bool force_multi_draw_loop = false) {
        if (!ensure_gpu_test_lock()) {
            reason_ = "GPU test lock unavailable";
            return;
        }
        if (!SDL_Init(SDL_INIT_VIDEO)) {
            reason_ = std::string("SDL_Init failed: ") + SDL_GetError();
            return;
        }
        sdl_initialized_ = true;
        window_ = SDL_CreateWindow("whale-rhi-v2-test", 64, 64, SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN);
        if (window_ == nullptr) {
            reason_ = std::string("SDL_CreateWindow failed: ") + SDL_GetError();
            return;
        }

        whale::rhi::DeviceDesc desc;
        desc.window_handle = window_;
        desc.width = 64;
        desc.height = 64;
        desc.enable_validation = true;
        desc.enable_async_compute = enable_async_compute;
        desc.frames_in_flight = frames_in_flight;
        desc.max_api_version = api_version;
        desc.force_multi_draw_loop = force_multi_draw_loop;
        desc.application_name = "whale-rhi-v2-test";
        if (!device_.create(desc)) {
            reason_ = api_version == whale::rhi::ApiVersion::Latest
                          ? "no Vulkan device"
                          : "no Vulkan device at the requested API version";
            return;
        }
        valid_ = true;
    }

    SDL_Window* window_ = nullptr;
    whale::rhi::Device device_;
    bool sdl_initialized_ = false;
    bool valid_ = false;
    std::string reason_;
};

inline std::vector<whale::u8> read_spirv_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        std::printf("    missing shader: %s\n", path.string().c_str());
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<whale::u8> data(static_cast<whale::usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

inline std::vector<whale::u8> read_test_spirv(const char* filename) {
#ifdef WHALE_R0_SHADER_DIR
    const std::filesystem::path path = test::absolute_path(WHALE_R0_SHADER_DIR) / filename;
#else
    const std::filesystem::path path = std::filesystem::path("shaders") / filename;
#endif
    return read_spirv_file(path);
}

// Same reader for the effect-shader directory: tests that exercise a SHIPPING
// module (a production shader under shaders/glsl, which samples/CMakeLists.txt
// also compiles into bin/shaders) read it from here, so one output has exactly
// one build rule.
inline std::vector<whale::u8> read_effect_spirv(const char* filename) {
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
    return read_spirv_file(test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / filename);
#else
    return read_spirv_file(std::filesystem::path("shaders") / filename);
#endif
}

} // namespace whale_gpu_test
