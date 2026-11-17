# Mosaic: cell grid, background streaming, data layers, one-file-per-actor
# persistence, velocity-predicted streaming sources, and the coarse HLOD
# handoff state. It builds headless on top of whale_scene; the renderer only
# consumes the proxy/stream state this module exposes.
add_library(whale_mosaic STATIC
    src/CellSource.cpp
    src/Mosaic.cpp
    src/MosaicHlod.cpp
    src/StreamingSource.cpp
    src/WorldAsset.cpp
)

target_include_directories(whale_mosaic PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_mosaic PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# Mosaic streams cell payloads from background readers and applies them to a
# Scene on the main thread.
find_package(Threads REQUIRED)
target_link_libraries(whale_mosaic PUBLIC whale_scene Threads::Threads)

if(MSVC)
    target_compile_options(whale_mosaic PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_mosaic PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
