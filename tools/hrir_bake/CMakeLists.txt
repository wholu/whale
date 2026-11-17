# Bakes the shipped, modeled HRIR dataset (WAVs + manifest.json).
# Register with `add_subdirectory(hrir_bake)` from tools/CMakeLists.txt.
add_executable(whale_hrir_bake main.cpp)
target_link_libraries(whale_hrir_bake PRIVATE whale_audio)

if(MSVC)
    target_compile_options(whale_hrir_bake PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_hrir_bake PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
