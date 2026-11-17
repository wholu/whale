add_library(whale_net STATIC
    src/net_packet.cpp
    src/loopback/LoopbackTransport.cpp
    src/connection/NetConnection.cpp
    src/connection/NetHandshake.cpp
    src/connection/NetClient.cpp
    src/connection/NetServer.cpp
    src/replication/NetReplication.cpp
    src/prediction/NetMovement.cpp
    src/prediction/NetPrediction.cpp
    src/prediction/ForcedResimScheduler.cpp
    src/prediction/NetTime.cpp
    src/replication/NetInterest.cpp
    src/replication/NetPriority.cpp
    src/replication/NetSendRate.cpp
    src/replication/NetDormancy.cpp
    src/NetLagCompensation.cpp
    src/NetMetrics.cpp
    src/NetSimMatrix.cpp
    src/NetSoak.cpp
)

target_include_directories(whale_net PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_net PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# Networking is graphics-independent. The dependency direction is one-way:
# scene and physics never include a net header.
target_link_libraries(whale_net PUBLIC whale_core whale_scene whale_physics)

if(WIN32)
    # GetProcessMemoryInfo for the soak RSS guard.
    target_link_libraries(whale_net PRIVATE psapi)
endif()

if(MSVC)
    target_compile_options(whale_net PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_net PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
