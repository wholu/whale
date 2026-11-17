include(FetchContent)

# Windows: find a LunarG SDK even when the environment is not inherited by the current shell.
if(WIN32 AND NOT DEFINED VULKAN_SDK AND NOT DEFINED ENV{VULKAN_SDK})
    file(GLOB WHALE_VULKAN_SDK_DIRS "C:/VulkanSDK/*")
    if(WHALE_VULKAN_SDK_DIRS)
        list(SORT WHALE_VULKAN_SDK_DIRS)
        list(GET WHALE_VULKAN_SDK_DIRS -1 WHALE_VULKAN_SDK_LATEST)
        set(VULKAN_SDK "${WHALE_VULKAN_SDK_LATEST}" CACHE PATH "Vulkan SDK" FORCE)
        set(ENV{VULKAN_SDK} "${WHALE_VULKAN_SDK_LATEST}")
    endif()
endif()

find_package(Vulkan REQUIRED)

set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG release-3.4.18
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(SDL3)

if(TARGET SDL3::SDL3-static)
    set(WHALE_SDL3_TARGET SDL3::SDL3-static CACHE INTERNAL "SDL3 target")
elseif(TARGET SDL3::SDL3)
    set(WHALE_SDL3_TARGET SDL3::SDL3 CACHE INTERNAL "SDL3 target")
else()
    message(FATAL_ERROR "SDL3 target not found after FetchContent")
endif()

# Dear ImGui. The local resources/imgui checkout is master without docking; the editor
# fetches the upstream docking branch pinned to a commit so the reference tree stays
# untouched. Version: 1.93.1 WIP (docking).
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG d682dc41f58b98c9343ffbaa7d94f07e9024b3ca
    GIT_SHALLOW FALSE
)
FetchContent_MakeAvailable(imgui)


if(NOT TARGET whale_imgui)
    add_library(whale_imgui STATIC
        "${imgui_SOURCE_DIR}/imgui.cpp"
        "${imgui_SOURCE_DIR}/imgui_draw.cpp"
        "${imgui_SOURCE_DIR}/imgui_tables.cpp"
        "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
        "${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp"
        "${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp"
    )
    target_include_directories(whale_imgui PUBLIC
        "${imgui_SOURCE_DIR}"
        "${imgui_SOURCE_DIR}/backends"
    )
    target_link_libraries(whale_imgui PUBLIC Vulkan::Vulkan ${WHALE_SDL3_TARGET})
    target_compile_features(whale_imgui PUBLIC cxx_std_17)
    set_target_properties(whale_imgui PROPERTIES FOLDER "third_party")
endif()
