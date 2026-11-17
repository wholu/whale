add_library(whale_facet STATIC
    src/Animation.cpp
    src/Controls.cpp
    src/DataContext.cpp
    src/Document.cpp
    src/DrawList.cpp
    src/Json.cpp
    src/Panels.cpp
    src/Style.cpp
    src/Types.cpp
    src/UiRoot.cpp
    src/Widget.cpp
)

target_include_directories(whale_facet PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_facet PUBLIC cxx_std_${WHALE_CXX_STANDARD})

target_link_libraries(whale_facet PUBLIC
    whale_core
    whale_input
)

if(MSVC)
    target_compile_options(whale_facet PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_facet PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
