# `whale_scriptvm` CLI: compile, run, disassemble and verify Elan programs. The
# target is named whale_scriptvm_cli so it can coexist with the whale_scriptvm
# library; the produced executable is bin/whale_scriptvm.
add_executable(whale_scriptvm_cli src/Main.cpp)
set_target_properties(whale_scriptvm_cli PROPERTIES OUTPUT_NAME whale_scriptvm)

target_link_libraries(whale_scriptvm_cli PRIVATE whale_scriptvm)
target_compile_features(whale_scriptvm_cli PRIVATE cxx_std_${WHALE_CXX_STANDARD})

if(MSVC)
    target_compile_options(whale_scriptvm_cli PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_scriptvm_cli PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
