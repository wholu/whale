// The sample's benchmark report metadata: one call that fills the report's
// header from the options, the live device and the profiler.
//
// Lifted out of samples/pbr/main.cpp by the module-layout split lane. The
// moved lines are byte-identical to the ones they came from, modulo the four
// spaces of indentation the outer block no longer needs (proved by
// build/verify_pbr_benchmark.py against HEAD); nothing else changed.

#include "PbrBenchmark.h"

#include "PbrOptions.h"
#include "PbrSceneTypes.h"

#include "whale/core/Config.h"
#include "whale/profiling/Bench.h"
#include "whale/renderer/Profiler.h"
#include "whale/rhi/Device.h"
#include "whale/rhi/Resources.h"

#include <cstdio>
#include <string>

#include <vulkan/vulkan.h>

namespace whale::pbr_sample {

Report describe_benchmark(const Options& options, rhi::Device& device,
                           renderer::Profiler& profiler) {
    Report bench_report;
    {
    profiling::Metadata& meta = bench_report.meta;
    meta.date = profiling::iso_date_today();
    meta.git_commit = profiling::default_git_commit();
    meta.build_type = profiling::build_type_name();
    meta.compiler = profiling::compiler_name();
    const std::string preset = read_environment("WHALE_BENCH_PRESET");
    meta.preset = preset.empty() ? "none" : preset;
    const std::string power_plan = read_environment("WHALE_BENCH_POWER_PLAN");
    meta.power_plan = power_plan.empty() ? "unknown" : power_plan;
    meta.scene = options.bench ? options.bench_scene : "pbr";
    meta.quality = options.bench ? options.bench_quality : "default";
    // The RHI only exposes FIFO today; record what actually ran, not what was requested.
    meta.present = "fifo";
    meta.label = options.bench_label;
    meta.width = device.width();
    meta.height = device.height();
    meta.seed = options.bench_seed;
    meta.run_index = options.bench_run_index;
    meta.scene_hash = profiling::hash_scene(meta.scene, meta.quality, meta.seed, meta.width,
                                            meta.height);
    meta.gpu_timing = profiler.gpu_timing();
    meta.render_off = false;
    meta.os = kPlatformWindows ? "Windows" : (kPlatformApple ? "macOS" : "Linux");

    const rhi::NativeDeviceHandles handles = device.native_handles();
    if (handles.physical_device != nullptr) {
        VkPhysicalDeviceDriverProperties driver_properties{};
        driver_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
        VkPhysicalDeviceProperties2 properties{};
        properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties.pNext = &driver_properties;
        vkGetPhysicalDeviceProperties2(static_cast<VkPhysicalDevice>(handles.physical_device),
                                       &properties);
        meta.adapter = properties.properties.deviceName;
        meta.vendor_id = properties.properties.vendorID;
        meta.device_id = properties.properties.deviceID;
        meta.api_version = properties.properties.apiVersion;
        char driver[64]{};
        std::snprintf(driver, sizeof(driver), "%u.%u.%u",
                      VK_VERSION_MAJOR(properties.properties.driverVersion),
                      VK_VERSION_MINOR(properties.properties.driverVersion),
                      VK_VERSION_PATCH(properties.properties.driverVersion));
        meta.driver = driver;
        meta.driver_info = std::string(driver_properties.driverName) + " " +
                           std::string(driver_properties.driverInfo);
    }
    bench_report.requested_frames = options.bench_frames;
    bench_report.warmup_frames = options.bench_warmup;
    bench_report.passes.clear();
    bench_report.frames.reserve(options.bench ? options.bench_frames : 0);
    if (options.bench) {
        // Empty window until the measured phase starts; results resolve two frames late.
        profiler.set_collection_window(1, 0);
    }
    }
    return bench_report;
}

} // namespace whale::pbr_sample

