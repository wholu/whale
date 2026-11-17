add_library(whale_ui STATIC
    src/ImGuiLayer.cpp
    src/UiRenderer.cpp
    src/UiTheme.cpp
    src/FacetPainter.cpp
)

target_include_directories(whale_ui PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_ui PUBLIC
    whale_core
    whale_platform
    whale_rhi_backend
    whale_imgui
    whale_facet
)

if(MSVC)
    target_compile_options(whale_ui PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_ui PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
