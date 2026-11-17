add_executable(whale_automation_host main.cpp)

target_link_libraries(whale_automation_host PRIVATE
    whale_automation
)

if(MSVC)
    target_compile_options(whale_automation_host PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_automation_host PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
