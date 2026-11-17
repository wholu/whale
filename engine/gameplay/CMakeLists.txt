add_library(whale_gameplay STATIC
    src/GameSession.cpp
    src/GameCamera.cpp
)
target_include_directories(whale_gameplay PUBLIC include)
target_link_libraries(whale_gameplay PUBLIC whale_core)
