#include "whale/renderer/FrameGraph.h"

#include "whale/core/Log.h"
#include "whale/rhi/ImplicitWriteTracker.h"
#include "whale/renderer/Profiler.h"

#include <algorithm>
#include <fstream>
#include <limits>
#include <optional>
#include <queue>
#include <utility>

namespace whale::renderer {
namespace {

[[nodiscard]] std::string resource_name(TextureHandle handle) {
    if (handle == FrameGraph::kBackbuffer) {
        return "backbuffer";
    }
    return "texture_" + std::to_string(handle);
}

// Closes a profiler scope on every exit path, including `continue` on an invalid pass.
struct ScopedProfile {
    Profiler* profiler = nullptr;
    rhi::CommandList* commands = nullptr;
    ~ScopedProfile() {
        if (profiler != nullptr) {
            profiler->end_scope(*commands);
        }
    }
};

} // namespace

FrameGraph::FrameGraph(rhi::Device& device) : device_(device) {
    // Index 0 is invalid. Index 1 is always the backbuffer sentinel, reserved before
    // import_backbuffer() so a transient can never collide with it.
    resources_.emplace_back();
    resources_.emplace_back();
    resources_[kBackbuffer].handle = kBackbuffer;
    resources_[kBackbuffer].imported = true;
}

FrameGraph::~FrameGraph() = default;

void FrameGraph::set_render_scale(f32 scale) {
    render_scale_ = std::clamp(scale, kMinRenderScale, kMaxRenderScale);
}

Extent2D FrameGraph::scene_extent() const {
    return render_extent(device_.width(), device_.height(), render_scale_);
}

bool FrameGraph::is_valid(TextureHandle handle) const {
    return handle != kInvalid && handle < resources_.size();
}

FrameGraph::Resource& FrameGraph::resource(TextureHandle handle) {
    WHALE_ASSERT(handle < resources_.size(), "Invalid frame graph texture handle");
    return resources_[handle];
}

const FrameGraph::Resource& FrameGraph::resource(TextureHandle handle) const {
    WHALE_ASSERT(handle < resources_.size(), "Invalid frame graph texture handle");
    return resources_[handle];
}

TextureHandle FrameGraph::import_backbuffer() {
    if (resources_.size() <= kBackbuffer) {
        resources_.emplace_back();
        resources_[kBackbuffer].handle = kBackbuffer;
        resources_[kBackbuffer].imported = true;
    }
    resources_[kBackbuffer].desc.width = device_.width();
    resources_[kBackbuffer].desc.height = device_.height();
    resources_[kBackbuffer].desc.format = device_.swapchain_format();
    resources_[kBackbuffer].desc.usage = device_.swapchain_usage();
    return kBackbuffer;
}

TextureHandle FrameGraph::import_texture(rhi::Texture& texture) {
    Resource entry;
    entry.handle = static_cast<TextureHandle>(resources_.size());
    entry.imported = false;
    entry.external = &texture;
    entry.desc.width = texture.width();
    entry.desc.height = texture.height();
    entry.desc.format = texture.format();
    entry.desc.usage = rhi::TextureUsage::Sampled;
    entry.desc.layers = 1;
    entry.desc.name = "imported_texture";
    resources_.push_back(std::move(entry));
    return resources_.back().handle;
}

TextureHandle FrameGraph::create_texture(const rhi::TextureDesc& desc) {
    auto texture = device_.create_texture(desc);
    if (!texture) {
        WHALE_LOG_ERROR("framegraph", "failed to create transient texture '{}'", desc.name);
        return kInvalid;
    }

    Resource entry;
    entry.handle = static_cast<TextureHandle>(resources_.size());
    entry.imported = false;
    entry.desc = desc;
    entry.owned = std::move(texture);
    resources_.push_back(std::move(entry));
    return resources_.back().handle;
}

void FrameGraph::add_clear_pass(std::string_view name, TextureHandle target, const rhi::ClearColor& color) {
    if (!is_valid(target)) {
        WHALE_LOG_ERROR("framegraph", "clear pass '{}' has an invalid target handle", name);
        return;
    }
    Pass pass;
    pass.name = std::string(name);
    pass.type = PassType::Clear;
    pass.write = target;
    pass.clear = color;
    passes_.push_back(std::move(pass));
}

void FrameGraph::add_copy_pass(std::string_view name, TextureHandle source, TextureHandle destination) {
    if (!is_valid(source) || !is_valid(destination)) {
        WHALE_LOG_ERROR("framegraph", "copy pass '{}' has an invalid resource handle", name);
        return;
    }
    Pass pass;
    pass.name = std::string(name);
    pass.type = PassType::Copy;
    pass.read = source;
    pass.write = destination;
    passes_.push_back(std::move(pass));
}

void FrameGraph::add_raster_pass(std::string_view name, TextureHandle target, bool load_existing,
                                 const rhi::ClearColor& clear,
                                 std::function<void(rhi::CommandList&)> execute) {
    RasterTargets targets;
    targets.color = target;
    targets.load_color = load_existing;
    targets.clear = clear;
    add_raster_pass(name, targets, std::move(execute));
}

bool FrameGraph::validate_raster_targets(const RasterTargets& targets, std::string* error) {
    const auto fail = [error](std::string_view message) {
        if (error != nullptr) {
            *error = std::string(message);
        }
        return false;
    };
    if (targets.color == kInvalid) {
        return fail("color target is invalid");
    }
    // Slots are a prefix: a later attachment without every earlier one would make
    // begin_rendering_mrt() receive a null image view for the hole.
    if (targets.color1 == kInvalid && (targets.color2 != kInvalid || targets.color3 != kInvalid)) {
        return fail("color2/color3 require color1; MRT attachments must be contiguous");
    }
    if (targets.color2 == kInvalid && targets.color3 != kInvalid) {
        return fail("color3 requires color2; MRT attachments must be contiguous");
    }
    // The imported backbuffer is a single presentable image, so it cannot carry extra targets.
    if (targets.color == kBackbuffer &&
        (targets.color1 != kInvalid || targets.color2 != kInvalid || targets.color3 != kInvalid)) {
        return fail("the backbuffer is single-target; MRT attachments require an offscreen color");
    }
    // One texture cannot be bound to two attachment points (or as both color and depth).
    // The backbuffer is a single presentable image, so it may only occupy the first slot.
    if (targets.color1 == kBackbuffer || targets.color2 == kBackbuffer ||
        targets.color3 == kBackbuffer || targets.depth == kBackbuffer) {
        return fail("the backbuffer cannot be an extra color or depth attachment");
    }
    const TextureHandle attachments[5] = {targets.color, targets.color1, targets.color2,
                                          targets.color3, targets.depth};
    for (u32 index = 0; index < 5; ++index) {
        if (attachments[index] == kInvalid) {
            continue;
        }
        for (u32 other = index + 1; other < 5; ++other) {
            if (attachments[index] == attachments[other]) {
                return fail("the same texture is bound to more than one attachment point");
            }
        }
    }
    return true;
}

void FrameGraph::add_raster_pass(std::string_view name, const RasterTargets& targets,
                                 std::function<void(rhi::CommandList&)> execute) {
    std::string error;
    if (!validate_raster_targets(targets, &error)) {
        WHALE_LOG_ERROR("framegraph", "raster pass '{}' rejects its attachments: {}", name, error);
        return;
    }
    if (!is_valid(targets.color)) {
        WHALE_LOG_ERROR("framegraph", "raster pass '{}' has an invalid color target", name);
        return;
    }
    if (targets.depth != kInvalid && !is_valid(targets.depth)) {
        WHALE_LOG_ERROR("framegraph", "raster pass '{}' has an invalid depth target", name);
        return;
    }
    if (targets.color1 != kInvalid && !is_valid(targets.color1)) {
        WHALE_LOG_ERROR("framegraph", "raster pass '{}' has an invalid second color target", name);
        return;
    }
    if (targets.color2 != kInvalid && !is_valid(targets.color2)) {
        WHALE_LOG_ERROR("framegraph", "raster pass '{}' has an invalid third color target", name);
        return;
    }
    if (targets.color3 != kInvalid && !is_valid(targets.color3)) {
        WHALE_LOG_ERROR("framegraph", "raster pass '{}' has an invalid fourth color target", name);
        return;
    }
    Pass pass;
    pass.name = std::string(name);
    pass.type = PassType::Raster;
    pass.write = targets.color;
    pass.write1 = targets.color1;
    pass.write2 = targets.color2;
    pass.write3 = targets.color3;
    pass.depth = targets.depth;
    pass.load_existing = targets.load_color;
    pass.load_depth = targets.load_depth;
    pass.clear = targets.clear;
    pass.clear_depth = targets.clear_depth;
    pass.execute = std::move(execute);
    passes_.push_back(std::move(pass));
}

void FrameGraph::add_indirect_pass(std::string_view name, const RasterTargets& targets,
                                   std::function<void(rhi::CommandList&)> execute) {
    std::string error;
    if (!validate_raster_targets(targets, &error)) {
        WHALE_LOG_ERROR("framegraph", "indirect pass '{}' rejects its attachments: {}", name, error);
        return;
    }
    if (!is_valid(targets.color)) {
        WHALE_LOG_ERROR("framegraph", "indirect pass '{}' has an invalid color target", name);
        return;
    }
    if (targets.depth != kInvalid && !is_valid(targets.depth)) {
        WHALE_LOG_ERROR("framegraph", "indirect pass '{}' has an invalid depth target", name);
        return;
    }
    if (targets.color1 != kInvalid && !is_valid(targets.color1)) {
        WHALE_LOG_ERROR("framegraph", "indirect pass '{}' has an invalid second color target", name);
        return;
    }
    if (targets.color2 != kInvalid && !is_valid(targets.color2)) {
        WHALE_LOG_ERROR("framegraph", "indirect pass '{}' has an invalid third color target", name);
        return;
    }
    if (targets.color3 != kInvalid && !is_valid(targets.color3)) {
        WHALE_LOG_ERROR("framegraph", "indirect pass '{}' has an invalid fourth color target", name);
        return;
    }
    Pass pass;
    pass.name = std::string(name);
    pass.type = PassType::Indirect;
    pass.write = targets.color;
    pass.write1 = targets.color1;
    pass.write2 = targets.color2;
    pass.write3 = targets.color3;
    pass.depth = targets.depth;
    pass.load_existing = targets.load_color;
    pass.load_depth = targets.load_depth;
    pass.clear = targets.clear;
    pass.clear_depth = targets.clear_depth;
    pass.execute = std::move(execute);
    passes_.push_back(std::move(pass));
}

void FrameGraph::add_compute_pass(std::string_view name, std::span<const TextureHandle> reads,
                                  std::span<const TextureHandle> writes,
                                  std::function<void(rhi::CommandList&)> execute) {
    Pass pass;
    pass.name = std::string(name);
    pass.type = PassType::Compute;
    for (const TextureHandle handle : reads) {
        if (!is_valid(handle)) {
            WHALE_LOG_ERROR("framegraph", "compute pass '{}' has an invalid read handle", name);
            return;
        }
        pass.reads.push_back(handle);
    }
    for (const TextureHandle handle : writes) {
        if (!is_valid(handle)) {
            WHALE_LOG_ERROR("framegraph", "compute pass '{}' has an invalid write handle", name);
            return;
        }
        pass.writes.push_back(handle);
    }
    pass.execute = std::move(execute);
    passes_.push_back(std::move(pass));
}

void FrameGraph::add_pass_dependency(std::string_view pass_name, std::string_view depends_on) {
    for (Pass& pass : passes_) {
        if (pass.name == pass_name) {
            pass.depends_on.emplace_back(depends_on);
            return;
        }
    }
    WHALE_LOG_WARN("framegraph", "add_pass_dependency() could not find pass '{}'", pass_name);
}

void FrameGraph::add_depth_pass(std::string_view name, TextureHandle target, u32 layer, bool load_existing,
                                f32 clear_depth, std::function<void(rhi::CommandList&)> execute) {
    if (!is_valid(target)) {
        WHALE_LOG_ERROR("framegraph", "depth pass '{}' has an invalid target", name);
        return;
    }
    Pass pass;
    pass.name = std::string(name);
    pass.type = PassType::Depth;
    pass.write = target;
    pass.depth_layer = layer;
    pass.load_existing = load_existing;
    pass.clear_depth = clear_depth;
    pass.execute = std::move(execute);
    passes_.push_back(std::move(pass));
}

void FrameGraph::add_depth_array_pass(std::string_view name, TextureHandle target,
                                      std::function<void(rhi::CommandList&)> execute) {
    if (!is_valid(target)) {
        WHALE_LOG_ERROR("framegraph", "depth array pass '{}' has an invalid target", name);
        return;
    }
    Pass pass;
    pass.name = std::string(name);
    pass.type = PassType::DepthArray;
    pass.write = target;
    pass.execute = std::move(execute);
    passes_.push_back(std::move(pass));
}

void FrameGraph::add_read(std::string_view pass_name, TextureHandle read) {
    if (!is_valid(read)) {
        WHALE_LOG_ERROR("framegraph", "read on pass '{}' has an invalid handle", pass_name);
        return;
    }
    for (Pass& pass : passes_) {
        if (pass.name == pass_name) {
            pass.reads.push_back(read);
            return;
        }
    }
    WHALE_LOG_WARN("framegraph", "add_read() could not find pass '{}'", pass_name);
}

void FrameGraph::add_side_effect(TextureHandle resource) {
    if (!is_valid(resource)) {
        WHALE_LOG_ERROR("framegraph", "side effect has an invalid handle");
        return;
    }
    side_effects_.push_back(resource);
}

rhi::Texture* FrameGraph::texture(TextureHandle handle) {
    if (!is_valid(handle)) {
        return nullptr;
    }
    Resource& entry = resource(handle);
    return entry.owned ? entry.owned.get() : entry.external;
}

const rhi::Texture* FrameGraph::texture(TextureHandle handle) const {
    if (!is_valid(handle)) {
        return nullptr;
    }
    const Resource& entry = resource(handle);
    return entry.owned ? entry.owned.get() : entry.external;
}

void FrameGraph::set_backbuffer(rhi::Texture& texture) {
    if (&texture != &device_.backbuffer()) {
        WHALE_LOG_ERROR("framegraph", "set_backbuffer() must receive the acquired swapchain image");
        backbuffer_ = nullptr;
        return;
    }
    backbuffer_ = &texture;
    if (resources_.size() > kBackbuffer) {
        resources_[kBackbuffer].external = &texture;
    }
}

void FrameGraph::compile() {
    order_.clear();
    for (Pass& pass : passes_) {
        pass.live = false;
    }

    // Backward liveness: a pass survives if it writes the imported backbuffer or writes a
    // resource that a surviving pass reads. Attached depth counts as a write. Explicit pass
    // dependencies also keep their producer alive even when only a buffer links the two
    // passes (compute culling -> indirect raster). `needed` and `forced` only grow, and the
    // scan repeats until neither changes. A consumer declared before its producer therefore
    // forces that producer live on the next iteration instead of being dropped because the
    // reverse scan had not reached the consumer yet.
    const auto find_pass = [this](std::string_view name) -> u32 {
        for (u32 index = 0; index < passes_.size(); ++index) {
            if (passes_[index].name == name) {
                return index;
            }
        }
        return std::numeric_limits<u32>::max();
    };

    std::vector<bool> forced(passes_.size(), false);
    std::vector<bool> needed(resources_.size(), false);
    for (const TextureHandle handle : side_effects_) {
        needed[handle] = true;
    }
    for (;;) {
        for (Pass& pass : passes_) {
            pass.live = false;
        }

        bool grew = false;
        const auto require = [&needed, &grew](TextureHandle handle) {
            if (handle != kInvalid && !needed[handle]) {
                needed[handle] = true;
                grew = true;
            }
        };

        for (usize index = passes_.size(); index-- > 0;) {
            Pass& pass = passes_[index];
            bool writes_imported = (pass.write != kInvalid && resource(pass.write).imported) ||
                                   (pass.write1 != kInvalid && resource(pass.write1).imported) ||
                                   (pass.write2 != kInvalid && resource(pass.write2).imported) ||
                                   (pass.write3 != kInvalid && resource(pass.write3).imported) ||
                                   (pass.depth != kInvalid && resource(pass.depth).imported);
            bool writes_needed = (pass.write != kInvalid && needed[pass.write]) ||
                                 (pass.write1 != kInvalid && needed[pass.write1]) ||
                                 (pass.write2 != kInvalid && needed[pass.write2]) ||
                                 (pass.write3 != kInvalid && needed[pass.write3]) ||
                                 (pass.depth != kInvalid && needed[pass.depth]);
            for (const TextureHandle handle : pass.writes) {
                writes_imported = writes_imported || resource(handle).imported;
                writes_needed = writes_needed || needed[handle];
            }

            if (!forced[index] && !writes_imported && !writes_needed) {
                continue;
            }

            pass.live = true;
            require(pass.read);
            for (const TextureHandle handle : pass.reads) {
                require(handle);
            }
            for (const std::string& dependency : pass.depends_on) {
                const u32 producer = find_pass(dependency);
                if (producer != std::numeric_limits<u32>::max() && !forced[producer]) {
                    forced[producer] = true;
                    grew = true;
                }
            }
        }

        if (!grew) {
            break;
        }
    }

    // Version resources in declaration order:
    //   RAW: the reader depends on the previous writer.
    //   WAW: the new writer depends on the previous writer.
    //   WAR: the new writer depends on all readers since the previous write.
    //
    // Pass indices are dense from zero, so zero is a valid endpoint. Only the no-pass
    // sentinel may suppress an edge; initializing last_writer with TextureHandle::kInvalid
    // (zero) silently dropped every RAW/WAW edge whose producer was the first pass.
    constexpr u32 kNoPass = std::numeric_limits<u32>::max();
    std::vector<u32> last_writer(resources_.size(), kNoPass);
    std::vector<std::vector<u32>> last_readers(resources_.size());
    std::vector<std::vector<u32>> edges(passes_.size());
    std::vector<u32> indegree(passes_.size(), 0);

    const auto add_edge = [&edges, &indegree](u32 from, u32 to) {
        if (from == kNoPass || to == kNoPass || from == to) {
            return;
        }
        auto& list = edges[from];
        if (std::find(list.begin(), list.end(), to) == list.end()) {
            list.push_back(to);
            ++indegree[to];
        }
    };

    u32 live_count = 0;
    for (u32 index = 0; index < passes_.size(); ++index) {
        if (!passes_[index].live) {
            continue;
        }
        ++live_count;

        const Pass& pass = passes_[index];
        std::vector<TextureHandle> reads = pass.reads;
        if (pass.read != kInvalid) {
            reads.push_back(pass.read);
        }
        const auto is_written = [&pass](TextureHandle handle) {
            return handle == pass.write || handle == pass.write1 || handle == pass.write2 ||
                   handle == pass.write3 || handle == pass.depth ||
                   std::find(pass.writes.begin(), pass.writes.end(), handle) != pass.writes.end();
        };
        for (const TextureHandle handle : reads) {
            if (!is_valid(handle)) {
                continue;
            }
            if (last_writer[handle] != kNoPass) {
                add_edge(last_writer[handle], index);
            }
            if (!is_written(handle)) {
                last_readers[handle].push_back(index);
            }
        }

        // Color targets, attached depth, and compute storage writes all version a resource.
        std::vector<TextureHandle> writes = {pass.write, pass.write1, pass.write2, pass.write3, pass.depth};
        writes.insert(writes.end(), pass.writes.begin(), pass.writes.end());
        for (const TextureHandle handle : writes) {
            if (handle == kInvalid || !is_valid(handle)) {
                continue;
            }
            const bool first_write = last_writer[handle] == kNoPass;
            if (!first_write) {
                add_edge(last_writer[handle], index);
            }
            // A transient has no previous-frame contents, so a reader declared before its first
            // writer consumes that write: order the writer before the reader. Imported textures
            // keep the declaration-order WAR rule because their earlier reads sample the prior
            // frame and the new writer must not clobber them.
            if (first_write && resource(handle).owned != nullptr &&
                !last_readers[handle].empty()) {
                for (const u32 reader : last_readers[handle]) {
                    add_edge(index, reader);
                }
                // Keep the readers: a second writer of the same transient must still follow
                // them so they never observe the newer version.
            } else {
                for (const u32 reader : last_readers[handle]) {
                    add_edge(reader, index);
                }
                last_readers[handle].clear();
            }
            last_writer[handle] = index;
        }

        // Explicit ordering for passes that share only a buffer (for example compute culling
        // filling indirect arguments consumed by an indirect raster pass).
        for (const std::string& dependency : pass.depends_on) {
            const u32 producer = find_pass(dependency);
            if (producer != std::numeric_limits<u32>::max() && passes_[producer].live) {
                add_edge(producer, index);
            }
        }
    }

    std::priority_queue<u32, std::vector<u32>, std::greater<>> ready;
    for (u32 index = 0; index < passes_.size(); ++index) {
        if (passes_[index].live && indegree[index] == 0) {
            ready.push(index);
        }
    }

    while (!ready.empty()) {
        const u32 index = ready.top();
        ready.pop();
        order_.push_back(index);
        for (u32 consumer : edges[index]) {
            if (--indegree[consumer] == 0) {
                ready.push(consumer);
            }
        }
    }

    if (order_.size() != live_count) {
        WHALE_LOG_WARN("framegraph", "cycle detected; falling back to insertion order");
        order_.clear();
        for (u32 index = 0; index < passes_.size(); ++index) {
            if (passes_[index].live) {
                order_.push_back(index);
            }
        }
    }

    WHALE_LOG_INFO("framegraph", "compiled {} pass(es), {} live", passes_.size(), order_.size());
}

void FrameGraph::execute(rhi::CommandList& commands) {
    if (profiler_ != nullptr) {
        profiler_->begin_scope("graph", commands);
    }
    struct GraphScope {
        Profiler* profiler = nullptr;
        rhi::CommandList* commands = nullptr;
        ~GraphScope() {
            if (profiler != nullptr) {
                profiler->end_scope(*commands);
            }
        }
    } graph_scope{profiler_, &commands};

    if (backbuffer_ == nullptr || !is_valid(kBackbuffer)) {
        WHALE_LOG_ERROR("framegraph", "execute() requires an imported and bound backbuffer");
        return;
    }

    resources_[kBackbuffer].external = backbuffer_;

    const auto resolve = [this](TextureHandle handle) -> rhi::Texture* {
        if (!is_valid(handle)) {
            return nullptr;
        }
        Resource& entry = resource(handle);
        return entry.owned ? entry.owned.get() : entry.external;
    };

    for (const u32 index : order_) {
        const Pass& pass = passes_[index];
        if (profiler_ != nullptr) {
            profiler_->begin_pass(pass.name, commands);
        }
        ScopedProfile pass_scope{profiler_, &commands};
        // The graph's transitions / clears / copies are recorded by the CommandList hooks; this
        // scope attaches the pass name to those host-side write/access labels. With validation
        // off the optional stays empty, so the default path does no tracker work at all.
        std::optional<rhi::ImplicitWriteLabelScope> validation_scope;
        if (device_.validation_enabled()) {
            validation_scope.emplace(&commands, std::string("FrameGraph:") + pass.name);
        }

        // Sampled inputs must be in ShaderRead before the pass records its draw. Attached
        // depth stays in DepthAttachment and the color write is transitioned below.
        for (const TextureHandle handle : pass.reads) {
            if (handle == kInvalid || handle == pass.write || handle == pass.write1 ||
                handle == pass.write2 || handle == pass.write3 || handle == pass.depth) {
                continue;
            }
            if (std::find(pass.writes.begin(), pass.writes.end(), handle) != pass.writes.end()) {
                continue;
            }
            if (rhi::Texture* sampled = resolve(handle)) {
                commands.transition(*sampled, rhi::TextureLayout::ShaderRead);
            }
        }
        if (pass.read != kInvalid && pass.read != pass.write && pass.read != pass.write1 &&
            pass.read != pass.write2 && pass.read != pass.write3 && pass.read != pass.depth) {
            if (rhi::Texture* sampled = resolve(pass.read)) {
                commands.transition(*sampled, rhi::TextureLayout::ShaderRead);
            }
        }

        switch (pass.type) {
        case PassType::Clear: {
            rhi::Texture* target = resolve(pass.write);
            if (target == nullptr) {
                WHALE_LOG_ERROR("framegraph", "clear pass '{}' has no texture", pass.name);
                continue;
            }
            commands.transition(*target, rhi::TextureLayout::TransferDst);
            commands.clear_color(*target, pass.clear);
            break;
        }
        case PassType::Copy: {
            rhi::Texture* source = resolve(pass.read);
            rhi::Texture* destination = resolve(pass.write);
            if (source == nullptr || destination == nullptr) {
                WHALE_LOG_ERROR("framegraph", "copy pass '{}' has a missing texture", pass.name);
                continue;
            }
            commands.transition(*source, rhi::TextureLayout::TransferSrc);
            commands.transition(*destination, rhi::TextureLayout::TransferDst);
            commands.copy_texture(*source, *destination);
            break;
        }
        case PassType::Raster:
        case PassType::Indirect: {
            rhi::Texture* target = resolve(pass.write);
            if (target == nullptr) {
                WHALE_LOG_ERROR("framegraph", "raster pass '{}' has no color texture", pass.name);
                continue;
            }
            rhi::Texture* target1 = resolve(pass.write1);
            rhi::Texture* target2 = resolve(pass.write2);
            rhi::Texture* target3 = resolve(pass.write3);
            // Defense in depth for a hand-built or legacy pass: add_raster_pass() already
            // rejects gaps, but a null in the middle of the chain must never reach
            // begin_rendering_mrt() as a missing color view.
            rhi::Texture* colors[4] = {target, target1, target2, target3};
            u32 color_count = 0;
            for (u32 index = 0; index < 4; ++index) {
                if (colors[index] != nullptr) {
                    color_count = index + 1;
                }
            }
            bool contiguous = true;
            for (u32 index = 0; index < color_count; ++index) {
                contiguous = contiguous && colors[index] != nullptr;
            }
            if (!contiguous) {
                WHALE_LOG_ERROR("framegraph",
                              "raster pass '{}' has non-contiguous color attachments; skipping",
                              pass.name);
                continue;
            }

            commands.transition(*target, rhi::TextureLayout::ColorAttachment);
            if (target1 != nullptr) {
                commands.transition(*target1, rhi::TextureLayout::ColorAttachment);
            }
            if (target2 != nullptr) {
                commands.transition(*target2, rhi::TextureLayout::ColorAttachment);
            }
            if (target3 != nullptr) {
                commands.transition(*target3, rhi::TextureLayout::ColorAttachment);
            }

            if (target == backbuffer_) {
                commands.begin_backbuffer_rendering(pass.load_existing, pass.clear, pass.clear_depth);
            } else {
                rhi::Texture* depth = resolve(pass.depth);
                if (depth != nullptr) {
                    commands.transition(*depth, rhi::TextureLayout::DepthAttachment);
                }
                if (color_count > 1u) {
                    commands.begin_rendering_mrt(
                        std::span<rhi::Texture* const>(colors, color_count), depth, pass.load_existing,
                        pass.clear, pass.load_depth, pass.clear_depth);
                } else {
                    commands.begin_rendering(*target, depth, pass.load_existing, pass.clear,
                                             pass.load_depth, pass.clear_depth);
                }
            }

            if (pass.execute) {
                pass.execute(commands);
            }
            commands.end_rendering();
            break;
        }
        case PassType::Depth: {
            rhi::Texture* target = resolve(pass.write);
            if (target == nullptr) {
                WHALE_LOG_ERROR("framegraph", "depth pass '{}' has no depth texture", pass.name);
                continue;
            }
            commands.transition(*target, rhi::TextureLayout::DepthAttachment);
            commands.begin_depth_rendering(*target, pass.depth_layer, pass.load_existing, pass.clear_depth);
            if (pass.execute) {
                pass.execute(commands);
            }
            commands.end_rendering();
            break;
        }
        case PassType::DepthArray: {
            rhi::Texture* target = resolve(pass.write);
            if (target == nullptr) {
                WHALE_LOG_ERROR("framegraph", "depth array pass '{}' has no depth texture", pass.name);
                continue;
            }
            commands.transition(*target, rhi::TextureLayout::DepthAttachment);
            if (pass.execute) {
                pass.execute(commands);
            }
            break;
        }
        case PassType::Compute: {
            for (const TextureHandle handle : pass.writes) {
                if (rhi::Texture* storage = resolve(handle)) {
                    commands.transition(*storage, rhi::TextureLayout::General);
                }
            }
            if (pass.execute) {
                pass.execute(commands);
            }
            break;
        }
        }
    }

    // The image was acquired for presentation; always return it to Present, even when every
    // backbuffer pass was culled.
    commands.transition(*backbuffer_, rhi::TextureLayout::Present);
}

void FrameGraph::dump_dot(std::string_view path) const {
    std::ofstream file{std::string(path)};
    if (!file) {
        WHALE_LOG_WARN("framegraph", "failed to open '{}' for DOT output", path);
        return;
    }

    file << "digraph FrameGraph {\n";
    file << "  rankdir=LR;\n";
    file << "  node [shape=box, fontname=\"Consolas\"];\n";

    for (u32 index = 0; index < passes_.size(); ++index) {
        const Pass& pass = passes_[index];
        file << "  p" << index << " [label=\"" << pass.name << "\\npass " << index << "\"";
        if (!pass.live) {
            file << ", style=dashed, color=gray";
        }
        file << "];\n";
    }

    for (u32 handle = 1; handle < resources_.size(); ++handle) {
        file << "  r" << handle << " [shape=ellipse, label=\"" << resource_name(handle) << "\"";
        if (resource(handle).imported) {
            file << ", style=filled, fillcolor=lightblue";
        }
        file << "];\n";
    }

    for (u32 index = 0; index < passes_.size(); ++index) {
        const Pass& pass = passes_[index];
        if (!pass.live) {
            continue;
        }
        if (pass.read != kInvalid) {
            file << "  r" << pass.read << " -> p" << index << " [label=\"read\"];\n";
        }
        for (const TextureHandle handle : pass.reads) {
            file << "  r" << handle << " -> p" << index << " [label=\"read\"];\n";
        }
        if (pass.write != kInvalid) {
            file << "  p" << index << " -> r" << pass.write << " [label=\"write\"];\n";
        }
        if (pass.write1 != kInvalid) {
            file << "  p" << index << " -> r" << pass.write1 << " [label=\"write1\"];\n";
        }
        if (pass.write2 != kInvalid) {
            file << "  p" << index << " -> r" << pass.write2 << " [label=\"write2\"];\n";
        }
        if (pass.write3 != kInvalid) {
            file << "  p" << index << " -> r" << pass.write3 << " [label=\"write3\"];\n";
        }
        if (pass.depth != kInvalid) {
            file << "  p" << index << " -> r" << pass.depth << " [label=\"depth\"];\n";
        }
        for (const TextureHandle handle : pass.writes) {
            file << "  p" << index << " -> r" << handle << " [label=\"storage\"];\n";
        }
        for (const std::string& dependency : pass.depends_on) {
            for (u32 candidate = 0; candidate < passes_.size(); ++candidate) {
                if (passes_[candidate].name == dependency) {
                    file << "  p" << candidate << " -> p" << index
                         << " [label=\"order\", style=dotted];\n";
                    break;
                }
            }
        }
    }

    file << "}\n";
}

} // namespace whale::renderer
