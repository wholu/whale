#include "whale/ui/ImGuiLayer.h"

#include "whale/core/Log.h"
#include "whale/platform/Window.h"
#include "whale/rhi/Device.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <utility>
#include <vector>

namespace whale::ui {
namespace {

// A fixed UI format keeps ImGui's main pipeline valid when the swapchain is recreated.
// The backend stores this pointer, so it must have static storage duration and be mutable.
VkFormat g_ui_format = VK_FORMAT_R8G8B8A8_UNORM;

void check_vk_result(VkResult result) {
    if (result != VK_SUCCESS) {
        WHALE_LOG_ERROR("ui", "ImGui Vulkan backend error: {}", static_cast<int>(result));
    }
}

} // namespace

ImGuiLayer::ImGuiLayer() = default;
ImGuiLayer::~ImGuiLayer() {
    shutdown();
}

bool ImGuiLayer::initialize(platform::Window& window, rhi::Device& device, const std::string& ini_path) {
    if (initialized_) {
        return true;
    }
    window_ = &window;
    device_ = &device;
    ini_path_ = ini_path;

    if (!ini_path_.empty()) {
        std::error_code error;
        const std::filesystem::path parent = std::filesystem::path(ini_path_).parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, error);
        }
    }

    IMGUI_CHECKVERSION();
    if (ImGui::CreateContext() == nullptr) {
        WHALE_LOG_ERROR("ui", "failed to create the ImGui context");
        return false;
    }

    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    // Multi-viewport needs extra swapchains and platform callbacks; deferred to M12.1.
    io.ConfigFlags &= ~ImGuiConfigFlags_ViewportsEnable;
    io.ConfigDpiScaleFonts = true;
    io.ConfigDpiScaleViewports = false;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    io.IniFilename = ini_path_.empty() ? nullptr : ini_path_.c_str();

    if (!ImGui_ImplSDL3_InitForVulkan(static_cast<SDL_Window*>(window.native_handle()))) {
        WHALE_LOG_ERROR("ui", "ImGui_ImplSDL3_InitForVulkan failed");
        ImGui::DestroyContext();
        return false;
    }

    const rhi::NativeDeviceHandles handles = device.native_handles();
    if (handles.instance == nullptr || handles.device == nullptr) {
        WHALE_LOG_ERROR("ui", "the RHI did not provide Vulkan handles");
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        return false;
    }

    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = handles.api_version;
    info.Instance = static_cast<VkInstance>(handles.instance);
    info.PhysicalDevice = static_cast<VkPhysicalDevice>(handles.physical_device);
    info.Device = static_cast<VkDevice>(handles.device);
    info.QueueFamily = handles.graphics_queue_family;
    info.Queue = static_cast<VkQueue>(handles.graphics_queue);
    // An internal pool is simpler than widening the RHI's pool API; ImGui owns both the
    // font-atlas texture descriptor and textures registered with AddTexture().
    info.DescriptorPoolSize = 8192;
    info.MinImageCount = std::max(2u, handles.min_image_count);
    info.ImageCount = std::max(info.MinImageCount, handles.swapchain_image_count);
    info.UseDynamicRendering = handles.dynamic_rendering;
    info.CheckVkResultFn = check_vk_result;
    if (info.UseDynamicRendering) {
        info.PipelineInfoMain.PipelineRenderingCreateInfo.sType =
            VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
        info.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
        info.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &g_ui_format;
    } else {
        info.PipelineInfoMain.RenderPass = static_cast<VkRenderPass>(
            device.offscreen_render_pass(rhi::TextureFormat::Rgba8Unorm, false, false, false));
        info.PipelineInfoMain.Subpass = 0;
        info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
        if (info.PipelineInfoMain.RenderPass == VK_NULL_HANDLE) {
            WHALE_LOG_ERROR("ui", "the render-pass fallback did not provide a UI render pass");
            ImGui_ImplSDL3_Shutdown();
            ImGui::DestroyContext();
            return false;
        }
    }

    if (!ImGui_ImplVulkan_Init(&info)) {
        WHALE_LOG_ERROR("ui", "ImGui_ImplVulkan_Init failed");
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        return false;
    }

    // Fonts are added before the first frame so the backend builds the atlas once.
    build_fonts();

    initialized_ = true;
    WHALE_LOG_INFO("ui", "ImGui {} initialized (docking, dynamic rendering: {}, font: {})",
                 IMGUI_VERSION, info.UseDynamicRendering ? "yes" : "no", font_name_);
    return true;
}

namespace {

// Concatenates ImGui range arrays into one list. Each source is a flat
// [first, last, first, last, ..., 0] array; the merged list gets a single
// terminator, because ImGui stops reading at the first zero.
std::vector<ImWchar> merge_glyph_ranges(std::initializer_list<const ImWchar*> sources) {
    std::vector<ImWchar> merged;
    for (const ImWchar* source : sources) {
        if (source == nullptr) {
            continue;
        }
        for (const ImWchar* cursor = source; cursor[0] != 0; cursor += 2) {
            merged.push_back(cursor[0]);
            merged.push_back(cursor[1]);
        }
    }
    merged.push_back(0);
    return merged;
}

} // namespace

void ImGuiLayer::build_fonts() {
    ImGuiIO& io = ImGui::GetIO();

    // The primary font carries Latin (and optionally Vietnamese) coverage. A
    // missing file is a warning, not a launch failure: the built-in bitmap font is
    // still readable ASCII.
    ImFont* primary = nullptr;
    std::vector<ImWchar> primary_ranges;
    const ImWchar* primary_range_ptr = nullptr;
    if (font_spec_.vietnamese_ranges) {
        primary_ranges = merge_glyph_ranges({io.Fonts->GetGlyphRangesDefault(),
                                             io.Fonts->GetGlyphRangesVietnamese()});
        primary_range_ptr = primary_ranges.data();
    }

    if (!font_spec_.primary_path.empty()) {
        ImFontConfig config;
        config.OversampleH = 2;
        config.OversampleV = 1;
        config.PixelSnapH = false;
        primary = io.Fonts->AddFontFromFileTTF(font_spec_.primary_path.c_str(), font_spec_.size_px,
                                              &config, primary_range_ptr);
        if (primary == nullptr) {
            WHALE_LOG_WARN("ui", "cannot load UI font '{}'; falling back to the built-in bitmap font",
                         font_spec_.primary_path);
        }
    }
    if (primary == nullptr) {
        primary = io.Fonts->AddFontDefault();
        font_name_ = "default";
    } else {
        font_name_ = font_spec_.primary_path;
    }

    if (!font_spec_.fallback_path.empty()) {
        // MergeMode appends glyphs to the previous font: ImGui looks the primary up
        // first and only uses the fallback for codepoints the primary lacks.
        std::vector<ImWchar> cjk_ranges;
        ImFontConfig merge;
        merge.MergeMode = true;
        merge.OversampleH = 2;
        merge.OversampleV = 1;
        const ImWchar* range_ptr = nullptr;
        if (font_spec_.cjk_ranges) {
            // Simplified Chinese common, Japanese and Korean share the ideograph
            // blocks; merging all three keeps one atlas usable for any CJK locale.
            cjk_ranges = merge_glyph_ranges({io.Fonts->GetGlyphRangesChineseSimplifiedCommon(),
                                            io.Fonts->GetGlyphRangesJapanese(),
                                            io.Fonts->GetGlyphRangesKorean()});
            range_ptr = cjk_ranges.data();
        }
        ImFont* fallback = io.Fonts->AddFontFromFileTTF(font_spec_.fallback_path.c_str(),
                                                       font_spec_.size_px, &merge, range_ptr);
        if (fallback == nullptr) {
            WHALE_LOG_WARN("ui", "cannot load fallback UI font '{}'; non-Latin text will not render",
                         font_spec_.fallback_path);
        } else {
            font_name_ += " + ";
            font_name_ += font_spec_.fallback_path;
        }
    }

    io.FontDefault = primary;
}

void ImGuiLayer::shutdown() {
    if (!initialized_) {
        return;
    }
    if (!retired_textures_.empty() && device_ != nullptr) {
        device_->wait_idle();
        collect_retired_textures(true);
    }
    // Shutdown order matters: backends first, then the context. The device must still be
    // alive because both backends destroy Vulkan/SDL objects.
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    initialized_ = false;
    device_ = nullptr;
    window_ = nullptr;
}

void ImGuiLayer::on_event(const platform::Event& event) {
    if (!initialized_ || event.native == nullptr) {
        return;
    }
    ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event*>(event.native));
}

void ImGuiLayer::begin_frame() {
    if (!initialized_) {
        return;
    }
    collect_retired_textures();
    ImGui_ImplSDL3_NewFrame();
    if (frame_scale_override_ > 0.0f) {
        ImGui::GetIO().DisplayFramebufferScale =
            ImVec2(frame_scale_override_, frame_scale_override_);
    }
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
}

void ImGuiLayer::end_frame() {
    if (!initialized_) {
        return;
    }
    ImGui::Render();
}

ImDrawData* ImGuiLayer::draw_data() const {
    return initialized_ ? ImGui::GetDrawData() : nullptr;
}

bool ImGuiLayer::wants_keyboard() const {
    return initialized_ && ImGui::GetIO().WantTextInput;
}

bool ImGuiLayer::wants_mouse() const {
    return initialized_ && ImGui::GetIO().WantCaptureMouse;
}

ImTextureID ImGuiLayer::add_texture(rhi::Texture& texture) {
    if (!initialized_) {
        return 0;
    }
    const VkDescriptorSet set = ImGui_ImplVulkan_AddTexture(
        static_cast<VkImageView>(texture.native_view()), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(set));
}

void ImGuiLayer::remove_texture(ImTextureID id) {
    if (!initialized_ || id == 0) {
        return;
    }
    // frame_index() names the next submission. Retiring at that boundary also covers
    // a texture referenced by draw data already assembled for the current frame.
    retired_textures_.push_back({id, device_->frame_index()});
}

void ImGuiLayer::collect_retired_textures(bool force) {
    if (!initialized_) {
        return;
    }
    for (auto texture = retired_textures_.begin(); texture != retired_textures_.end();) {
        if (force || (device_ != nullptr && device_->frame_completed(texture->frame_index))) {
            ImGui_ImplVulkan_RemoveTexture(
                reinterpret_cast<VkDescriptorSet>(static_cast<std::uintptr_t>(texture->id)));
            texture = retired_textures_.erase(texture);
        } else {
            ++texture;
        }
    }
}

void ImGuiLayer::sync_display_size() {
    if (!initialized_ || window_ == nullptr) {
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    int logical_width = 0;
    int logical_height = 0;
    SDL_GetWindowSize(static_cast<SDL_Window*>(window_->native_handle()), &logical_width,
                      &logical_height);
    io.DisplaySize = ImVec2(static_cast<f32>(logical_width), static_cast<f32>(logical_height));
    const f32 scale = window_->display_scale();
    io.DisplayFramebufferScale = ImVec2(scale, scale);
}

void ImGuiLayer::save_layout() {
    if (!initialized_ || ini_path_.empty()) {
        return;
    }
    ImGui::SaveIniSettingsToDisk(ini_path_.c_str());
}

} // namespace whale::ui
