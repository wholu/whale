# miniaudio is the only third-party audio dependency. It supplies the device
# backends, format conversion, and WAV/FLAC/OGG decoding. The mixer, voice
# policy, buses, spatialization, and tests remain engine code.
#
# 0.11.26 is the pinned release (tag commit 877ea4a7c2601c7b0f2a44e83dfac42e6470fea6).
# Never track master: a decoder or backend change must be reviewed deliberately.
include(FetchContent)

FetchContent_Declare(
    miniaudio
    GIT_REPOSITORY https://github.com/mackron/miniaudio.git
    GIT_TAG 0.11.26
    GIT_SHALLOW TRUE
)

FetchContent_GetProperties(miniaudio)
if(NOT miniaudio_POPULATED)
    FetchContent_Populate(miniaudio)
endif()

# Compile the single translation unit as C++ so the Windows preset never needs
# a second (C) compiler, and keep the dependency out of the engine's -Werror.
add_library(whale_miniaudio STATIC "${miniaudio_SOURCE_DIR}/miniaudio.c")
set_source_files_properties("${miniaudio_SOURCE_DIR}/miniaudio.c" PROPERTIES LANGUAGE CXX)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set_property(SOURCE "${miniaudio_SOURCE_DIR}/miniaudio.c" APPEND PROPERTY COMPILE_OPTIONS -x c++)
endif()
target_include_directories(whale_miniaudio SYSTEM PUBLIC "${miniaudio_SOURCE_DIR}")
target_compile_features(whale_miniaudio PUBLIC cxx_std_17)

# The engine owns the mixer and only uses ma_device + ma_decoder.
target_compile_definitions(whale_miniaudio PRIVATE
    MA_NO_ENCODING
    MA_NO_MP3
    MA_NO_ENGINE
    MA_NO_RESOURCE_MANAGER
    MA_NO_NODE_GRAPH
    MA_NO_GENERATION
)

if(WIN32)
    target_compile_definitions(whale_miniaudio PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

if(UNIX)
    find_library(WHALE_DL_LIBRARY NAMES dl)
    find_library(WHALE_PTHREAD_LIBRARY NAMES pthread)
    find_library(WHALE_M_LIBRARY NAMES m)
    if(WHALE_DL_LIBRARY)
        target_link_libraries(whale_miniaudio PUBLIC ${WHALE_DL_LIBRARY})
    endif()
    if(WHALE_PTHREAD_LIBRARY)
        target_link_libraries(whale_miniaudio PUBLIC ${WHALE_PTHREAD_LIBRARY})
    endif()
    if(WHALE_M_LIBRARY)
        target_link_libraries(whale_miniaudio PUBLIC ${WHALE_M_LIBRARY})
    endif()
endif()

# miniaudio's CoreAudio backend is compiled on macOS and needs the Apple
# frameworks even though the engine uses only the device and decoder APIs.
if(APPLE)
    target_link_libraries(whale_miniaudio PUBLIC
        "-framework CoreFoundation"
        "-framework CoreAudio"
        "-framework AudioToolbox"
    )
endif()
