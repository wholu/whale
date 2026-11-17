add_subdirectory(core)

# Versioned native plugin ABI: manifest parsing, dynamic library load/unload,
# registrations, and ABI rejection. Depends only on core and builds headless.
add_subdirectory(plugin)

# Benchmark reporting and render counters are graphics-independent so the headless CI lane can
# unit-test thresholds, CSV, and JSON without a Vulkan device.
add_subdirectory(profiling)

# Crash capture, rotation-backed log configuration, and telemetry counters.
# Depends only on core and builds in the headless configuration.
add_subdirectory(diagnostics)

# Reflection metadata is graphics-independent and depends only on core. Scene
# and bindgen consume it; it never depends on scene, RHI, or scripting.
add_subdirectory(reflection)

# Blueprint-lite graph, bytecode VM, debugger and hot reload. Graphics-free so
# the headless CI lane exercises the same VM the editor uses.
add_subdirectory(blueprint)

# Elan: typed bytecode language with compile-time checks, a stack VM, `.whalebc`
# serialization, host calls, sandbox limits and poll-based hot reload. Graphics-
# free and deterministic; the runtime depends only on core.
add_subdirectory(scriptvm)

# Animation (skeleton, pose, clips, sampling, blending, state machines, IK) is
# graphics-independent and precedes asset/scene so both can depend on it.
add_subdirectory(animation)

# Visage (facial rig, morph targets, expression presets, procedural face
# layers) is CPU-first and consumes the animation skeleton/hash helpers. The
# importer and renderer both depend on it; it never depends on either.
add_subdirectory(visage)

# Asset import and cooked-format code are CPU-side only. The cooker and the
# cooked mesh/manifest readers must build with WHALE_BUILD_GRAPHICS=OFF.
add_subdirectory(asset)

# Material graph IR, codegen, permutation keys, parameter collections, instances,
# and the artifact cache are CPU-only. The renderer consumes this module and the
# editor/tests use it without a GPU.
add_subdirectory(material)

# Input mapping and device state are graphics-independent and sit next to core
# so tests and headless tools can use them without SDL or Vulkan.
add_subdirectory(input)

# Retained UI model (widget tree, layout, input routing, animation, data
# binding, versioned assets). Graphics-independent: the demo's ImGui painter is
# the only host adapter and lives in engine/ui.
add_subdirectory(facet)

# Physics (Jolt wrapper, character, queries) is graphics-independent.
# It must precede scene because scene owns the ECS synchronization layer.
add_subdirectory(physics)

# Navigation (Recast build, Detour queries, agent steering) is also
# graphics-independent. Scene owns the ECS bridge, so navigation precedes it.
add_subdirectory(navigation)

# AI (blackboard, behavior tree runtime, EQS-lite) is graphics- and
# ECS-independent. Scene owns BehaviorTreeComponent and the bridge system, so
# ai precedes scene and never depends on it.
add_subdirectory(ai)

# Keystone: registry of authored world slots with priority-preemptive claiming
# (find, reserve, occupy, release). Depends only on core, so the headless CI
# lane covers it and a future scene/game bridge can consume it without dragging
# in a GPU.
add_subdirectory(keystone)

# Trellis: hierarchical, data-driven state machine runtime (selection,
# enter/tick/exit lifecycle, transition ordering). Graphics- and
# ECS-independent; depends only on core and whale_core's math helpers.
add_subdirectory(trellis)

# Relay: deferred producer -> consumer state handoff (lanes, closed tick
# snapshots, move-only refcounted handles, consumer windows, reclaim, fuse).
# Depends only on core, so the headless CI lane covers it.
add_subdirectory(relay)

# ECS: archetype chunk storage with deferred command buffers, buffered observers
# and independently triggerable processing phases. The gameplay hierarchy stays
# in scene; this is the bulk storage and the mutation-ordering contract a future
# high-count system layer runs over. Depends only on core, so the headless CI
# lane covers it.
add_subdirectory(ecs)

# Safety: the Rust seam. Opt-in: WHALE_BUILD_RUST_SAFETY links a Rust staticlib
# behind a versioned C ABI; OFF leaves the engine Rust-free and the process path
# (the standalone auditor) is the only way in. See docs/rust-tools.md.
add_subdirectory(safety)

# Scene (ECS, hierarchy, serialization) is deliberately graphics-independent.
add_subdirectory(scene)

# Mosaic cell streaming, data layers, world manifests, one-file-per-actor
# storage, streaming sources, and the HLOD handoff. It depends on Scene and is
# graphics-independent so the 16 km traversal harness runs headless.
add_subdirectory(mosaic)
add_subdirectory(partition)

# Procedural content generation consumes the scene ECS for streamed instances
# and stays graphics-independent, so the CLI and headless tests cover it.
add_subdirectory(sprout)

# Networking consumes scene/physics types but never the reverse. It is
# graphics-independent so the loopback and NetSim paths run in headless CI.
if(WHALE_BUILD_NET)
    add_subdirectory(net)
endif()

# Particle simulation is CPU-first and graphics-independent: emitter assets,
# curves, spawn/burst scheduling, sorting, and budgeting all build in the
# headless CI lane. The renderer consumes the packets produced here.
add_subdirectory(particles)

# GPU particle pipeline model: deterministic emitter state machine, ping-pong
# slot math, bitonic sorting, indirect argument generation, and the CPU
# reference used as the fallback and as the GPU parity oracle. Graphics-free.
add_subdirectory(ember)

# Ragdolls map animation skeletons onto Jolt bodies/constraints. Graphics-free,
# and depends on both animation and physics.
add_subdirectory(ragdoll)

# Cloth is a graphics-independent CPU XPBD solver. It consumes skeleton
# palettes as matrices and exports deformed vertices; no renderer dependency.
add_subdirectory(cloth)

# Audio depends on scene components but not on the graphics stack. Scene never
# depends on audio; the ECS system lives in this target.
add_subdirectory(audio)

# Scripting embeds CoreCLR through hostfxr at runtime. It precedes the game so
# whale_game_core can link whale_scripting_gameplay when the feature is enabled; the
# core host still has no scene, RHI, or platform dependency.
if(WHALE_BUILD_SCRIPTING)
    add_subdirectory(scripting)
endif()

# Standalone playable slice. The core simulation is graphics-independent so the
# headless runner and unit tests use the same tick path; the windowed GameApp is
# added inside the target when WHALE_BUILD_GRAPHICS is on. When scripting is on,
# GameScripts binds the player and patrol entities to GameplayRuntime.
add_subdirectory(game)

# Editor core (reflection, selection, undo, asset scanning) depends only on core
# and scene, so it is built by the headless CI job too. The editor shell is
# gated inside engine/editor/CMakeLists.txt on WHALE_BUILD_GRAPHICS.
# Platform services (console seam, save stubs, network stubs) are
# graphics-independent and build in the headless lane. The SDL window target
# inside this directory is gated on WHALE_BUILD_GRAPHICS.
add_subdirectory(platform)

# rhi builds headless: whale_rhi is API-only and the Vulkan backend is gated inside
# rhi/CMakeLists.txt. renderer likewise has no Vulkan include anywhere, so both can
# exist without a device - which is what lets the always-on renderer tests
# (test_hzb_decision.cpp, test_asset_upload_always_visible.cpp, ...) link.
add_subdirectory(rhi)
add_subdirectory(renderer)

if(WHALE_BUILD_GRAPHICS)
    # CPU-only PNG encode and golden-image comparison used by the sample
    # regression tests. Decoding reuses whale_asset's stb_image implementation;
    # this helper has no GPU dependency of its own.
    add_subdirectory(golden)
    add_subdirectory(ui)
endif()

add_subdirectory(editor)

# Cinematic timeline evaluation and frame-export planning. Graphics-free: it
# builds on editor-core's Sequence runtime and leaves pixel encoding to callers.
add_subdirectory(cinematic)

# Editor automation endpoint. It links editor core plus scene/asset, never the
# graphics stack, so the same JSON-RPC command layer serves the headless host,
# tests, and a future live-editor attachment.
add_subdirectory(automation)

# Sample-game rules: gameplay state that is testable without a renderer.
add_subdirectory(gameplay)
