add_library(whale_asset STATIC
    src/Asset.cpp
    src/MeshAsset.cpp
    src/AssetId.cpp
    src/AssetRegistry.cpp
    src/AssetReloader.cpp
    src/ContentManager.cpp
    src/CookedMesh.cpp
    src/Cutscene.cpp
    src/Delta.cpp
    src/FileWatcher.cpp
    src/CookedTexture.cpp
    src/GlintCards.cpp
    src/Gltf.cpp
    src/Hash.cpp
    src/Image.cpp
    src/LayeredPak.cpp
    src/Lod.cpp
    src/Manifest.cpp
    src/MeshMerge.cpp
    src/Pak.cpp
    src/Patch.cpp
    src/PatchManifest.cpp
    src/PatchStore.cpp
    src/Strata.cpp
    src/CookedProductHeader.cpp
    src/StrataFormat.cpp
    src/TextureAtlas.cpp
    src/VirtualTexture.cpp
    src/Wav.cpp
    src/VirtualTextureCook.cpp
    src/VtexResidency.cpp
    src/cgltf_impl.cpp
)

target_include_directories(whale_asset PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_asset PUBLIC
    whale_core
    whale_animation
    whale_visage
    cgltf
    whale_stb
)

target_link_libraries(whale_asset PRIVATE
    whale_zstd
)

if(MSVC)
    target_compile_options(whale_asset PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_asset PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
