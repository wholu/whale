add_library(whale_core STATIC
    src/AppPaths.cpp
    src/AsyncPageSaver.cpp
    src/Assert.cpp
    src/AtomicFile.cpp
    src/Log.cpp
    src/PagedHeightfield.cpp
    src/PageProvider.cpp
    src/PageStreamer.cpp
    src/ShadowCascade.cpp
    src/Subsystem.cpp
    src/UploadScheduler.cpp
)

target_include_directories(whale_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_core PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# PUBLIC so every consumer sees the same capability truth table as whale_core.
target_compile_definitions(whale_core PUBLIC
    WHALE_ENABLE_MOBILE_RENDERER=$<BOOL:${WHALE_ENABLE_MOBILE_RENDERER}>
    WHALE_ENABLE_VR_STEREO=$<BOOL:${WHALE_ENABLE_VR_STEREO}>
)

if(MSVC)
    target_compile_options(whale_core PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(UNIX AND NOT APPLE)
    target_link_libraries(whale_core PUBLIC pthread)
endif()
