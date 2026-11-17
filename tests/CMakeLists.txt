set(WHALE_TEST_SOURCES
    main.cpp
    test_containers.cpp
    test_core.cpp
    test_math.cpp
    test_memory.cpp
    test_scene.cpp
    unit/scene/test_hlod.cpp
    test_shadow.cpp
    unit/core/test_deterministic_rng.cpp
    unit/core/test_math_clamp.cpp
    unit/core/test_chunk_stream_guard.cpp
    unit/net/test_traceparent.cpp
    unit/net/test_net_profile_state.cpp
    unit/net/test_predict_access_policy.cpp
    unit/net/test_net_interest_cull_countdown.cpp
    unit/net/test_interest_grid_dirty.cpp
    unit/renderer/test_first_plan_tracker.cpp
    unit/net/test_override_write_chain.cpp
    unit/core/test_features.cpp
    unit/core/test_format_magic.cpp
    unit/core/test_mat4_inverse_reported.cpp
    unit/core/test_subsystem.cpp
    unit/core/test_upload_scheduler.cpp
    unit/renderer/test_local_fog_calibration.cpp
    unit/renderer/test_volumetric_fog_filter.cpp
    unit/animation/test_animation.cpp
    unit/animation/test_montage_dead_blend.cpp
    unit/animation/test_ik_retarget_body_points.cpp
    unit/animation/test_motion_database_resolver.cpp
    unit/animation/test_ik_retarget_ref_delta_order.cpp
    unit/animation/test_animation_blend_sync.cpp
    unit/animation/test_animation_graph.cpp
    unit/animation/test_animation_scene.cpp
    unit/animation/test_control_rig.cpp
    unit/animation/test_fullbody_ik.cpp
    unit/animation/test_foot_ground.cpp
    unit/animation/test_ik_retarget.cpp
    unit/visage/test_morph_face.cpp
    unit/physics/test_destruction.cpp
    unit/physics/test_destruction_depth.cpp
    unit/physics/test_destruction_field.cpp
    unit/physics/test_destruction_evidence.cpp
    unit/physics/test_destruction_lifecycle.cpp
    unit/physics/test_destruction_contact.cpp
    unit/animation/test_motion_matching.cpp
    unit/animation/test_motion_build.cpp
    unit/animation/test_motion_editor.cpp
    unit/physics/test_physics_character.cpp
    unit/physics/test_physics_joints.cpp
    unit/physics/test_physics_queries.cpp
    unit/physics/test_physics_sync.cpp
    unit/physics/test_physics_world.cpp
    unit/physics/test_physics_stale_handle.cpp
    unit/core/test_aabb_rounded_bounds.cpp
    unit/core/test_log_fullwidth_position.cpp
    unit/asset/test_vtex_uv_nonfinite.cpp
    unit/game/test_morph_material_fallback.cpp
    unit/renderer/test_local_fog_sh_lighting.cpp
    unit/ai/test_blackboard_edit_propagation.cpp
    unit/renderer/test_local_fog_capacity.cpp
    unit/ember/test_mesh_sdf_error_bounds.cpp
    unit/automation/test_scoped_undo.cpp
    unit/asset/test_pak_metadata_only.cpp
    unit/ember/test_mesh_sdf_narrow_band.cpp
    unit/net/test_unconfirmed_replay.cpp
    unit/net/test_forced_resim.cpp
    unit/audio/test_audio_hrir_lifetime.cpp
    unit/animation/test_ik_pole_vector_fix.cpp
    unit/audio/test_audio_loudness_monitor.cpp
    unit/renderer/test_asset_upload_always_visible.cpp
    unit/sprout/test_sprout_camera_cut.cpp
    unit/sprout/test_sprout_dynamic_density.cpp
    unit/sprout/test_sprout_rotation_guard.cpp
    unit/sprout/test_sprout_cache_key_hash.cpp
    unit/renderer/test_shadow_debug_dump.cpp
    unit/navigation/test_navmesh_link_span.cpp
    unit/diagnostics/test_process_memory.cpp
    unit/game/test_save_text_encoding.cpp
    unit/particles/test_particle_playback_type.cpp
    unit/editor/test_custom_thumbnail.cpp
    unit/visage/test_morph_buffer_state.cpp
    unit/renderer/test_cloud_shadow_temporal_validity.cpp
    unit/editor/test_prefab_delete_guard.cpp
    unit/scene/test_bulk_numeric_arrays.cpp
    unit/animation/test_montage_inertialization_deficit.cpp
    unit/navigation/test_pathfinding_observer.cpp
    unit/editor/test_entity_duplication.cpp
    unit/scriptvm/test_bytecode_validation_cache.cpp
    unit/editor/test_final_material_instance.cpp
    unit/editor/test_sequence_key_retime.cpp
    unit/renderer/test_hzb_decision.cpp
    unit/asset/test_pak_string_table_validation.cpp
    unit/editor/test_name_validation.cpp
    unit/net/test_timeout_landing.cpp
    unit/automation/test_automation_listener_state.cpp
    unit/audio/test_audio_completion.cpp
    unit/renderer/test_decal_scene_batching.cpp
    unit/physics/test_physics_vehicle.cpp
    unit/physics/test_ragdoll.cpp
    unit/cloth/test_cloth.cpp
    unit/cloth/test_cloth_robustness.cpp
    unit/scene/test_vehicle_sync.cpp
    unit/scene/test_pvs_solver.cpp
    unit/audio/test_audio_mixer.cpp
    unit/audio/test_audio_commands.cpp
    unit/audio/test_audio_assets.cpp
    unit/audio/test_audio_buffer_lifetime.cpp
    unit/audio/test_pending_release_slot_pool.cpp
    unit/audio/test_audio_slot_pages.cpp
    unit/audio/test_audio_stream.cpp
    unit/audio/test_audio_device_loss.cpp
    unit/audio/test_audio_dsp.cpp
    unit/audio/test_audio_cadence.cpp
    unit/audio/test_audio_advanced.cpp
    unit/audio/test_audio_convolution_reverb.cpp
    unit/audio/test_audio_convolution_blend.cpp
    unit/audio/test_audio_convolution_stereo.cpp
    unit/audio/test_audio_hrtf_ir.cpp
    unit/audio/test_audio_graph.cpp
    unit/audio/test_audio_spatial.cpp
    unit/input/test_input_deadzone.cpp
    unit/input/test_input_mapping.cpp
    unit/input/test_input_serialization.cpp
    # Crash capture, log rotation, and telemetry are graphics-independent.
    unit/diagnostics/test_diagnostics.cpp
    unit/core/test_app_paths.cpp
    unit/core/test_atomic_file.cpp
    unit/reflection/test_reflection.cpp
    unit/profiling/test_profiling.cpp
    unit/asset/test_asset.cpp
    unit/asset/test_asset_table.cpp
    unit/asset/test_mesh_asset.cpp
    unit/asset/test_asset_reload.cpp
    unit/asset/test_cooked_asset.cpp
    unit/asset/test_cutscene.cpp
    unit/game/test_local_services.cpp
    unit/game/test_localization.cpp
    unit/asset/test_glint_cards.cpp
    unit/asset/test_asset_security.cpp
    unit/asset/test_format_round_trip.cpp
    unit/asset/test_lod_select.cpp
    unit/asset/test_mesh_merge.cpp
    unit/asset/test_texture_atlas.cpp
    unit/asset/test_runtime_assets.cpp
    unit/asset/test_strata.cpp
    unit/asset/test_virtual_texture.cpp
    unit/navigation/test_navigation.cpp
    unit/navigation/test_navigation_robustness.cpp
    unit/navigation/test_crowd.cpp
    unit/particles/test_particle_asset.cpp
    unit/particles/test_particle_budget.cpp
    unit/particles/test_particle_curves.cpp
    unit/particles/test_particle_render.cpp
    unit/particles/test_particle_scene.cpp
    unit/particles/test_particle_system.cpp
    # GPU particle model: emitter state machine, slot math, sort network, args.
    unit/ember/test_ember.cpp
    # Deterministic mesh-to-SDF voxelizer and CPU sdf-mesh collision.
    unit/ember/test_mesh_sdf.cpp
    unit/ai/test_blackboard.cpp
    unit/ai/test_behavior_tree.cpp
    unit/ai/test_behavior_tree_fuzz.cpp
    # Runtime branches the authored-tree tests leave untouched: parallel policies,
    # decorator gating, service ticking, MoveTo with and without a navmesh.
    unit/ai/test_behavior_tree_runtime_invariants.cpp
    unit/ai/test_eqs.cpp
    # Keystone: registration, the claim state machine, tag policies, the
    # spatial grid, determinism, and the guards. Graphics-independent.
    unit/keystone/test_keystone.cpp
    # Trellis: selection, enter/tick/exit lifecycle, transition order,
    # instance data, and the guards. Graphics-independent.
    unit/trellis/test_trellis.cpp
    # Relay: deferred state handoff — produce/close/consume, lazy stream
    # creation, handles, consumer windows, reclaim, and fuse.
    unit/relay/test_relay.cpp
    # ECS: archetype storage, command buffers, observers, phases.
    unit/ecs/test_ecs.cpp
    unit/safety/test_safety.cpp
    unit/ecs/test_ecs_query.cpp
    unit/ecs/test_ecs_query_invalidation.cpp
    unit/ecs/test_ecs_scheduler.cpp
    unit/ecs/test_ecs_move.cpp
    unit/ecs/test_ecs_concurrent.cpp
    unit/partition/test_partition.cpp
    unit/ecs/test_ecs_reclaim.cpp
    unit/ai/test_ai_scene.cpp
    unit/asset/test_pak.cpp
    unit/asset/test_patch.cpp
    unit/game/test_game.cpp
    unit/game/test_ability.cpp
    unit/game/test_vehicle.cpp
    unit/game/test_save_migration.cpp
    unit/game/test_replay_tape.cpp
    unit/game/test_simulator_snapshot.cpp
    unit/game/test_simulator_snapshot_codec.cpp
    unit/game/test_cutscene_tick_floor.cpp
    unit/renderer/test_shader_library_fallback.cpp
    unit/renderer/test_cloud_shadow_uv_clamp.cpp
    unit/renderer/test_exposure_previous_frame.cpp
    unit/sprout/test_grass_exclusion_fade.cpp
    unit/audio/test_audio_hrir_bake.cpp
    unit/audio/test_audio_hrir_dataset_manifest.cpp
    # Material graph compiler: IR, codegen, permutation keys, collections, instances, cache.
    unit/material/test_material_graph.cpp
    unit/material/test_material_compiler.cpp
    unit/material/test_material_parity.cpp
    unit/material/test_material_instances.cpp
    unit/material/test_material_closure.cpp
    # Editor core is graphics-independent: reflection and undo run in the
    # headless CI configuration.
    unit/editor/test_editor_reflection.cpp
    unit/editor/test_editor_undo.cpp
    unit/editor/test_editor_document.cpp
    unit/editor/test_editor_structural_undo.cpp
    unit/editor/test_editor_viewport_input.cpp
unit/editor/test_viewport_pipeline_layout.cpp
    unit/editor/test_editor_console.cpp
    unit/editor/test_editor_multi_edit.cpp
    unit/editor/test_prefab.cpp
    unit/editor/test_material_graph.cpp
    unit/editor/test_asset_import.cpp
    unit/editor/test_asset_depth.cpp
    unit/scene/test_systems.cpp
    unit/editor/test_landscape.cpp
    unit/editor/test_scene_serialization.cpp
    # Editor automation endpoint: protocol/auth, scene tools, revision
    # conflicts, dry runs, path containment, atomic save, and socket behavior.
    unit/automation/test_automation_protocol.cpp
    unit/automation/test_automation_session.cpp
    unit/automation/test_automation_socket.cpp
    unit/automation/test_automation_pie.cpp
    unit/mosaic/test_mosaic.cpp
    unit/mosaic/test_mosaic_streaming.cpp
    unit/mosaic/test_mosaic_view.cpp
    unit/sprout/test_sprout.cpp
    # Console seam, save stubs, and network stubs are graphics-independent.
    # test_window_modes.cpp is NOT: it includes whale/platform/Window.h from the
    # whale_platform target, which only exists behind WHALE_BUILD_GRAPHICS.
    unit/platform/test_console.cpp
    unit/platform/test_achievements.cpp
    unit/platform/test_save_atomic_replace.cpp
    unit/relay/test_relay_slot_reuse.cpp
    unit/editor/test_asset_meta_transactional.cpp
    unit/audio/test_graph_program_retirement.cpp
    unit/platform/test_analytics_context.cpp
    unit/input/test_action_map_rebind.cpp
    unit/cinematic/test_video_export.cpp
    unit/platform/test_localization_scan.cpp
    unit/editor/test_mosaic_group_rebuild.cpp
    unit/editor/test_screenshot_capture_decision.cpp
    unit/platform/test_automation_port_scan.cpp
    unit/editor/test_facet_wrapped_whitespace.cpp
    unit/editor/test_save_opaque_retention.cpp
    unit/audio/test_audio_buffer_absence.cpp
    unit/editor/test_render_scale_smoothing.cpp
    unit/editor/test_save_writer_arbitration.cpp
    unit/editor/test_asset_reference_remap.cpp
    unit/editor/test_property_matrix_reentry.cpp
    unit/editor/test_material_parameter_collision.cpp
    unit/editor/test_prefab_reselect.cpp
    unit/editor/test_anim_graph.cpp
    unit/editor/test_sequencer.cpp
    # Blueprint-lite graph, bytecode VM, debugger and hot reload run headless.
    unit/blueprint/test_blueprint.cpp
    # Elan typed bytecode: lexer/parser/type checker/compiler, VM, serializer,
    # host calls, sandbox limits and hot reload.
    unit/scriptvm/test_scriptvm.cpp
    unit/scriptvm/test_scriptvm_fuzz.cpp
    unit/plugin/test_plugin.cpp
    ../tools/bindgen/tests/test_bindgen.cpp
    ../tools/bindgen/tests/expected/Bindings.g.cpp
)

add_subdirectory(plugins)

if(WHALE_BUILD_TOOLS)
    list(APPEND WHALE_TEST_SOURCES
        unit/cooker/test_cooker.cpp
        unit/cooker/test_lod_cooker.cpp
        unit/cooker/test_texture_cooker.cpp
        # Symbol archive, crash resolution, and privacy scrubbing are offline
        # tools and run in the headless configuration.
        unit/symbols/test_symbols.cpp
    )
endif()

# Networking is graphics-independent and runs in the headless CI lane.
if(WHALE_BUILD_NET)
    list(APPEND WHALE_TEST_SOURCES
        unit/net/test_net_bitstream.cpp
        unit/net/test_net_reliable.cpp
        unit/net/test_net_handshake.cpp
        unit/net/test_net_replication.cpp
        unit/net/test_net_loopback.cpp
        unit/net/test_net_prediction.cpp
        unit/net/test_net_convergence.cpp
        unit/net/test_net_interest.cpp
        unit/net/test_net_interest_visibility.cpp
        unit/net/test_net_send_rate.cpp
        unit/net/test_net_priority.cpp
        unit/net/test_net_dormancy.cpp
        unit/net/test_net_bandwidth.cpp
        integration/net/test_net_interest_8p.cpp
        unit/net/test_lag_compensation.cpp
        unit/net/test_net_sim_matrix.cpp
        unit/net/test_net_soak.cpp
    )
endif()

# Importer tests need the graphics-side asset target, so they only build when
# the graphics stack is enabled. The core animation tests always build.
if(WHALE_BUILD_GRAPHICS)
    list(APPEND WHALE_TEST_SOURCES
        unit/animation/test_animation_import.cpp
        unit/visage/test_morph_import.cpp
        unit/asset/test_asset_upload.cpp
    )
    # GPU fixture tests (gpu_test_context.h -> SDL3/SDL.h), so they belong behind
    # the graphics gate with the other device tests rather than in the headless list.
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_hlod_gpu_merge.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_ember_readback.cpp)
    # The window-mode test needs the whale_platform target, i.e. the SDL window.
    list(APPEND WHALE_TEST_SOURCES unit/platform/test_window_modes.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_sw_per_item_skin.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_local_fog_gpu_capacity.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_sw_transparent.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_ember_sdf_narrow_gpu.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_sw_oit_gpu.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/rhi/test_rhi_implicit_write_validation.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/game/test_mosaic_draw.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/editor/test_cooked_unmount_notify.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/golden/test_golden_image.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/golden/test_visual_metrics.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/editor/test_gizmo.cpp)
    # The inspector model reads renderer::SceneData and the upload policy, and
    # whale_editor_core only compiles SceneInspector.cpp with the graphics
    # stack, so its test belongs here rather than in the headless list.
    list(APPEND WHALE_TEST_SOURCES unit/editor/test_scene_inspector.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/editor/test_picking.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/editor/test_play_session.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_toon_material.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_style_profile.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_outline_edge.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_quality_preset.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_pbr_options.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/visage/test_face_shading.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/visage/test_face_depth.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_deferred.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_courtyard_look.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_vtex_deferred.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_glint.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_glint_volume.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_glint_field.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_glint_gpu.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_glint_hzb.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_glint_world.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_glint_surfaces.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_glint_bounce2.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_glint_local_lights.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_glint_local_shadows.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_instance_slots.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_dynamic_occluders.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_page_requests.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_glint_near_field.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_gbuffer_emissive.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_lux_emissive.cpp)
list(APPEND WHALE_TEST_SOURCES unit/renderer/test_ambient_volumes.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_noise_library.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_water_waves.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_noise_water_gpu.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_mobile_forward.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_stereo.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/rhi/test_mobile_vulkan.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_cluster.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_cluster_gpu.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_shadow_tile_packer.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_shadow_tile_atlas.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_asset_upload_tracker.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_scene_data.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_shadow_pipeline_instanced.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_hiz_occlusion.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_cascade_cache.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_scene_culler_gpu.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_geometry_arena.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_scene_cull_indirect_draw.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_render_phases.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_lod_selection.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/gameplay/test_game_session.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_scene_cull_plan.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_lux.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_lux_clusters_gpu.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_lux_shadows.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_lux_vuid.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_gpu.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_pages.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_pages_gpu.cpp)
    # The 1,918-line unit split into these concern units (module-layout split
    # lane): every case verbatim, order preserved, the helpers in
    # test_strata_pages_gpu_shared.h.
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_pages_gpu_table.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_pages_geometry.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_pages_gpu_deferred.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_pages_gpu_parity.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_hzb.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_hzb_gpu_build.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_hzb_gpu_repair.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_hzb_resize.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_sw.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_sw_gpu.cpp)
    # The 43 cases of the old monolith moved into these concern-split units
    # (module-layout split lane; each case verbatim, order preserved).
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_sw_gpu_visibility.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_sw_gpu_gbuffer.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_sw_gpu_skinning.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_sw_gpu_pages.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_sw_gpu_parity_a.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_sw_gpu_parity_b.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_sw_gpu_parity_c.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_sw_gpu_capture.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_strata_deferred.cpp
    unit/renderer/test_camera_unprojection.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_material_permutation_bridge.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_landscape.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_landscape_foliage.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_terrain_paging.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_terrain_async.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_screen_space.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_screen_space_courtyard.cpp)
    # The 3,896-line unit split into these concern units (module-layout split lane; verbatim).
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_screen_space_ssr_multiframe.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_screen_space_ssr_resolve.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_screen_space_ssr_temporal.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_screen_space_courtyard_trace.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_screen_space_courtyard_temporal.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_screen_space_gpu.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_decal.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_layered.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_material_lobes.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_post_stack.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_color_pipeline.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_gpu_skin.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_atmosphere.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_volumetric_cloud.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_cloud_noise.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_cloud_shadow.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_cloud_shadow_filter.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_cloud_sky_ao.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_atmosphere_multiscatter.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_sky_light_component.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_cloud_per_sample_transmittance.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_cloud_second_light.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_cloud_local_lights.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_cloud_distant_sky_light.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_cloud_ground_contribution.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_energy_conservation.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_raytracing.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_rt_gpu.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_planar_reflection.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_lightmap.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_ies_profile.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_light_function.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_local_fog_volume.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_umbra.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_pcss.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_ember_lighting.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_ember_sdf_mesh_gpu.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_rivet.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_rivet_resolve.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_rivet_cop.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_rivet_quality.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_rivet_gpu.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_taa.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/rhi/test_rhi_compute.cpp)
list(APPEND WHALE_TEST_SOURCES unit/rhi/test_rhi_bindless.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/rhi/test_rhi_backend.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/rhi/test_rhi_null.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/rhi/test_rhi_software.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/rhi/test_rhi_raytracing_pipeline.cpp)
list(APPEND WHALE_TEST_SOURCES unit/renderer/test_material_bindless.cpp)
list(APPEND WHALE_TEST_SOURCES unit/renderer/test_bindless_variants.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/rhi/test_rhi_indirect.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/rhi/test_rhi_timestamps.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/rhi/test_rhi_async_compute.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/rhi/test_rhi_frames_in_flight.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/rhi/test_rhi_readback.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/rhi/test_rhi_api_version.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_async_compute.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_frames_in_flight.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_gpu_cloth.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/renderer/test_gpu_sprout.cpp)
    # Headless draw-frame smoke test: spawns whale_game on the 4 km Mosaic smoke
    # world and asserts the instanced streamed-cell path produced a frame.
    list(APPEND WHALE_TEST_SOURCES unit/game/test_mosaic_draw_frame.cpp)
endif()

if(WHALE_BUILD_SCRIPTING)
    list(APPEND WHALE_TEST_SOURCES unit/scripting/test_script_host.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/scripting/test_gameplay.cpp)
    list(APPEND WHALE_TEST_SOURCES unit/scripting/test_gameplay_retirement.cpp)
    # E8 live coding exercises the real dotnet build through the editor service.
    list(APPEND WHALE_TEST_SOURCES unit/editor/test_live_coding.cpp)
endif()

# Facet (retained UI) is graphics-independent: layout, input routing, animation,
# observable bindings, the versioned .whaleui asset, and paint-list orientation.
list(APPEND WHALE_TEST_SOURCES
    unit/facet/test_facet_layout.cpp
    unit/facet/test_facet_input.cpp
    unit/facet/test_facet_animation.cpp
    unit/facet/test_facet_binding.cpp
    unit/facet/test_facet_serialization.cpp
    unit/facet/test_facet_orientation.cpp
)
# Out-of-line so the GPU test lock has exactly one process-wide instance. It includes
# `whale/rhi/Device.h` and links SDL, so it exists only on a lane with the graphics stack:
# every test that uses the fixture is already in the WHALE_BUILD_GRAPHICS list, and the
# `headless` preset has no RHI target to include against.
if(WHALE_BUILD_GRAPHICS)
    list(APPEND WHALE_TEST_SOURCES unit/rhi/gpu_test_context.cpp)
endif()

# ---------------------------------------------------------------------------
# Build-speed support.
#
# WHALE_TEST_SUBSET selects a handful of test translation units so an inner-loop
# lane can build and run one renderer/physics/editor test without compiling the
# whole suite. It is empty by default, which keeps CI and main identical. The
# test main and the out-of-line GPU lock are always included so a subset still
# links and reports results.
# ---------------------------------------------------------------------------
set(WHALE_TEST_SUBSET "" CACHE STRING
    "Semicolon-separated test sources (paths relative to tests/) to compile. Empty builds every test.")

if(WHALE_TEST_SUBSET)
    set(_whale_subset_always main.cpp)
    if(WHALE_BUILD_GRAPHICS)
        list(APPEND _whale_subset_always unit/rhi/gpu_test_context.cpp)
    endif()
    set(_whale_subset_selected)
    foreach(_whale_entry IN LISTS WHALE_TEST_SUBSET)
        string(STRIP "${_whale_entry}" _whale_entry)
        if(_whale_entry STREQUAL "")
            continue()
        endif()
        string(REPLACE "\\" "/" _whale_entry "${_whale_entry}")
        if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_whale_entry}")
            message(FATAL_ERROR
                "WHALE_TEST_SUBSET entry '${_whale_entry}' does not exist under ${CMAKE_CURRENT_SOURCE_DIR}")
        endif()
        if(NOT _whale_entry IN_LIST WHALE_TEST_SOURCES)
            message(FATAL_ERROR
                "WHALE_TEST_SUBSET entry '${_whale_entry}' is not in the enabled test list. "
                "Check WHALE_BUILD_GRAPHICS/WHALE_BUILD_TOOLS/WHALE_BUILD_SCRIPTING/WHALE_BUILD_NET "
                "or the spelling of the path.")
        endif()
        list(APPEND _whale_subset_selected "${_whale_entry}")
    endforeach()
    foreach(_whale_entry IN LISTS _whale_subset_always)
        if(_whale_entry IN_LIST WHALE_TEST_SOURCES)
            list(APPEND _whale_subset_selected "${_whale_entry}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _whale_subset_selected)
    set(WHALE_TEST_SOURCES "${_whale_subset_selected}")
    list(LENGTH WHALE_TEST_SOURCES _whale_subset_count)
    message(STATUS "whale_tests: subset build, ${_whale_subset_count} translation unit(s): ${WHALE_TEST_SOURCES}")
else()
    list(LENGTH WHALE_TEST_SOURCES _whale_suite_count)
    message(STATUS "whale_tests: full suite, ${_whale_suite_count} translation unit(s)")
endif()

# WHALE_SHARED_PATHS injects paths relative to the CTest working directory (the
# tests binary directory) instead of absolute source/build paths, so the ccache
# key no longer contains the worktree location. Default OFF keeps absolute
# paths and therefore keeps tests runnable from any directory.
if(WHALE_SHARED_PATHS)
    file(RELATIVE_PATH WHALE_TEST_REL_BUILD "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_BINARY_DIR}")
    file(RELATIVE_PATH WHALE_TEST_REL_SOURCE "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_SOURCE_DIR}")
    set(WHALE_TEST_BUILD_ROOT "${WHALE_TEST_REL_BUILD}")
    set(WHALE_TEST_SOURCE_ROOT "${WHALE_TEST_REL_SOURCE}")
    message(STATUS "whale_tests: WHALE_SHARED_PATHS=ON, paths relative to ${CMAKE_CURRENT_BINARY_DIR}")
else()
    set(WHALE_TEST_BUILD_ROOT "${CMAKE_BINARY_DIR}")
    set(WHALE_TEST_SOURCE_ROOT "${CMAKE_SOURCE_DIR}")
endif()

# The bindgen goldens pin the native sizes the generator read from the reflection dump, and
# sizes of standard types are not portable: MSVC's std::string is 40 bytes in a debug build
# (_ITERATOR_DEBUG_LEVEL=2 adds the container proxy) and 32 in release, and libc++ differs again.
# `expected/Bindings.g.cpp` is a translation unit of whale_tests, so a golden generated under a
# different ABI used to stop the whole test binary from compiling. Probe the committed golden
# instead: when it does not compile here, drop the bindgen cases with a message that names the
# fix (regenerate on this host, see docs/bindgen.md) so the other 2600 cases still run.
include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_INCLUDES
    "${CMAKE_SOURCE_DIR}/tools/bindgen/tests/expected"
    "${CMAKE_SOURCE_DIR}/tools/bindgen/fixtures"
    "${CMAKE_SOURCE_DIR}/engine/core/include"
    "${CMAKE_SOURCE_DIR}/engine/reflection/include"
)
# The probe has to answer for the ABI whale_tests itself is compiled with, so it must not link:
# the fixture refers to the reflection library and to the debug CRT's `_calloc_dbg`. CMake already
# passes the configuration's flags (the `-D_DEBUG` that selects the 40-byte std::string layout)
# and the project's language standard to the probe, so only the include paths are added here.
set(_whale_saved_try_target_type "${CMAKE_TRY_COMPILE_TARGET_TYPE}")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
check_cxx_source_compiles("#include \"Bindings.g.cpp\"\nint main() { return 0; }"
    WHALE_BINDGEN_GOLDEN_ABI_MATCHES)
set(CMAKE_TRY_COMPILE_TARGET_TYPE "${_whale_saved_try_target_type}")
unset(_whale_saved_try_target_type)
unset(CMAKE_REQUIRED_INCLUDES)
if(NOT WHALE_BINDGEN_GOLDEN_ABI_MATCHES)
    list(REMOVE_ITEM WHALE_TEST_SOURCES
        ../tools/bindgen/tests/test_bindgen.cpp
        ../tools/bindgen/tests/expected/Bindings.g.cpp)
    message(STATUS
        "whale_tests: the committed bindgen goldens were generated for a different host ABI "
        "(sizeof(std::string) differs between debug and release STL builds). Skipping the bindgen "
        "golden cases; regenerate tools/bindgen/tests/expected with whale_reflect_dump + "
        "whale_bindgen in this configuration (see docs/bindgen.md) to restore them.")
endif()

add_executable(whale_tests ${WHALE_TEST_SOURCES})
if(WHALE_BUILD_GRAPHICS)
    target_sources(whale_tests PRIVATE ${CMAKE_SOURCE_DIR}/samples/pbr/PbrOptions.cpp)
    target_sources(whale_tests PRIVATE ${CMAKE_SOURCE_DIR}/samples/pbr/PbrSceneCull.cpp)
    # The multiple-scattering lane's option mapping is unit-tested, so its translation unit is
    # linked here next to PbrOptions.cpp.
    target_sources(whale_tests PRIVATE ${CMAKE_SOURCE_DIR}/samples/pbr/PbrMultiScatter.cpp)
    target_sources(whale_tests PRIVATE ${CMAKE_SOURCE_DIR}/samples/pbr/PbrSkyLight.cpp)
    target_include_directories(whale_tests PRIVATE ${CMAKE_SOURCE_DIR}/samples/pbr)
    # The shipping UI tree is tested through its own library: the widget tree builds
    # and routes input without a device, which is the point of keeping it in
    # whale_game_ui rather than inside whale_game_app.
endif()

target_include_directories(whale_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/unit/physics
    ${CMAKE_CURRENT_SOURCE_DIR}/unit/rhi
    ${CMAKE_SOURCE_DIR}/tools/bindgen/tests/expected
    ${CMAKE_SOURCE_DIR}/tools/bindgen/fixtures
    # Headless renderer contracts (FirstPlanTracker and friends) are tested in the
    # core preset too, where WHALE_BUILD_GRAPHICS is OFF and whale_renderer is not
    # linked - so its public include root is added here rather than inherited. The
    # renderer's public headers in turn include whale/rhi, and several always-on
    # editor/game tests include it directly, so that root is added as well.
    ${CMAKE_SOURCE_DIR}/engine/renderer/include
    ${CMAKE_SOURCE_DIR}/engine/rhi/include
    # Umbra's headers live at engine/renderer/umbra, so the renderer module root
    # (already listed above for cluster/ and strata/ internals) is what resolves
    # them; engine/renderer is the root, not engine/umbra.
    ${CMAKE_SOURCE_DIR}/engine/renderer
    # ViewportInput.h is an editor-core internal header; its contract is tested
    # headlessly so the include stays outside the graphics gate.
    ${CMAKE_SOURCE_DIR}/engine/editor/src
    # ScreenSpaceSupport.h is an internal renderer header whose pure helpers are
    # tested headlessly (cone footprint / SSR traversal settings).
    ${CMAKE_SOURCE_DIR}/engine/renderer/src
)

target_link_libraries(whale_tests PRIVATE
    whale_core
    whale_animation
    whale_visage
    whale_asset
    whale_blueprint
    whale_scriptvm
    whale_input
    whale_navigation
    whale_particles
    whale_ember
    whale_ai
    whale_keystone
    whale_trellis
    whale_relay
    whale_ecs
    whale_partition
    whale_safety
    whale_physics
    whale_ragdoll
    whale_cloth
    whale_scene
    whale_mosaic
    whale_sprout
    whale_net
    whale_audio
    whale_audio_graph
    whale_diagnostics
    whale_reflection
    whale_editor_core
    whale_cinematic
    whale_automation
    whale_bindgen_core
    whale_game_core
    whale_plugin
    whale_profiling
    # whale_platform (the SDL window target) only exists behind
    # WHALE_BUILD_GRAPHICS, so it cannot be linked unconditionally - the headless
    # preset has no libwhale_platform.a at all. The headless-safe seams are in
    # whale_platform_services, which is always built.
    whale_platform_services
    # whale_renderer and its device seam are built headless (rhi/CMakeLists.txt gates
    # only the Vulkan backend), so the always-on renderer tests can link in both
    # presets. whale_rhi is listed explicitly: the convenience target that carries the
    # Vulkan backend is an INTERFACE library, and INTERFACE libraries do not appear in
    # a link line, so the headless branch (which links only whale_rhi through it)
    # would otherwise leave whale_renderer's rhi symbols unresolved.
    whale_renderer
    whale_rhi
    whale_rhi_backend
    whale_material
    whale_facet
)

# The plugin ABI tests load the sample plugin and negative fixtures from real
# shared libraries. Paths are injected so the tests never guess the build tree.
set(WHALE_PLUGIN_FIXTURE_DIR "${CMAKE_BINARY_DIR}/plugins/fixtures")
add_dependencies(whale_tests whale_plugin_hello whale_plugin_fixtures)

if(WHALE_SHARED_PATHS)
    # TARGET_FILE expands to a worktree-specific path; TARGET_FILE_NAME plus the
    # known output directory is identical in every worktree.
    set(WHALE_TEST_PLUGIN_HELLO_BINARY
        "${WHALE_TEST_BUILD_ROOT}/bin/$<TARGET_FILE_NAME:whale_plugin_hello>")
else()
    set(WHALE_TEST_PLUGIN_HELLO_BINARY "$<TARGET_FILE:whale_plugin_hello>")
endif()

target_compile_definitions(whale_tests PRIVATE
    WHALE_PLUGIN_HELLO_MANIFEST="${WHALE_TEST_BUILD_ROOT}/plugins/hello/plugin.json"
    WHALE_PLUGIN_HELLO_BINARY="${WHALE_TEST_PLUGIN_HELLO_BINARY}"
    WHALE_PLUGIN_FIXTURE_BAD_ABI_MANIFEST="${WHALE_TEST_BUILD_ROOT}/plugins/fixtures/bad_abi/plugin.json"
    WHALE_PLUGIN_FIXTURE_BAD_HASH_MANIFEST="${WHALE_TEST_BUILD_ROOT}/plugins/fixtures/bad_hash/plugin.json"
    WHALE_PLUGIN_FIXTURE_MISSING_ENTRY_MANIFEST="${WHALE_TEST_BUILD_ROOT}/plugins/fixtures/missing_entry/plugin.json"
    WHALE_PLUGIN_FIXTURE_REGISTRATION_FAULT_MANIFEST="${WHALE_TEST_BUILD_ROOT}/plugins/fixtures/registration_fault/plugin.json"
    # Build default for the runtime wall-clock gate. `whale_tests --perf` and
    # WHALE_PERF_TESTS=1 override it without a reconfigure.
    WHALE_PERF_TESTS_DEFAULT=$<BOOL:${WHALE_PERF_TESTS}>
)

# Compile PluginApi.h as C11 with the C++ driver. The project intentionally
# never enables a second (C) language for miniaudio or any dependency.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT MSVC)
    add_custom_target(whale_plugin_c_header_check ALL
        COMMAND "${CMAKE_CXX_COMPILER}" -x c -std=c11 -fsyntax-only
                "-I${CMAKE_SOURCE_DIR}/engine/plugin/include"
                "${CMAKE_CURRENT_SOURCE_DIR}/unit/plugin/header_c_check.c"
        COMMENT "Checking PluginApi.h as C11"
        VERBATIM
    )
    add_dependencies(whale_tests whale_plugin_c_header_check)
endif()

# Deliberately faulting helper. The diagnostics tests spawn it and inspect the
# report/dump it leaves behind; it is not registered as a CTest on its own
# because a successful run exits with a non-zero crash status.
add_executable(whale_crash_helper unit/diagnostics/crash_helper.cpp)
target_link_libraries(whale_crash_helper PRIVATE
    whale_diagnostics
    whale_core
)

if(MSVC)
    target_compile_options(whale_crash_helper PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_crash_helper PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_dependencies(whale_tests whale_crash_helper)

if(WHALE_SHARED_PATHS)
    set(WHALE_TEST_CRASH_HELPER_PATH
        "${WHALE_TEST_BUILD_ROOT}/bin/$<TARGET_FILE_NAME:whale_crash_helper>")
else()
    set(WHALE_TEST_CRASH_HELPER_PATH "$<TARGET_FILE:whale_crash_helper>")
endif()

target_compile_definitions(whale_tests PRIVATE
    WHALE_CRASH_HELPER_PATH="${WHALE_TEST_CRASH_HELPER_PATH}"
)

if(WHALE_BUILD_NET)
    target_link_libraries(whale_tests PRIVATE whale_net)
endif()

target_compile_definitions(whale_tests PRIVATE
    WHALE_BINDGEN_EXPECTED_DIR="${WHALE_TEST_SOURCE_ROOT}/tools/bindgen/tests/expected"
)

target_compile_definitions(whale_tests PRIVATE
    WHALE_TEST_COOK_DATA_DIR="${WHALE_TEST_SOURCE_ROOT}/tests/data/m16"
    WHALE_TEST_DEMO_ASSET_DIR="${WHALE_TEST_SOURCE_ROOT}/assets/demo"
    WHALE_TEST_HRIR_ASSET_DIR="${WHALE_TEST_SOURCE_ROOT}/assets/hrir/model_v1"
    WHALE_TEST_ENGINE_GAME_SRC_DIR="${WHALE_TEST_SOURCE_ROOT}/engine/game/src"
)

if(WHALE_BUILD_TOOLS)
    target_link_libraries(whale_tests PRIVATE whale_cooker whale_bc7enc whale_symbols_core)
    target_include_directories(whale_tests PRIVATE ${bc7enc_rdo_SOURCE_DIR})

    # The PDB integration test shells out to llvm-pdbutil at upload time, then
    # resolves the report through the portable archive without external tools.
    find_program(WHALE_LLVM_PDBUTIL
        NAMES llvm-pdbutil
        HINTS "$ENV{LLVM_ROOT}/bin" "C:/Program Files/LLVM/bin"
    )
    target_compile_definitions(whale_tests PRIVATE
        WHALE_SYMBOLS_CLI_PATH="${WHALE_TEST_BUILD_ROOT}/bin/$<TARGET_FILE_NAME:whale_symbols>"
        WHALE_CRASH_HELPER_PDB="${WHALE_TEST_BUILD_ROOT}/bin/whale_crash_helper.pdb"
        WHALE_SOURCE_ROOT="${WHALE_TEST_SOURCE_ROOT}"
    )
    if(WHALE_LLVM_PDBUTIL)
        target_compile_definitions(whale_tests PRIVATE
            WHALE_LLVM_PDBUTIL="${WHALE_LLVM_PDBUTIL}"
        )
    endif()
    add_dependencies(whale_tests whale_symbols)
endif()

if(WHALE_BUILD_GRAPHICS)
    # Both backends are linked into the test binary: the null one so the seam's
    # second-backend cases can select it by name, and the Vulkan one (through
    # whale_renderer's chain) for the GPU cases. whale_renderer and whale_rhi are
    # already linked unconditionally above.
    target_link_libraries(whale_tests PRIVATE whale_gameplay whale_game_app whale_asset whale_editor_core whale_golden_support whale_rhi_null_backend whale_rhi_software_backend whale_renderer_device)
    target_compile_definitions(whale_tests PRIVATE
        WHALE_TEST_ASSET_DIR="${WHALE_TEST_SOURCE_ROOT}/assets"
    )
# Headless lane: the asset root is not graphics-dependent, so the same
# definition is emitted for the headless preset rather than only for the graphics one.
if(NOT WHALE_BUILD_GRAPHICS)
    target_compile_definitions(whale_tests PRIVATE
        WHALE_TEST_ASSET_DIR="${WHALE_TEST_SOURCE_ROOT}/assets"
    )
endif()
    target_compile_definitions(whale_tests PRIVATE
        WHALE_POST_GOLDEN_DIR="${WHALE_TEST_SOURCE_ROOT}/tests/golden/post"
    )

    # R0 RHI v2 test shaders. They are compiled with the same Vulkan SDK tool used by the
    # samples but kept in their own directory so sample shader naming never collides.
    find_program(WHALE_TEST_GLSLC
        NAMES glslangValidator
        HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin"
    )
    if(NOT WHALE_TEST_GLSLC)
        message(FATAL_ERROR "glslangValidator not found (required for RHI v2 GPU tests). Install the Vulkan SDK.")
    endif()

    # Material codegen tests compile emitted GLSL with the same validator. Defined only on
    # graphics lanes; headless test runs skip the subprocess check when it is absent.
    file(TO_CMAKE_PATH "${WHALE_TEST_GLSLC}" WHALE_TEST_GLSLC_DEFINE)
    target_compile_definitions(whale_tests PRIVATE WHALE_TEST_GLSLC="${WHALE_TEST_GLSLC_DEFINE}")

    # HLSL is validated with dxc when the Vulkan SDK ships it; absence is not fatal because
    # headless CI lanes do not build the graphics stack.
    find_program(WHALE_TEST_DXC
        NAMES dxc dxc.exe
        HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin"
    )
    if(WHALE_TEST_DXC)
        file(TO_CMAKE_PATH "${WHALE_TEST_DXC}" WHALE_TEST_DXC_DEFINE)
        target_compile_definitions(whale_tests PRIVATE WHALE_TEST_DXC="${WHALE_TEST_DXC_DEFINE}")
    endif()

    set(WHALE_R0_SHADER_DIR "${CMAKE_BINARY_DIR}/bin/shaders")
    function(whale_compile_test_shader output source)
        add_custom_command(
            OUTPUT "${WHALE_R0_SHADER_DIR}/${output}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${WHALE_R0_SHADER_DIR}"
            COMMAND "${WHALE_TEST_GLSLC}" -V --target-env vulkan1.2 ${ARGN}
                    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${source}"
                    -o "${WHALE_R0_SHADER_DIR}/${output}"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${source}"
            COMMENT "Compiling test shader ${source}"
            VERBATIM
        )
    endfunction()

    whale_compile_test_shader("r0_compute_increment.comp.spv" "r0_compute_increment.comp")
    whale_compile_test_shader("r0_storage_image.comp.spv" "r0_storage_image.comp")
    whale_compile_test_shader("lfv_splat_test.comp.spv" "lfv_splat.comp")
    whale_compile_test_shader("cloud_shadow_temporal_probe.comp.spv" "cloud_shadow_temporal_probe.comp"
                            "-I${CMAKE_SOURCE_DIR}/shaders/glsl/include")
    whale_compile_test_shader("hlod_merge_test.comp.spv" "hlod_merge.comp")
    whale_compile_test_shader("bindless_sample.comp.spv" "bindless_sample.comp")
    whale_compile_test_shader("r0_cull_args.comp.spv" "r0_cull_args.comp")
    whale_compile_test_shader("r0_fullscreen.vert.spv" "r0_fullscreen.vert")
    whale_compile_test_shader("r0_solid.frag.spv" "r0_solid.frag")
    # Instanced shadow gate: two depth vertex stages, one per attribute set (per-item and
    # instanced). Sharing a single module - or reusing the fullscreen one - makes either the
    # stage or the pipeline declare locations the other side does not, which the validation
    # layer reports as VUID-VkGraphicsPipelineCreateInfo-Input-07904.
    whale_compile_test_shader("shadow_item.vert.spv" "shadow_item.vert")
    whale_compile_test_shader("shadow_instanced.vert.spv" "shadow_instanced.vert")
    # GPU skin cache vertex-fetch equivalence. The vertex module includes the
    # shipping shaders/glsl/include/skin_cache.glsl, compiled against set 0 so
    # the test can bind the cache's own descriptor layout.
    whale_compile_test_shader("skin_cache_fetch.vert.spv" "skin_cache_fetch.vert"
                            "-I${CMAKE_SOURCE_DIR}/shaders/glsl/include" -DWHALE_SKIN_CACHE_SET=0)
    whale_compile_test_shader("skin_cache_fetch.frag.spv" "skin_cache_fetch.frag")
    # R1 ray query test shader. Vulkan 1.2 target plus GL_EXT_ray_query is enough for the
    # guarded GPU test; the shipping effect shaders live in shaders/glsl once the facade is used.
    whale_compile_test_shader("r1_ray_query.comp.spv" "r1_ray_query.comp")
    # Ember mesh-SDF sample/gradient/push parity. Includes the shipping
    # shaders/glsl/include/mesh_sdf.glsl so the probe exercises the same code
    # particles_update.comp uses.
    whale_compile_test_shader("mesh_sdf_probe.comp.spv" "mesh_sdf_probe.comp"
                            "-I${CMAKE_SOURCE_DIR}/shaders/glsl/include")
    # GPU bitonic sort for the compact narrow band (replaces the host sort).
    whale_compile_test_shader("sort_narrow_band.comp.spv" "sort_narrow_band.comp")
    # Surface-noise + water compile gate. The math parity lives in the CPU mirrors;
    # this probe only proves both includes still compile through glslang, which the
    # build would otherwise never check for water.glsl (no production consumer yet).
    whale_compile_test_shader("noise_water_probe.comp.spv" "noise_water_probe.comp"
                            "-I${CMAKE_SOURCE_DIR}/shaders/glsl/include")

    # R2 cluster assignment shader: compiled from the shipping shader tree, into the same
    # directory the R0 test shaders use, so read_test_spirv() finds it with no extra define.
    set(WHALE_R2_CLUSTER_ASSIGN_SPV "${WHALE_R0_SHADER_DIR}/r2_cluster_light_assign.comp.spv")
    add_custom_command(
        OUTPUT "${WHALE_R2_CLUSTER_ASSIGN_SPV}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${WHALE_R0_SHADER_DIR}"
        COMMAND "${WHALE_TEST_GLSLC}" -V --target-env vulkan1.2
                "-I${CMAKE_SOURCE_DIR}/shaders/glsl/include"
                "${CMAKE_SOURCE_DIR}/shaders/glsl/cluster_light_assign.comp"
                -o "${WHALE_R2_CLUSTER_ASSIGN_SPV}"
        DEPENDS "${CMAKE_SOURCE_DIR}/shaders/glsl/cluster_light_assign.comp"
        COMMENT "Compiling cluster_light_assign.comp"
        VERBATIM
    )
    # R3 screen-space effect shaders (shared with the samples). The effect sources live in the
    # top-level shaders/glsl directory and include shaders/glsl/include. They are compiled into a
    # test-only directory so the rules never collide with the sample shader rules that target
    # bin/shaders when both tests and samples are enabled.
    set(WHALE_GLSL_INCLUDE_DIR "${CMAKE_SOURCE_DIR}/shaders/glsl/include")
    set(WHALE_TEST_EFFECT_SHADER_DIR "${CMAKE_BINARY_DIR}/bin/test_shaders")

    # Transitive closure of a shader's #include "..." directives, resolved under
    # shaders/glsl/include. The compile rules below must depend on every file the
    # compiler actually reads: without this, editing an included .glsl leaves the
    # SPIR-V on disk stale and Ninja sees no reason to rebuild it, so the module
    # the test loads silently disagrees with the CPU oracle it is compared against
    # while every source file looks current. That is exactly the failure mode that
    # produced a recorded intermittent GPU test divergence with no source
    # difference. Computed once per source at configure time, so a new include is
    # picked up by re-running CMake with no further bookkeeping.
    function(whale_shader_include_closure source_dir relative_source out_var)
        set(pending "${source_dir}/${relative_source}")
        set(seen "")
        set(front 0)
        list(LENGTH pending pending_length)
        while(pending_length GREATER front)
            list(GET pending ${front} current)
            math(EXPR front "${front} + 1")
            list(LENGTH pending pending_length)
            file(STRINGS "${current}" include_lines REGEX "#include")
            foreach(include_line IN LISTS include_lines)
                if(include_line MATCHES "#include[ \t]*\"([^\"]+)\"")
                    set(candidate "${WHALE_GLSL_INCLUDE_DIR}/${CMAKE_MATCH_1}")
                    if(EXISTS "${candidate}")
                        list(FIND seen "${candidate}" known)
                        if(known LESS 0)
                            list(APPEND seen "${candidate}")
                            list(APPEND pending "${candidate}")
                        endif()
                    endif()
                endif()
            endforeach()
        endwhile()
        set(${out_var} "${seen}" PARENT_SCOPE)
    endfunction()

    # The effect modules historically shared a fixed include set. Those paths stay
    # listed so a module that reads them through a path this scan cannot resolve
    # (a compiler-generated include, say) still rebuilds when they change.
    set(WHALE_EFFECT_SHADER_STATIC_DEPENDS
        "${WHALE_GLSL_INCLUDE_DIR}/glint.glsl"
        "${WHALE_GLSL_INCLUDE_DIR}/glint_surface.glsl"
        "${WHALE_GLSL_INCLUDE_DIR}/material.glsl"
        "${WHALE_GLSL_INCLUDE_DIR}/vtex.glsl")

    function(whale_compile_effect_shader output source)
        whale_shader_include_closure("${CMAKE_SOURCE_DIR}/shaders/glsl" "${source}" include_closure)
        add_custom_command(
            OUTPUT "${WHALE_TEST_EFFECT_SHADER_DIR}/${output}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${WHALE_TEST_EFFECT_SHADER_DIR}"
            COMMAND "${WHALE_TEST_GLSLC}" -V --target-env vulkan1.2
                    "-I${WHALE_GLSL_INCLUDE_DIR}"
                    ${ARGN}
                    "${CMAKE_SOURCE_DIR}/shaders/glsl/${source}"
                    -o "${WHALE_TEST_EFFECT_SHADER_DIR}/${output}"
            DEPENDS
                "${CMAKE_SOURCE_DIR}/shaders/glsl/${source}"
                ${WHALE_EFFECT_SHADER_STATIC_DEPENDS}
                ${include_closure}
            COMMENT "Compiling effect shader ${source}"
            VERBATIM
        )
    endfunction()

    # GPU narrow-band SDF distance build. The shipping module under shaders/glsl
    # is compiled, not a copy of it: EmberPass builds the band with this exact
    # SPIR-V when EmberSettings::sdf_narrow_band_gpu_build is on, so the parity
    # test below exercises the production module. It lands in the effect
    # directory because samples/CMakeLists.txt owns the production copy under
    # bin/shaders and one output must have exactly one rule.
    whale_compile_effect_shader("mesh_sdf_narrow_build.comp.spv" "mesh_sdf_narrow_build.comp")
    # Opt-in GPU dense mesh-SDF volume build. Same shipping-module pattern as the
    # narrow build: one rule per output directory, and the parity test below reads
    # this copy while EmberPass reads the bin/shaders one.
    whale_compile_effect_shader("mesh_sdf_dense_build.comp.spv" "mesh_sdf_dense_build.comp")
    # Opt-in weighted-blended OIT modules. Shipping sources, compiled into the
    # effect directory because samples/CMakeLists.txt owns the production copies
    # under bin/shaders. Two accumulation permutations: the shipped default and
    # the textured one the GPU/CPU textured-OIT parity case uses.
    whale_compile_effect_shader("strata_sw_oit_accum.comp.spv" "strata_sw_oit_accum.comp"
                            -DSTRATA_SW_OIT_TEXTURED=0)
    whale_compile_effect_shader("strata_sw_oit_accum_textured.comp.spv" "strata_sw_oit_accum.comp"
                            -DSTRATA_SW_OIT_TEXTURED=1)
    whale_compile_effect_shader("strata_sw_oit_resolve.comp.spv" "strata_sw_oit_resolve.comp")
    # Opt-in exact-ordering OIT permutation (per-pixel fragment lists sorted and
    # composited back-to-front source-over in the resolve), same two accumulation
    # permutations as the weighted module.
    whale_compile_effect_shader("strata_sw_oit_exact_accum.comp.spv" "strata_sw_oit_exact_accum.comp"
                            -DSTRATA_SW_OIT_TEXTURED=0)
    whale_compile_effect_shader("strata_sw_oit_exact_accum_textured.comp.spv"
                            "strata_sw_oit_exact_accum.comp" -DSTRATA_SW_OIT_TEXTURED=1)
    whale_compile_effect_shader("strata_sw_oit_exact_resolve.comp.spv"
                            "strata_sw_oit_exact_resolve.comp")

    # Virtual-texture sampling test shader. VTEX_SET=0 matches its single-set
    # pipeline layout, unlike the sample permutations (4 forward, 2 deferred).
    set(WHALE_VTEX_SAMPLE_SPV "${WHALE_TEST_EFFECT_SHADER_DIR}/vtex_sample.frag.spv")
    add_custom_command(
        OUTPUT "${WHALE_VTEX_SAMPLE_SPV}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${WHALE_TEST_EFFECT_SHADER_DIR}"
        COMMAND "${WHALE_TEST_GLSLC}" -V --target-env vulkan1.2
                "-I${WHALE_GLSL_INCLUDE_DIR}" -DVTEX_SET=0
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/vtex_sample.frag"
                -o "${WHALE_VTEX_SAMPLE_SPV}"
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/vtex_sample.frag"
            "${WHALE_GLSL_INCLUDE_DIR}/vtex.glsl"
        COMMENT "Compiling vtex_sample.frag"
        VERBATIM
    )

    # Lane E indirect-draw gate: a vertex stage that reads its model by firstInstance and draws from a
    # shared geometry arena. Test-only, so it lives under tests/shaders.
    foreach(WHALE_ARENA_STAGE vert frag)
        add_custom_command(
            OUTPUT "${WHALE_TEST_EFFECT_SHADER_DIR}/arena_mdi.${WHALE_ARENA_STAGE}.spv"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${WHALE_TEST_EFFECT_SHADER_DIR}"
            COMMAND "${WHALE_TEST_GLSLC}" -V --target-env vulkan1.2
                    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/arena_mdi.${WHALE_ARENA_STAGE}"
                    -o "${WHALE_TEST_EFFECT_SHADER_DIR}/arena_mdi.${WHALE_ARENA_STAGE}.spv"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/arena_mdi.${WHALE_ARENA_STAGE}"
            COMMENT "Compiling arena_mdi.${WHALE_ARENA_STAGE}"
            VERBATIM
        )
    endforeach()

    whale_compile_effect_shader("fullscreen.vert.spv" "fullscreen.vert")
    # Rivet reconstruction parity: the test compares this shipping shader against the CPU
    # reconstruction oracle at 1x, 2x, 3x and 4x.
    whale_compile_effect_shader("rivet_upscale.frag.spv" "rivet_upscale.frag")
    # Rivet resolve parity: velocity-only rejection (spatial fallback) and the COP missing /
    # dilated-candidate rules are compared against the CPU oracle.
    whale_compile_effect_shader("rivet_resolve.frag.spv" "rivet_resolve.frag")
    # Virtual-texture runtime shaders: the sampler test builds its own
    # VirtualTexture, and the deferred path test uses the same feedback/debug
    # modules as the sample.
    whale_compile_effect_shader("vtex_feedback.comp.spv" "vtex_feedback.comp")
    whale_compile_effect_shader("vtex_debug.frag.spv" "vtex_debug.frag")
    whale_compile_effect_shader("ssao.comp.spv" "ssao.comp")
    whale_compile_effect_shader("ssao_blur.comp.spv" "ssao_blur.comp")
    whale_compile_effect_shader("ssr_trace.comp.spv" "ssr_trace.comp")
    whale_compile_effect_shader("rt_shadow.comp.spv" "rt_shadow.comp")
    whale_compile_effect_shader("rt_reflection.comp.spv" "rt_reflection.comp")
    whale_compile_effect_shader("rt_composite.frag.spv" "rt_composite.frag")
    whale_compile_effect_shader("ssr_temporal.comp.spv" "ssr_temporal.comp")
    whale_compile_effect_shader("ssr_resolve.frag.spv" "ssr_resolve.frag")
    whale_compile_effect_shader("screen_space_composite.frag.spv" "screen_space_composite.frag")
    whale_compile_effect_shader("glint_probe_trace.comp.spv" "glint_probe_trace.comp")
    whale_compile_effect_shader("glint_probe_update.comp.spv" "glint_probe_update.comp")
    whale_compile_effect_shader("glint_probe_border.comp.spv" "glint_probe_border.comp")
    whale_compile_effect_shader("glint_probe_bounds.comp.spv" "glint_probe_bounds.comp")
    whale_compile_effect_shader("glint_surface_capture.comp.spv" "glint_surface_capture.comp")
    whale_compile_effect_shader("glint_surface_mip.comp.spv" "glint_surface_mip.comp")
    whale_compile_effect_shader("glint_surface_light.comp.spv" "glint_surface_light.comp")
    whale_compile_effect_shader("glint_surface_probe.comp.spv" "glint_surface_probe.comp")
    whale_compile_effect_shader("glint_surface_integrate.comp.spv" "glint_surface_integrate.comp")
    whale_compile_effect_shader("glint_surface_denoise.comp.spv" "glint_surface_denoise.comp")
    whale_compile_effect_shader("glint_surface_bounce2.comp.spv" "glint_surface_bounce2.comp")
    whale_compile_effect_shader("glint_hzb_build.comp.spv" "glint_hzb_build.comp")
    whale_compile_effect_shader("glint_reflection_trace.comp.spv" "glint_reflection_trace.comp")
    whale_compile_effect_shader("glint_reflection_denoise.comp.spv" "glint_reflection_denoise.comp")
    whale_compile_effect_shader("glint_surface_composite.comp.spv" "glint_surface_composite.comp")
    whale_compile_effect_shader("strata_cull.comp.spv" "strata_cull.comp")
    whale_compile_effect_shader("scene_cull.comp.spv" "scene_cull.comp")
    whale_compile_effect_shader("strata_geometry_args.comp.spv" "strata_geometry_args.comp")
    whale_compile_effect_shader("strata_geometry_decode.comp.spv" "strata_geometry_decode.comp")
    whale_compile_effect_shader("strata_geometry.vert.spv" "strata_geometry.vert")
    whale_compile_effect_shader("strata_geometry_skinned.vert.spv" "strata_geometry.vert"
                              -DSKINNING=1)
    whale_compile_effect_shader("strata_hzb_build.comp.spv" "strata_hzb_build.comp")
    whale_compile_effect_shader("strata_sw_clear.comp.spv" "strata_sw_clear.comp")
    whale_compile_effect_shader("strata_sw_raster.comp.spv" "strata_sw_raster.comp"
                              -DSTRATA_SW_ALPHA_TEXTURED=0)
    whale_compile_effect_shader("strata_sw_raster_textured.comp.spv" "strata_sw_raster.comp"
                              -DSTRATA_SW_ALPHA_TEXTURED=1)
    whale_compile_effect_shader("strata_sw_resolve.comp.spv" "strata_sw_resolve.comp")
    whale_compile_effect_shader("strata_sw_preview.vert.spv" "strata_sw_preview.vert")
    whale_compile_effect_shader("strata_sw_preview.frag.spv" "strata_sw_preview.frag")
    whale_compile_effect_shader("strata_sw_gbuffer.vert.spv" "strata_sw_gbuffer.vert")
    whale_compile_effect_shader("strata_sw_gbuffer.frag.spv" "strata_sw_gbuffer.frag"
                              -DSTRATA_SW_TEXTURED=1)
    whale_compile_effect_shader("strata_sw_gbuffer_untextured.frag.spv" "strata_sw_gbuffer.frag"
                              -DSTRATA_SW_TEXTURED=0)
    whale_compile_effect_shader("cloth_sim.comp.spv" "cloth_sim.comp")
    whale_compile_effect_shader("sprout_scatter.comp.spv" "sprout_scatter.comp")

    # S1 layered-material evaluation shader. It includes the shipping layered.glsl so the GPU/CPU
    # parity test exercises the same functions the deferred lighting pass uses.
    set(WHALE_S1_LAYERED_EVAL_SPV "${WHALE_R0_SHADER_DIR}/layered_eval.comp.spv")
    add_custom_command(
        OUTPUT "${WHALE_S1_LAYERED_EVAL_SPV}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${WHALE_R0_SHADER_DIR}"
        COMMAND "${WHALE_TEST_GLSLC}" -V --target-env vulkan1.2
                "-I${WHALE_GLSL_INCLUDE_DIR}"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/layered_eval.comp"
                -o "${WHALE_S1_LAYERED_EVAL_SPV}"
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/layered_eval.comp"
            "${WHALE_GLSL_INCLUDE_DIR}/layered.glsl"
        COMMENT "Compiling layered_eval.comp"
        VERBATIM
    )

    # Lamina closure-form CPU/GPU parity probe. Same shipping layered.glsl as the deferred pass.
    set(WHALE_LAMINA_CLOSURE_EVAL_SPV "${WHALE_R0_SHADER_DIR}/closure_eval.comp.spv")
    add_custom_command(
        OUTPUT "${WHALE_LAMINA_CLOSURE_EVAL_SPV}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${WHALE_R0_SHADER_DIR}"
        COMMAND "${WHALE_TEST_GLSLC}" -V --target-env vulkan1.2
                "-I${WHALE_GLSL_INCLUDE_DIR}"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/closure_eval.comp"
                -o "${WHALE_LAMINA_CLOSURE_EVAL_SPV}"
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/closure_eval.comp"
            "${WHALE_GLSL_INCLUDE_DIR}/layered.glsl"
        COMMENT "Compiling closure_eval.comp"
        VERBATIM
    )

    # Visage face-shading CPU/GPU parity probe. It includes the shipping
    # face.glsl so the test covers skin, eye, teeth, lip and hair terms.
    set(WHALE_VISAGE_FACE_PROBE_SPV "${WHALE_R0_SHADER_DIR}/visage_face_probe.comp.spv")
    add_custom_command(
        OUTPUT "${WHALE_VISAGE_FACE_PROBE_SPV}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${WHALE_R0_SHADER_DIR}"
        COMMAND "${WHALE_TEST_GLSLC}" -V --target-env vulkan1.2
                "-I${WHALE_GLSL_INCLUDE_DIR}"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/visage_face_probe.comp"
                -o "${WHALE_VISAGE_FACE_PROBE_SPV}"
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/visage_face_probe.comp"
            "${WHALE_GLSL_INCLUDE_DIR}/face.glsl"
            "${WHALE_GLSL_INCLUDE_DIR}/brdf.glsl"
            "${WHALE_GLSL_INCLUDE_DIR}/material.glsl"
        COMMENT "Compiling visage_face_probe.comp"
        VERBATIM
    )

    # Material-lobe CPU/GPU parity probe. It includes the shipping lobe.glsl + brdf.glsl.
    set(WHALE_MATERIAL_LOBES_EVAL_SPV "${WHALE_R0_SHADER_DIR}/material_lobes_eval.comp.spv")
    add_custom_command(
        OUTPUT "${WHALE_MATERIAL_LOBES_EVAL_SPV}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${WHALE_R0_SHADER_DIR}"
        COMMAND "${WHALE_TEST_GLSLC}" -V --target-env vulkan1.2
                "-I${WHALE_GLSL_INCLUDE_DIR}"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/material_lobes_eval.comp"
                -o "${WHALE_MATERIAL_LOBES_EVAL_SPV}"
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/material_lobes_eval.comp"
            "${WHALE_GLSL_INCLUDE_DIR}/brdf.glsl"
            "${WHALE_GLSL_INCLUDE_DIR}/lobe.glsl"
        COMMENT "Compiling material_lobes_eval.comp"
        VERBATIM
    )

    add_custom_target(whale_r0_test_shaders DEPENDS
        "${WHALE_R0_SHADER_DIR}/r0_compute_increment.comp.spv"
        "${WHALE_R0_SHADER_DIR}/r0_storage_image.comp.spv"
        "${WHALE_R0_SHADER_DIR}/lfv_splat_test.comp.spv"
        "${WHALE_R0_SHADER_DIR}/hlod_merge_test.comp.spv"
        "${WHALE_R0_SHADER_DIR}/bindless_sample.comp.spv"
        "${WHALE_R0_SHADER_DIR}/r0_cull_args.comp.spv"
        "${WHALE_R0_SHADER_DIR}/r0_fullscreen.vert.spv"
        "${WHALE_R0_SHADER_DIR}/r0_solid.frag.spv"
        "${WHALE_R0_SHADER_DIR}/shadow_item.vert.spv"
        "${WHALE_R0_SHADER_DIR}/shadow_instanced.vert.spv"
        "${WHALE_R0_SHADER_DIR}/skin_cache_fetch.vert.spv"
        "${WHALE_R0_SHADER_DIR}/skin_cache_fetch.frag.spv"
        "${WHALE_R0_SHADER_DIR}/r1_ray_query.comp.spv"
        "${WHALE_R0_SHADER_DIR}/mesh_sdf_probe.comp.spv"
        "${WHALE_R0_SHADER_DIR}/sort_narrow_band.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/mesh_sdf_narrow_build.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/mesh_sdf_dense_build.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_oit_accum.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_oit_accum_textured.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_oit_resolve.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_oit_exact_accum.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_oit_exact_accum_textured.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_oit_exact_resolve.comp.spv"
        "${WHALE_R0_SHADER_DIR}/noise_water_probe.comp.spv"
        "${WHALE_R2_CLUSTER_ASSIGN_SPV}"
        "${WHALE_S1_LAYERED_EVAL_SPV}"
        "${WHALE_LAMINA_CLOSURE_EVAL_SPV}"
        "${WHALE_MATERIAL_LOBES_EVAL_SPV}"
        "${WHALE_VISAGE_FACE_PROBE_SPV}"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_cull.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/scene_cull.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/arena_mdi.vert.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/arena_mdi.frag.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_geometry_args.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_geometry_decode.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_geometry.vert.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_hzb_build.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_clear.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_raster.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_raster_textured.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_resolve.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_preview.vert.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_preview.frag.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_gbuffer.vert.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_gbuffer.frag.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/strata_sw_gbuffer_untextured.frag.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/cloth_sim.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/sprout_scatter.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/fullscreen.vert.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/rivet_upscale.frag.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/rivet_resolve.frag.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/vtex_feedback.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/vtex_debug.frag.spv"
        "${WHALE_VTEX_SAMPLE_SPV}"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/ssao.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/ssao_blur.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/ssr_trace.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/ssr_temporal.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/ssr_resolve.frag.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/screen_space_composite.frag.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_probe_trace.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_probe_update.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_probe_border.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_probe_bounds.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_surface_capture.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_surface_mip.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_surface_light.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_surface_probe.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_surface_integrate.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_surface_denoise.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_surface_bounce2.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_hzb_build.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_reflection_trace.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_reflection_denoise.comp.spv"
        "${WHALE_TEST_EFFECT_SHADER_DIR}/glint_surface_composite.comp.spv"
    )
    add_dependencies(whale_tests whale_r0_test_shaders)
    target_compile_definitions(whale_tests PRIVATE
        WHALE_R0_SHADER_DIR="${WHALE_TEST_BUILD_ROOT}/bin/shaders"
        WHALE_TEST_EFFECT_SHADER_DIR="${WHALE_TEST_BUILD_ROOT}/bin/test_shaders"
    )

    # On/off pair gate for the R3 golden tests (also usable by hand).
    add_executable(whale_image_pair_check image_pair_check.cpp)
    target_link_libraries(whale_image_pair_check PRIVATE whale_golden_support)
    if(MSVC)
        target_compile_options(whale_image_pair_check PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    else()
        target_compile_options(whale_image_pair_check PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endif()

if(WHALE_BUILD_SCRIPTING)
    target_link_libraries(whale_tests PRIVATE whale_scripting)

    find_program(WHALE_DOTNET_EXECUTABLE
        NAMES dotnet dotnet.exe
        HINTS
            "$ENV{DOTNET_ROOT}"
            "C:/Program Files/dotnet"
            "C:/Program Files (x86)/dotnet"
            "/usr/share/dotnet"
            "/usr/lib/dotnet"
            "/usr/local/share/dotnet"
        DOC "dotnet host used to build the managed scripting test assembly"
    )

    if(NOT WHALE_DOTNET_EXECUTABLE)
        message(FATAL_ERROR
            "WHALE_BUILD_SCRIPTING=ON but no dotnet executable was found. "
            "Install the .NET SDK, set DOTNET_ROOT, or configure with "
            "-DWHALE_BUILD_SCRIPTING=OFF.")
    endif()

    set(WHALE_SCRIPTING_SMOKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/scripting/Smoke")
    set(WHALE_SCRIPTING_SMOKE_BUILD_DIR "${CMAKE_BINARY_DIR}/scripting/smoke-build")
    set(WHALE_SCRIPTING_SMOKE_OBJ_DIR "${CMAKE_BINARY_DIR}/scripting/smoke-obj")
    set(WHALE_SCRIPTING_SMOKE_OUTPUT_DIR "${CMAKE_BINARY_DIR}/managed/Smoke")
    set(WHALE_SCRIPTING_SMOKE_ASSEMBLY "${WHALE_SCRIPTING_SMOKE_OUTPUT_DIR}/Smoke.dll")
    set(WHALE_SCRIPTING_SMOKE_RUNTIMECONFIG
        "${WHALE_SCRIPTING_SMOKE_OUTPUT_DIR}/Smoke.runtimeconfig.json")
    set(WHALE_SCRIPTING_SMOKE_DEPS "${WHALE_SCRIPTING_SMOKE_OUTPUT_DIR}/Smoke.deps.json")

    file(GLOB WHALE_SCRIPTING_SMOKE_SOURCES CONFIGURE_DEPENDS
        "${WHALE_SCRIPTING_SMOKE_SOURCE_DIR}/*.cs")

    add_custom_command(
        OUTPUT
            "${WHALE_SCRIPTING_SMOKE_ASSEMBLY}"
            "${WHALE_SCRIPTING_SMOKE_RUNTIMECONFIG}"
            "${WHALE_SCRIPTING_SMOKE_DEPS}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${WHALE_SCRIPTING_SMOKE_BUILD_DIR}"
            "${WHALE_SCRIPTING_SMOKE_OBJ_DIR}"
            "${WHALE_SCRIPTING_SMOKE_OUTPUT_DIR}"
        COMMAND "${CMAKE_COMMAND}" -E env
            "DOTNET_CLI_TELEMETRY_OPTOUT=1"
            "DOTNET_NOLOGO=1"
            "DOTNET_SKIP_FIRST_TIME_EXPERIENCE=1"
            "${WHALE_DOTNET_EXECUTABLE}" build
            "${WHALE_SCRIPTING_SMOKE_SOURCE_DIR}/Smoke.csproj"
            -c Release
            --nologo
            -o "${WHALE_SCRIPTING_SMOKE_BUILD_DIR}"
            "-p:BaseIntermediateOutputPath=${WHALE_SCRIPTING_SMOKE_OBJ_DIR}/"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${WHALE_SCRIPTING_SMOKE_BUILD_DIR}/Smoke.dll"
            "${WHALE_SCRIPTING_SMOKE_ASSEMBLY}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${WHALE_SCRIPTING_SMOKE_BUILD_DIR}/Smoke.runtimeconfig.json"
            "${WHALE_SCRIPTING_SMOKE_RUNTIMECONFIG}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${WHALE_SCRIPTING_SMOKE_BUILD_DIR}/Smoke.deps.json"
            "${WHALE_SCRIPTING_SMOKE_DEPS}"
        DEPENDS
            "${WHALE_SCRIPTING_SMOKE_SOURCE_DIR}/Smoke.csproj"
            ${WHALE_SCRIPTING_SMOKE_SOURCES}
        COMMENT "Building managed scripting smoke assembly (dotnet: ${WHALE_DOTNET_EXECUTABLE})"
        VERBATIM
    )

    add_custom_target(whale_scripting_smoke ALL
        DEPENDS
            "${WHALE_SCRIPTING_SMOKE_ASSEMBLY}"
            "${WHALE_SCRIPTING_SMOKE_RUNTIMECONFIG}"
            "${WHALE_SCRIPTING_SMOKE_DEPS}"
    )
    add_dependencies(whale_tests whale_scripting_smoke)

    target_compile_definitions(whale_tests PRIVATE
        WHALE_SCRIPTING_TEST_ASSEMBLY="${WHALE_TEST_BUILD_ROOT}/managed/Smoke/Smoke.dll"
        WHALE_SCRIPTING_TEST_RUNTIMECONFIG="${WHALE_TEST_BUILD_ROOT}/managed/Smoke/Smoke.runtimeconfig.json"
    )

    # -----------------------------------------------------------------------
    # M17.3 gameplay bindings/hot reload tests.
    #
    # Two builds of tests/scripting/Gameplay are produced at build time: A is
    # the initial behaviour and B is copied over A while the runtime watches
    # the assembly. Different AssemblyVersion values make the swap visible in
    # the reload log.
    # -----------------------------------------------------------------------
    target_link_libraries(whale_tests PRIVATE whale_scripting_gameplay)
    add_dependencies(whale_tests whale_gameplay_managed)

    set(WHALE_GAMEPLAY_TEST_SCRIPT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/scripting/Gameplay")
    set(WHALE_GAMEPLAY_TEST_SCRIPT_A_DIR "${CMAKE_BINARY_DIR}/scripting/gameplay-test-a")
    set(WHALE_GAMEPLAY_TEST_SCRIPT_B_DIR "${CMAKE_BINARY_DIR}/scripting/gameplay-test-b")
    set(WHALE_GAMEPLAY_TEST_SCRIPT_A_OBJ "${CMAKE_BINARY_DIR}/scripting/gameplay-test-a-obj")
    set(WHALE_GAMEPLAY_TEST_SCRIPT_B_OBJ "${CMAKE_BINARY_DIR}/scripting/gameplay-test-b-obj")
    set(WHALE_GAMEPLAY_TEST_SCRIPT_A "${WHALE_GAMEPLAY_TEST_SCRIPT_A_DIR}/GameplayScript.dll")
    set(WHALE_GAMEPLAY_TEST_SCRIPT_B "${WHALE_GAMEPLAY_TEST_SCRIPT_B_DIR}/GameplayScript.dll")
    set(WHALE_GAMEPLAY_TEST_DEPLOY_DIR "${CMAKE_BINARY_DIR}/scripting/gameplay-deploy")
    set(WHALE_GAMEPLAY_MANAGED_DLL
        "${CMAKE_BINARY_DIR}/managed/Gameplay/Whale.Gameplay.dll")
    set(WHALE_GAMEPLAY_MANAGED_RUNTIMECONFIG
        "${CMAKE_BINARY_DIR}/managed/Gameplay/Whale.Gameplay.runtimeconfig.json")

    file(GLOB WHALE_GAMEPLAY_TEST_SCRIPT_SOURCES CONFIGURE_DEPENDS
        "${WHALE_GAMEPLAY_TEST_SCRIPT_DIR}/*.cs")

    add_custom_command(
        OUTPUT "${WHALE_GAMEPLAY_TEST_SCRIPT_A}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${WHALE_GAMEPLAY_TEST_SCRIPT_A_DIR}"
            "${WHALE_GAMEPLAY_TEST_SCRIPT_A_OBJ}"
        COMMAND "${CMAKE_COMMAND}" -E env
            "DOTNET_CLI_TELEMETRY_OPTOUT=1"
            "DOTNET_NOLOGO=1"
            "${WHALE_DOTNET_EXECUTABLE}" build
            "${WHALE_GAMEPLAY_TEST_SCRIPT_DIR}/GameplayScript.csproj"
            -c Release
            --nologo
            -o "${WHALE_GAMEPLAY_TEST_SCRIPT_A_DIR}"
            "-p:BaseIntermediateOutputPath=${WHALE_GAMEPLAY_TEST_SCRIPT_A_OBJ}/"
            "-p:WhaleGameplayDir=${CMAKE_BINARY_DIR}/managed/Gameplay"
        DEPENDS
            "${WHALE_GAMEPLAY_TEST_SCRIPT_DIR}/GameplayScript.csproj"
            ${WHALE_GAMEPLAY_TEST_SCRIPT_SOURCES}
            "${WHALE_GAMEPLAY_MANAGED_DLL}"
        COMMENT "Building gameplay reload fixture A"
        VERBATIM
    )

    add_custom_command(
        OUTPUT "${WHALE_GAMEPLAY_TEST_SCRIPT_B}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${WHALE_GAMEPLAY_TEST_SCRIPT_B_DIR}"
            "${WHALE_GAMEPLAY_TEST_SCRIPT_B_OBJ}"
        COMMAND "${CMAKE_COMMAND}" -E env
            "DOTNET_CLI_TELEMETRY_OPTOUT=1"
            "DOTNET_NOLOGO=1"
            "${WHALE_DOTNET_EXECUTABLE}" build
            "${WHALE_GAMEPLAY_TEST_SCRIPT_DIR}/GameplayScript.csproj"
            -c Release
            --nologo
            -o "${WHALE_GAMEPLAY_TEST_SCRIPT_B_DIR}"
            "-p:BaseIntermediateOutputPath=${WHALE_GAMEPLAY_TEST_SCRIPT_B_OBJ}/"
            "-p:WhaleGameplayDir=${CMAKE_BINARY_DIR}/managed/Gameplay"
            "-p:GameplayVariant=B"
        DEPENDS
            "${WHALE_GAMEPLAY_TEST_SCRIPT_DIR}/GameplayScript.csproj"
            ${WHALE_GAMEPLAY_TEST_SCRIPT_SOURCES}
            "${WHALE_GAMEPLAY_MANAGED_DLL}"
        COMMENT "Building gameplay reload fixture B"
        VERBATIM
    )

    add_custom_target(whale_gameplay_test_scripts ALL
        DEPENDS "${WHALE_GAMEPLAY_TEST_SCRIPT_A}" "${WHALE_GAMEPLAY_TEST_SCRIPT_B}")
    add_dependencies(whale_tests whale_gameplay_test_scripts)

    target_compile_definitions(whale_tests PRIVATE
        WHALE_GAMEPLAY_TEST_BOOTSTRAP="${WHALE_TEST_BUILD_ROOT}/managed/Gameplay/Whale.Gameplay.dll"
        WHALE_GAMEPLAY_TEST_RUNTIMECONFIG="${WHALE_TEST_BUILD_ROOT}/managed/Gameplay/Whale.Gameplay.runtimeconfig.json"
        WHALE_GAMEPLAY_TEST_SCRIPT_A="${WHALE_TEST_BUILD_ROOT}/scripting/gameplay-test-a/GameplayScript.dll"
        WHALE_GAMEPLAY_TEST_SCRIPT_B="${WHALE_TEST_BUILD_ROOT}/scripting/gameplay-test-b/GameplayScript.dll"
        WHALE_GAMEPLAY_TEST_DEPLOY_DIR="${WHALE_TEST_BUILD_ROOT}/scripting/gameplay-deploy"
        # E8 live coding: the test copies this project into the build tree,
        # writes behaviour variants, and compiles with the real dotnet host.
        WHALE_LIVE_CODING_TEST_PROJECT="${WHALE_TEST_SOURCE_ROOT}/tests/scripting/LiveCoding/LiveCodingScript.csproj"
        WHALE_LIVE_CODING_TEST_DIR="${WHALE_TEST_BUILD_ROOT}/scripting/live-coding"
        WHALE_LIVE_CODING_TEST_DOTNET="${WHALE_DOTNET_EXECUTABLE}"
        WHALE_LIVE_CODING_TEST_GAMEPLAY_DIR="${WHALE_TEST_BUILD_ROOT}/managed/Gameplay"
    )

    # -----------------------------------------------------------------------
    # V2/A11 whale_game scripting fixture. Variant A forces sprint while moving;
    # variant B replaces the intent with an auto-walk. Both builds are deployed
    # into a writable directory so the game test can swap them at runtime.
    # -----------------------------------------------------------------------
    set(WHALE_GAME_SCRIPT_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/scripting/GameScripts")
    set(WHALE_GAME_SCRIPT_TEST_A_DIR "${CMAKE_BINARY_DIR}/scripting/game-script-test-a")
    set(WHALE_GAME_SCRIPT_TEST_B_DIR "${CMAKE_BINARY_DIR}/scripting/game-script-test-b")
    set(WHALE_GAME_SCRIPT_TEST_A_OBJ "${CMAKE_BINARY_DIR}/scripting/game-script-test-a-obj")
    set(WHALE_GAME_SCRIPT_TEST_B_OBJ "${CMAKE_BINARY_DIR}/scripting/game-script-test-b-obj")
    set(WHALE_GAME_SCRIPT_TEST_A "${WHALE_GAME_SCRIPT_TEST_A_DIR}/GameScript.dll")
    set(WHALE_GAME_SCRIPT_TEST_B "${WHALE_GAME_SCRIPT_TEST_B_DIR}/GameScript.dll")
    set(WHALE_GAME_SCRIPT_TEST_DEPLOY_DIR "${CMAKE_BINARY_DIR}/scripting/game-script-deploy")

    file(GLOB WHALE_GAME_SCRIPT_TEST_SOURCES CONFIGURE_DEPENDS
        "${WHALE_GAME_SCRIPT_TEST_DIR}/*.cs")

    add_custom_command(
        OUTPUT "${WHALE_GAME_SCRIPT_TEST_A}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${WHALE_GAME_SCRIPT_TEST_A_DIR}"
            "${WHALE_GAME_SCRIPT_TEST_A_OBJ}"
        COMMAND "${CMAKE_COMMAND}" -E env
            "DOTNET_CLI_TELEMETRY_OPTOUT=1"
            "DOTNET_NOLOGO=1"
            "${WHALE_DOTNET_EXECUTABLE}" build
            "${WHALE_GAME_SCRIPT_TEST_DIR}/GameScript.csproj"
            -c Release
            --nologo
            -o "${WHALE_GAME_SCRIPT_TEST_A_DIR}"
            "-p:BaseIntermediateOutputPath=${WHALE_GAME_SCRIPT_TEST_A_OBJ}/"
            "-p:WhaleGameplayDir=${CMAKE_BINARY_DIR}/managed/Gameplay"
        DEPENDS
            "${WHALE_GAME_SCRIPT_TEST_DIR}/GameScript.csproj"
            ${WHALE_GAME_SCRIPT_TEST_SOURCES}
            "${CMAKE_BINARY_DIR}/managed/Gameplay/Whale.Gameplay.dll"
        COMMENT "Building game scripting fixture A"
        VERBATIM
    )

    add_custom_command(
        OUTPUT "${WHALE_GAME_SCRIPT_TEST_B}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${WHALE_GAME_SCRIPT_TEST_B_DIR}"
            "${WHALE_GAME_SCRIPT_TEST_B_OBJ}"
        COMMAND "${CMAKE_COMMAND}" -E env
            "DOTNET_CLI_TELEMETRY_OPTOUT=1"
            "DOTNET_NOLOGO=1"
            "${WHALE_DOTNET_EXECUTABLE}" build
            "${WHALE_GAME_SCRIPT_TEST_DIR}/GameScript.csproj"
            -c Release
            --nologo
            -o "${WHALE_GAME_SCRIPT_TEST_B_DIR}"
            "-p:BaseIntermediateOutputPath=${WHALE_GAME_SCRIPT_TEST_B_OBJ}/"
            "-p:WhaleGameplayDir=${CMAKE_BINARY_DIR}/managed/Gameplay"
            "-p:GameplayVariant=B"
        DEPENDS
            "${WHALE_GAME_SCRIPT_TEST_DIR}/GameScript.csproj"
            ${WHALE_GAME_SCRIPT_TEST_SOURCES}
            "${CMAKE_BINARY_DIR}/managed/Gameplay/Whale.Gameplay.dll"
        COMMENT "Building game scripting fixture B"
        VERBATIM
    )

    add_custom_target(whale_game_script_test_scripts ALL
        DEPENDS "${WHALE_GAME_SCRIPT_TEST_A}" "${WHALE_GAME_SCRIPT_TEST_B}")
    add_dependencies(whale_tests whale_game_script_test_scripts)

    target_compile_definitions(whale_tests PRIVATE
        WHALE_GAME_SCRIPT_TEST_BOOTSTRAP="${WHALE_TEST_BUILD_ROOT}/managed/Gameplay/Whale.Gameplay.dll"
        WHALE_GAME_SCRIPT_TEST_RUNTIMECONFIG="${WHALE_TEST_BUILD_ROOT}/managed/Gameplay/Whale.Gameplay.runtimeconfig.json"
        WHALE_GAME_SCRIPT_TEST_SCRIPT_A="${WHALE_TEST_BUILD_ROOT}/scripting/game-script-test-a/GameScript.dll"
        WHALE_GAME_SCRIPT_TEST_SCRIPT_B="${WHALE_TEST_BUILD_ROOT}/scripting/game-script-test-b/GameScript.dll"
        WHALE_GAME_SCRIPT_TEST_DEPLOY_DIR="${WHALE_TEST_BUILD_ROOT}/scripting/game-script-deploy"
    )
endif()

if(MSVC)
    target_compile_options(whale_tests PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# Opt-in precompiled header. It pays off for a full-suite build and costs time
# for a 2-30 file subset, so the build-speed lane leaves it OFF. The header set
# is deliberately small, standard-only and warning-free with -Werror.
option(WHALE_TEST_PCH "Precompile a small stable standard-header set for whale_tests" OFF)
if(WHALE_TEST_PCH)
    target_precompile_headers(whale_tests PRIVATE
        <algorithm>
        <cmath>
        <cstdint>
        <filesystem>
        <memory>
        <string>
        <vector>
    )
endif()

# Record the resolved test list so the CMake-level subset check below can
# verify that a subset still includes the test main and the GPU lock helper.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/whale_test_sources.txt" "${WHALE_TEST_SOURCES}\n")

add_test(NAME whale_tests COMMAND whale_tests)

if(WHALE_BUILD_RUST_SAFETY)
    add_executable(whale_safety_rust_smoke
        ${CMAKE_SOURCE_DIR}/engine/safety/tests/ffi_smoke.cpp
    )
    target_link_libraries(whale_safety_rust_smoke PRIVATE whale_safety)
    add_test(NAME whale_safety_rust_ffi COMMAND whale_safety_rust_smoke)
endif()

# Heavy-suite serialization.
#
# RUN_SERIAL makes CTest schedule this test alone even under `ctest -j`. The
# suite is a single process that owns the GPU test lock, writes plugin/cook/pak
# fixtures in the build tree, and measures timing budgets when the perf gate is
# on. Running it beside a second job in the same CTest invocation would turn
# host contention and build-tree races into suite failures. Cross-process lane
# runs are handled separately by the GPU file lock in gpu_test_context.h.
# 1800 s leaves room for an ASan/Tsan build without masking a hang.
set_tests_properties(whale_tests PROPERTIES
    RUN_SERIAL TRUE
    TIMEOUT 1800
    LABELS "unit;portable"
)
if(WHALE_PERF_TESTS)
    set_tests_properties(whale_tests PROPERTIES LABELS "unit;portable;perf")
endif()

# Build-speed invariant check: cheap, no GPU, no compilation. It validates the
# subset list against the sources this build actually compiled and fails if the
# always-on support files ever drop out of a subset.
add_test(
    NAME whale_test_subset_manifest
    COMMAND ${CMAKE_COMMAND}
        "-DWHALE_TEST_SUBSET=${WHALE_TEST_SUBSET}"
        "-DWHALE_TEST_SOURCES_FILE=${CMAKE_CURRENT_BINARY_DIR}/whale_test_sources.txt"
        "-DWHALE_TESTS_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DWHALE_BUILD_GRAPHICS=${WHALE_BUILD_GRAPHICS}"
        -P "${CMAKE_SOURCE_DIR}/scripts/check-test-subset.cmake"
)

if(WHALE_SHARED_PATHS)
    # Relative definitions resolve against this directory, so keep CTest here.
    # (This is already the default; stating it makes the contract explicit.)
    set_tests_properties(whale_tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
endif()


# Static guard: the public tree must not carry NDA adapter code or markers.
add_test(
    NAME whale_console_boundary
    COMMAND ${CMAKE_COMMAND}
        "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
        -P "${CMAKE_SOURCE_DIR}/scripts/check-console-boundary.cmake"
)

# Naming policy gate: no engine feature marks in flags, filenames, document
# titles or identifiers. The script exits 1 and prints file:line on a hit.
find_program(WHALE_PWSH_EXECUTABLE NAMES pwsh powershell)
if(WHALE_PWSH_EXECUTABLE)
    add_test(
        NAME naming
        COMMAND "${WHALE_PWSH_EXECUTABLE}" -NoProfile -ExecutionPolicy Bypass
            -File "${CMAKE_SOURCE_DIR}/scripts/check-names.ps1"
    )
    set_tests_properties(naming PROPERTIES LABELS "policy;portable" TIMEOUT 180)
else()
    add_test(NAME naming COMMAND ${CMAKE_COMMAND} -E echo
        "naming: PowerShell not found; check-names.ps1 skipped on this host")
    set_tests_properties(naming PROPERTIES DISABLED TRUE)
endif()

# Packaging layout, Info.plist, archive modes, and determinism are pure Python,
# so the test runs on every host (including Windows) without a Mac or SDK.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(
        NAME whale_packaging
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tests/packaging/test_package.py"
    )
    set_tests_properties(whale_packaging PROPERTIES TIMEOUT 300 LABELS "packaging;portable")

    # The whale-dev MCP server exposes fixed repository commands only. Its smoke
    # test must not need a window, Vulkan device or editor process; a
    # nonexistent ICD proves the check stays graphics-free in CI.
    add_test(
        NAME whale_mcp_selftest
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tools/mcp/selftest.py"
    )
    set_tests_properties(whale_mcp_selftest PROPERTIES
        TIMEOUT 60
        LABELS "mcp;portable"
        ENVIRONMENT
            "VK_ICD_FILENAMES=${CMAKE_BINARY_DIR}/no-such-vulkan-icd.json;DISPLAY="
    )
endif()

# Deterministic content generation and the cooked-reader gate. The unit test
# needs no tool binaries; the 100-asset gate uses the built whale_cook and the
# whale_contentgen_check reader.
if(Python3_Interpreter_FOUND AND WHALE_BUILD_TOOLS)
    add_test(
        NAME contentgen_unit
        COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/unit/tools/test_contentgen.py"
    )
    add_test(
        NAME contentgen_100_assets
        COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/unit/tools/test_contentgen_gate.py"
            --count 100
            --cook-bin $<TARGET_FILE:whale_cook>
            --check-bin $<TARGET_FILE:whale_contentgen_check>
    )
    set_tests_properties(contentgen_unit PROPERTIES
        TIMEOUT 300 LABELS "contentgen;portable")
    set_tests_properties(contentgen_100_assets PROPERTIES
        TIMEOUT 1200 LABELS "contentgen;portable")
endif()

# Artifact checker for the graphical benchmark smoke test. It links only the graphics-free
# profiling library, so it also builds when WHALE_BUILD_GRAPHICS=OFF.
add_executable(whale_bench_check bench_check.cpp)
target_link_libraries(whale_bench_check PRIVATE whale_profiling)
if(MSVC)
    target_compile_options(whale_bench_check PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_bench_check PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(WHALE_BUILD_SAMPLES AND WHALE_BUILD_GRAPHICS)
    # Short, low-resolution empty-scene run: validates the harness end to end without making a
    # performance claim. A machine without a Vulkan device exits 4 and CTest skips it.
    set(WHALE_BENCH_SMOKE_DIR "${CMAKE_BINARY_DIR}/bench-smoke")
    add_test(
        NAME whale_bench_smoke
        COMMAND $<TARGET_FILE:whale_pbr>
            --bench --scene empty --frames 60 --warmup 5
            --width 320 --height 180 --quality low --no-validation
            --csv "${WHALE_BENCH_SMOKE_DIR}/bench.csv"
            --json "${WHALE_BENCH_SMOKE_DIR}/bench.json"
    )
    set_tests_properties(whale_bench_smoke PROPERTIES
        SKIP_RETURN_CODE 4
        FIXTURES_SETUP whale_bench_artifacts
        RUN_SERIAL TRUE
    )
    add_test(
        NAME whale_bench_smoke_check
        COMMAND $<TARGET_FILE:whale_bench_check>
            "${WHALE_BENCH_SMOKE_DIR}/bench.json"
            "${WHALE_BENCH_SMOKE_DIR}/bench.csv"
    )
    set_tests_properties(whale_bench_smoke_check PROPERTIES
        SKIP_RETURN_CODE 4
        FIXTURES_REQUIRED whale_bench_artifacts
    )
endif()

if(WHALE_BUILD_TOOLS)
    # End-to-end CLI check: two independent cooks must produce identical
    # manifest and product digests.
    add_test(
        NAME whale_cook_repro
        COMMAND $<TARGET_FILE:whale_cook>
            --manifest "${CMAKE_CURRENT_SOURCE_DIR}/data/m16/manifest.json"
            --out "${CMAKE_BINARY_DIR}/cook-test"
            --repro
    )
    set_tests_properties(whale_cook_repro PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        RUN_SERIAL TRUE
    )

    # End-to-end pak check: pack a real directory twice into one image, then
    # open and hash-verify it through the runtime reader.
    add_test(
        NAME whale_pak_pack
        COMMAND $<TARGET_FILE:whale_pak>
            pack
            --input "${CMAKE_CURRENT_SOURCE_DIR}/data/m16"
            --output "${CMAKE_BINARY_DIR}/pak-test/m16.whalepak"
            --compress
            --repro
    )
    set_tests_properties(whale_pak_pack PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        FIXTURES_SETUP whale_pak
        RUN_SERIAL TRUE
    )
    add_test(
        NAME whale_pak_verify
        COMMAND $<TARGET_FILE:whale_pak> verify "${CMAKE_BINARY_DIR}/pak-test/m16.whalepak"
    )
    set_tests_properties(whale_pak_verify PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        FIXTURES_REQUIRED whale_pak
    )
    add_test(
        NAME whale_pak_list
        COMMAND $<TARGET_FILE:whale_pak> list "${CMAKE_BINARY_DIR}/pak-test/m16.whalepak"
    )
    set_tests_properties(whale_pak_list PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        FIXTURES_REQUIRED whale_pak
    )
    add_test(
        NAME whale_pak_extract
        COMMAND $<TARGET_FILE:whale_pak> extract "${CMAKE_BINARY_DIR}/pak-test/m16.whalepak"
            --output "${CMAKE_BINARY_DIR}/pak-test/extracted"
    )
    set_tests_properties(whale_pak_extract PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        FIXTURES_REQUIRED whale_pak
    )

    # End-to-end delta patch: pack a base, build a patch that omits unchanged
    # files, then verify the patch through the base layer. Verifying the patch
    # alone must fail because it contains an WHALED delta.
    add_test(
        NAME whale_pak_p2_base
        COMMAND $<TARGET_FILE:whale_pak>
            pack
            --input "${CMAKE_CURRENT_SOURCE_DIR}/data/p2/base"
            --output "${CMAKE_BINARY_DIR}/pak-p2/base.whalepak"
            --compress
            --repro
    )
    set_tests_properties(whale_pak_p2_base PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        FIXTURES_SETUP whale_pak_p2_base
    )
    add_test(
        NAME whale_pak_p2_patch
        COMMAND $<TARGET_FILE:whale_pak>
            patch
            --base "${CMAKE_BINARY_DIR}/pak-p2/base.whalepak"
            --input "${CMAKE_CURRENT_SOURCE_DIR}/data/p2/v2"
            --output "${CMAKE_BINARY_DIR}/pak-p2/patch.whalepak"
            --manifest-out "${CMAKE_BINARY_DIR}/pak-p2/patch.whalebin"
            --compress
            --repro
    )
    set_tests_properties(whale_pak_p2_patch PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        FIXTURES_REQUIRED whale_pak_p2_base
        FIXTURES_SETUP whale_pak_p2_patch
    )
    add_test(
        NAME whale_pak_p2_verify_base
        COMMAND $<TARGET_FILE:whale_pak> verify "${CMAKE_BINARY_DIR}/pak-p2/base.whalepak"
    )
    set_tests_properties(whale_pak_p2_verify_base PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        FIXTURES_REQUIRED whale_pak_p2_base
    )
    add_test(
        NAME whale_pak_p2_verify_patch
        COMMAND $<TARGET_FILE:whale_pak>
            verify "${CMAKE_BINARY_DIR}/pak-p2/patch.whalepak"
            --layer "${CMAKE_BINARY_DIR}/pak-p2/base.whalepak"
    )
    set_tests_properties(whale_pak_p2_verify_patch PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        FIXTURES_REQUIRED whale_pak_p2_patch
    )
    add_test(
        NAME whale_pak_p2_verify_orphan
        COMMAND $<TARGET_FILE:whale_pak> verify "${CMAKE_BINARY_DIR}/pak-p2/patch.whalepak"
    )
    set_tests_properties(whale_pak_p2_verify_orphan PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        FIXTURES_REQUIRED whale_pak_p2_patch
        WILL_FAIL TRUE
    )

    # Texture cooking end to end: BC7/BC5/RGBA8 products, mips, and hashes.
    add_test(
        NAME whale_cook_texture_repro
        COMMAND $<TARGET_FILE:whale_cook>
            --manifest "${CMAKE_CURRENT_SOURCE_DIR}/data/m16/texture-manifest.json"
            --out "${CMAKE_BINARY_DIR}/cook-texture-test"
            --repro
    )
    set_tests_properties(whale_cook_texture_repro PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        RUN_SERIAL TRUE
    )

    # The pak family writes pak-test/ and pak-p2/ in the build tree and shares
    # the archive reader. Schedule it away from any other test job.
    set_tests_properties(
        whale_pak_pack whale_pak_verify whale_pak_list whale_pak_extract
        whale_pak_p2_base whale_pak_p2_patch
        whale_pak_p2_verify_base whale_pak_p2_verify_patch whale_pak_p2_verify_orphan
        PROPERTIES RUN_SERIAL TRUE
    )
endif()



