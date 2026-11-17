add_library(whale_bindgen_core STATIC
    src/EmitCSharp.cpp
    src/EmitCpp.cpp
    src/Manifest.cpp
)

target_include_directories(whale_bindgen_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_bindgen_core PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# Bindgen is a build-time tool. It reads reflection metadata and is deliberately
# independent of graphics, scene, scripting, and the platform layer.
target_link_libraries(whale_bindgen_core PUBLIC whale_reflection)

if(MSVC)
    target_compile_options(whale_bindgen_core PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_bindgen_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_executable(whale_bindgen src/main.cpp)
target_link_libraries(whale_bindgen PRIVATE whale_bindgen_core)
target_compile_features(whale_bindgen PRIVATE cxx_std_${WHALE_CXX_STANDARD})

add_executable(whale_reflect_dump dump/ReflectDump.cpp)
target_link_libraries(whale_reflect_dump PRIVATE whale_bindgen_core)
target_include_directories(whale_reflect_dump PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/fixtures)
target_compile_features(whale_reflect_dump PRIVATE cxx_std_${WHALE_CXX_STANDARD})

if(MSVC)
    target_compile_options(whale_bindgen PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    target_compile_options(whale_reflect_dump PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_bindgen PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(whale_reflect_dump PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
