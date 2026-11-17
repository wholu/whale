# Graphics-independent editor automation: JSON-RPC command layer and loopback
# transport. The host owns a SceneDocument and pumps requests on its main
# thread; nothing here includes RHI, renderer, or UI headers.
add_library(whale_automation STATIC
    src/AutomationClient.cpp
    src/AutomationServer.cpp
    src/AutomationSession.cpp
    # The session's concern-split units (module-layout split lane): the helper
    # namespace lives in src/AutomationSessionSupport.h, and the 39 member
    # definitions moved into these five units.
    src/AutomationSessionIo.cpp
    src/AutomationSessionJson.cpp
    src/AutomationSessionEntities.cpp
    src/AutomationSessionPie.cpp
    src/AutomationSessionDispatch.cpp
    src/Json.cpp
    src/LightComponent.cpp
)

target_include_directories(whale_automation PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_automation PUBLIC
    whale_core
    whale_scene
    whale_asset
    whale_editor_core
    whale_diagnostics
)

if(WIN32)
    # Winsock for the loopback transport. PUBLIC because static libraries do not
    # carry their socket dependency into the host link line otherwise.
    target_link_libraries(whale_automation PUBLIC ws2_32)
endif()

if(MSVC)
    target_compile_options(whale_automation PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_automation PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
