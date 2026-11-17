# Editor core: reflection, selection, undo, and asset scanning. Header-only math and
# scene dependencies only, so unit tests do not need a graphics device.
add_library(whale_editor_core STATIC
    src/AnimGraphDocument.cpp
    # AnimGraphDocument split (module-layout split lane): the helper namespace
    # lives in src/AnimGraphDocumentSupport.h.
    src/AnimGraphDocumentStructure.cpp
    src/AnimGraphDocumentValidate.cpp
    src/AnimGraphDocumentJson.cpp
    src/AnimGraphCompile.cpp
    src/AnimGraphPreview.cpp

    src/AssetDatabase.cpp
    src/AssetGraph.cpp
    src/AssetMeta.cpp
    src/AssetRecovery.cpp
    src/AssetValidation.cpp
    src/BlueprintSession.cpp
    src/ConsoleLog.cpp
    src/ContentBrowser.cpp
    src/FileDialog.cpp
    # Prefab's concern-split units (module-layout split lane): the helper
    # namespaces live in src/PrefabSupport.h.
    src/PrefabAsset.cpp
    src/PrefabScene.cpp
    src/PrefabOverrides.cpp
    src/PrefabSerialization.cpp
    src/ImportPipeline.cpp
    src/ImportSettings.cpp
    src/ImportSettingsSession.cpp
    src/Landscape.cpp
    src/LiveCoding.cpp
    src/MaterialCompile.cpp
    src/MaterialEditor.cpp
    src/MaterialGraph.cpp
    src/MaterialInstance.cpp
    src/MosaicView.cpp
    src/MotionEditor.cpp
    src/MultiEdit.cpp
    src/PlaySession.cpp
    src/Prefab.cpp
    src/PropertyMatrix.cpp
    src/Reflection.cpp
    src/SceneDocument.cpp
    src/SceneEdit.cpp
    src/Selection.cpp
    src/Sequence.cpp
    src/SequenceIO.cpp
    src/Sequencer.cpp
    src/ThumbnailCache.cpp
    src/UndoStack.cpp
    src/ViewportInput.cpp
)

target_include_directories(whale_editor_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_editor_core PUBLIC
    whale_core
    whale_animation
    whale_blueprint
    whale_scene
    whale_mosaic
    whale_asset
)

# The inspector reads the frame's snapshot and the upload policy's verdict. The dependency direction is
# editor -> renderer (never the reverse), which is what keeps the renderer free of editor types. It is the
# only editor-core unit that needs the graphics stack, so it joins the target only when that stack exists:
# the `headless` preset builds this library too and never defines `whale_renderer` (engine/CMakeLists.txt
# adds that directory under WHALE_BUILD_GRAPHICS). SceneInspector.h forward-declares both renderer types,
# so the rest of the editor core still sees the header.
if(WHALE_BUILD_GRAPHICS)
    target_sources(whale_editor_core PRIVATE src/SceneInspector.cpp)
    target_link_libraries(whale_editor_core PUBLIC whale_renderer)
endif()

# E8: the editor-side swap binds the gameplay ALC runtime. The headless editor
# core still builds without scripting; the compile/watcher half (LiveCoding.cpp)
# has no scripting dependency and is tested either way.
if(WHALE_BUILD_SCRIPTING)
    target_sources(whale_editor_core PRIVATE src/EditorLiveCoding.cpp)
    target_link_libraries(whale_editor_core PUBLIC whale_scripting_gameplay)
    target_compile_definitions(whale_editor_core PUBLIC WHALE_EDITOR_LIVE_CODING=1)
endif()

if(WIN32)
    # IFileOpenDialog (COM), SHCreateItemFromParsingName (shell), and the IID symbols.
    target_link_libraries(whale_editor_core PRIVATE ole32 shell32 uuid)
endif()

if(MSVC)
    target_compile_options(whale_editor_core PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_editor_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# Editor shell: ImGui layer, panels, scene GPU cache, offscreen viewport. This
# half needs the graphics stack; editor core above stays available headless.
if(WHALE_BUILD_GRAPHICS)
    add_library(whale_editor_app STATIC
        src/AnimGraphPanel.cpp
        # AnimGraphPanel split (module-layout split lane): the class lives
        # in src/AnimGraphPanelImpl.h.
        src/AnimGraphPanelCore.cpp
        src/AnimGraphPanelDocument.cpp
        src/AnimGraphPanelCanvas.cpp
        src/AnimGraphPanelDetails.cpp
        src/BlueprintPanel.cpp
        src/AssetBrowserPanel.cpp
        src/EditorApp.cpp
        # EditorApp's concern-split units (module-layout split lane): the
        # implementation struct lives in src/EditorAppImpl.h.
        src/EditorAppUi.cpp
        src/EditorAppRun.cpp
        src/EditorAppDialogs.cpp
        src/EditorLayout.cpp
        src/EditorScene.cpp
        src/ConsolePanel.cpp
        src/Gizmo.cpp
        src/HierarchyPanel.cpp
        src/InspectorPanel.cpp
        src/LandscapePanel.cpp
        src/MaterialPanel.cpp
        src/MosaicPanel.cpp
        src/MotionPanel.cpp
        src/Panels.cpp
        src/SproutPanel.cpp
        src/StatsPanel.cpp
        src/ViewportPanel.cpp
        src/Picking.cpp
        src/SequencerPanel.cpp
        src/PropertyMatrixPanel.cpp
        src/ViewportRenderer.cpp
    )

    target_include_directories(whale_editor_app PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )

    target_link_libraries(whale_editor_app PUBLIC
        whale_editor_core
        whale_automation
        whale_ui
        whale_renderer
        whale_renderer_device
        whale_asset
        whale_sprout
        whale_golden_support
    )

    if(MSVC)
        target_compile_options(whale_editor_app PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    else()
        target_compile_options(whale_editor_app PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endif()
