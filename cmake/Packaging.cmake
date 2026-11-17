# Packaging entry point. The heavy lifting lives in scripts/package.py so the
# same layout logic is unit-tested on Windows and executed on Linux/macOS CI.
#
# Enable with -DWHALE_PACKAGING=ON. The target builds a Release artifact into
# <build>/package; it never signs or notarizes (macOS uses package-macos.sh).

option(WHALE_PACKAGING "Add whale_package targets for Linux/macOS release artifacts" OFF)

if(NOT WHALE_PACKAGING)
    return()
endif()

if(NOT TARGET whale_game)
    message(WARNING "WHALE_PACKAGING requires WHALE_BUILD_SAMPLES/GRAPHICS with the whale_game sample")
    return()
endif()

find_package(Python3 COMPONENTS Interpreter REQUIRED)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(WHALE_PACKAGE_PLATFORM linux)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
        set(WHALE_PACKAGE_ARCH arm64)
    else()
        set(WHALE_PACKAGE_ARCH x86_64)
    endif()
    set(WHALE_PACKAGE_SCRIPT "${CMAKE_SOURCE_DIR}/scripts/package-linux.sh")
elseif(APPLE)
    set(WHALE_PACKAGE_PLATFORM macos)
    set(WHALE_PACKAGE_ARCH universal)
    set(WHALE_PACKAGE_SCRIPT "${CMAKE_SOURCE_DIR}/scripts/package-macos.sh")
else()
    message(WARNING "WHALE_PACKAGING has no artifact recipe for ${CMAKE_SYSTEM_NAME}")
    return()
endif()

add_custom_target(whale_package
    COMMAND ${CMAKE_COMMAND} -E env
        "WHALE_VERSION=${PROJECT_VERSION}"
        "WHALE_ARCH=${WHALE_PACKAGE_ARCH}"
        "WHALE_EXECUTABLES=whale_game,whale_editor"
        bash "${WHALE_PACKAGE_SCRIPT}" "$<TARGET_FILE_DIR:whale_game>" "${CMAKE_BINARY_DIR}/package"
    DEPENDS whale_game whale_editor whale_shaders whale_assets
    COMMENT "Packaging ${WHALE_PACKAGE_PLATFORM}/${WHALE_PACKAGE_ARCH} artifact"
    USES_TERMINAL
    VERBATIM
)
