add_library(whale_symbols_core STATIC
    src/BuildId.cpp
    src/CrashReport.cpp
    src/PdbExtract.cpp
    src/RunCommand.cpp
    src/SymbolArchive.cpp
    src/SymbolTable.cpp
)

target_include_directories(whale_symbols_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_symbols_core PUBLIC whale_core)

target_compile_features(whale_symbols_core PUBLIC cxx_std_${WHALE_CXX_STANDARD})

if(WIN32)
    target_link_libraries(whale_symbols_core PUBLIC dbghelp)
endif()

if(MSVC)
    target_compile_options(whale_symbols_core PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_symbols_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_executable(whale_symbols src/Main.cpp)
target_link_libraries(whale_symbols PRIVATE whale_symbols_core)
target_compile_features(whale_symbols PRIVATE cxx_std_${WHALE_CXX_STANDARD})

if(MSVC)
    target_compile_options(whale_symbols PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_symbols PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
