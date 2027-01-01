# Unit tests. Each entry is [name, test sources, extra dependencies]. Every test gets andromeda_pure_dep; add andromeda_core_dep to the third field for a test that
# needs compositor code. Either way a test never lists or recompiles a source.
unit_tests = [
  ['qos-policy', ['unit/qos_policy.cpp'], []],
  ['action-grants', ['unit/action_grants.cpp'], []],
  ['consent-guard', ['unit/consent_guard.cpp'], []],
  ['action-trail', ['unit/action_trail.cpp'], []],
  ['text-field-tap', ['unit/text_field_tap.cpp'], []],
  ['keyboard-lift', ['unit/keyboard_lift.cpp'], []],
  ['keyboard-room', ['unit/keyboard_room.cpp'], []],
  ['settings-shortcut', ['unit/settings_shortcut.cpp'], []],
  ['qos-cpu-topology', ['unit/qos_cpu_topology.cpp'], []],
  ['qos-holds', ['unit/qos_holds.cpp'], []],
  ['qos-reclaim-plan', ['unit/qos_reclaim_plan.cpp'], []],
  ['qos-controller', ['unit/qos_controller.cpp'], [andromeda_core_dep]],
  ['loop-bus', ['unit/loop_bus.cpp'], [andromeda_core_dep]],
  ['apps-bus', ['unit/apps_bus.cpp'], [andromeda_core_dep]],
  ['overview-arrange', ['unit/overview_arrange.cpp'], []],
  ['overview-navigation', ['unit/overview_navigation.cpp'], []],
  ['overview-interact', ['unit/overview_interact.cpp'], []],
  ['overview-card-pointer', ['unit/overview_card_pointer.cpp'], []],
  ['snap-assist-mode', ['unit/snap_assist_mode.cpp'], []],
  ['slide-mode', ['unit/slide_mode.cpp'], []],
  ['view-visibility', ['unit/view_visibility.cpp'], []],
  ['screen-freeze-phase', ['unit/screen_freeze_phase.cpp'], []],
  ['deferred-activation', ['unit/deferred_activation.cpp'], []],
  ['presence', ['unit/presence.cpp'], []],
  ['caps-lock', ['unit/caps_lock.cpp'], []],
  ['game-identity', ['unit/game_identity.cpp'], []],
  ['client-trust', ['unit/client_trust.cpp'], []],
  ['clipboard-ask', ['unit/clipboard_ask.cpp'], []],
  ['chromium-scroll', ['unit/chromium_scroll.cpp'], []],
  ['session-activity', ['unit/session_activity.cpp'], []],
  [
    'lock-presentation-deadline',
    ['unit/lock_presentation_deadline.cpp'],
    [wayland_server_dep],
    [],
    ['-Wl,--wrap=wl_event_source_timer_update', '-Wl,--wrap=wl_event_loop_add_fd'],
  ],
  [
    'screen-activity-recorder',
    ['unit/screen_activity_recorder.cpp'],
    [andromeda_core_dep],
    [],
    ['-Wl,--wrap=clock_gettime', '-Wl,--wrap=wl_event_source_timer_update'],
  ],
  ['screencast-consent', ['unit/screencast_consent.cpp'], []],
  ['configure-state', ['unit/configure_state.cpp'], []],
  ['placement-state', ['unit/placement_state.cpp'], []],
  ['first-map-launch-receipt', ['unit/first_map_launch_receipt.cpp'], []],
  ['document-open-roster', ['unit/document_open_roster.cpp'], []],
  ['document-peer-registration', ['unit/document_peer_registration.cpp'], [andromeda_core_dep]],
  ['xdg-session-state', ['unit/xdg_session_state.cpp'], [andromeda_core_dep]],
  ['gesture-physics', ['unit/gesture_physics.cpp'], []],
  ['gesture-choice', ['unit/gesture_choice.cpp'], []],
  ['pointer-shake', ['unit/pointer_shake.cpp'], []],
  ['presented-crop', ['unit/presented_crop.cpp'], []],
  ['scene-node', ['unit/scene_node.cpp'], []],
  ['scene-clip', ['unit/scene_clip.cpp'], [wayland_server_dep]],
  ['scene-batch', ['unit/scene_batch.cpp'], [wayland_server_dep]],
  ['damage-ring', ['unit/damage_ring.cpp'], [wayland_server_dep]],
  ['blur-cache-consumers', ['unit/blur_cache_consumers.cpp'], [wayland_server_dep]],
  ['scene-scanout', ['unit/scene_scanout.cpp'], [wayland_server_dep]],
  [
    'syncobj-unmap-release',
    ['unit/syncobj_unmap_release.cpp'],
    [andromeda_core_dep],
    [],
    [
      '-Wl,--wrap=andromedafx_linux_drm_syncobj_release_point',
      '-Wl,--wrap=wlr_drm_syncobj_timeline_ref',
      '-Wl,--wrap=wlr_drm_syncobj_timeline_unref',
      '-Wl,--wrap=wlr_drm_syncobj_timeline_signal',
    ],
  ],
  [
    'queued-unmap',
    ['unit/queued_unmap.cpp', xdg_shell_client_h, xdg_shell_client_c],
    [andromeda_core_dep, wayland_client_dep],
  ],
  [
    'background-effect',
    [
      'unit/background_effect.cpp',
      xdg_shell_client_h,
      xdg_shell_client_c,
      background_effect_client_h,
      background_effect_client_c,
    ],
    [andromeda_core_dep, wayland_client_dep],
  ],
  ['crash-capture', ['unit/crash_capture.cpp'], [], ['-I' + meson.project_source_root()]],
  ['run-record', ['unit/run_record.cpp'], [], ['-I' + meson.project_source_root()]],
  ['stall-watch', ['unit/stall_watch.cpp'], [libsystemd_dep], ['-I' + meson.project_source_root()]],
  ['xwayland-outputs', ['unit/xwayland_outputs.cpp'], [andromeda_core_dep]],
  ['xwayland-xsettings', ['unit/xwayland_xsettings.cpp'], []],
  ['presentation', ['unit/presentation.cpp'], [andromeda_core_dep]],
  ['text-buffer', ['unit/text_buffer.cpp'], [andromeda_core_dep]],
  ['app-icons', ['unit/app_icons.cpp'], [andromeda_core_dep]],
  ['animation', ['unit/animation.cpp'], [andromeda_core_dep]],
  ['grow-motion', ['unit/grow_motion.cpp'], [andromeda_core_dep]],
  ['surface-motion', ['unit/surface_motion.cpp'], [andromeda_core_dep]],
  ['tracker-motion', ['unit/tracker_motion.cpp'], [andromeda_core_dep]],
  ['application-scope', ['unit/application_scope.cpp'], [andromeda_core_dep], [], ['-Wl,--wrap=andromedaCloseRange']],
  ['relay-proxy', ['unit/relay_proxy.cpp'], [andromeda_core_dep]],
  ['shader-source', ['unit/shader_source.cpp'], []],
  ['effects', ['unit/effects.cpp'], []],
  ['effect-selection', ['unit/effect_selection.cpp'], []],
  ['window-opacity-blur', ['unit/window_opacity_blur.cpp'], [andromeda_core_dep]],
  ['glass-mask-copy', ['unit/glass_mask_copy.cpp'], [andromeda_core_dep]],
  ['value-parse', ['unit/value_parse.cpp'], []],
  ['keybind-parse', ['unit/keybind_parse.cpp'], []],
  ['lid-state', ['unit/lid_state.cpp'], []],
  ['hang-watch', ['unit/hang_watch.cpp'], [andromeda_core_dep]],
  ['plain-start', ['unit/plain_start.cpp'], [andromeda_core_dep]],
  ['output-enable-overrides', ['unit/output_enable_overrides.cpp'], []],
  ['modifier-tap', ['unit/modifier_tap.cpp'], []],
  ['key-assist', ['unit/key_assist.cpp'], []],
  ['hover-click', ['unit/hover_click.cpp'], []],
  ['large-text', ['unit/large_text.cpp'], []],
  ['dictation', ['unit/dictation.cpp'], []],
  ['text-typing', ['unit/text_typing.cpp'], []],
  ['screen-reader-rules', ['unit/screen_reader_rules.cpp'], []],
  ['agent-session-state', ['unit/agent_session_state.cpp'], []],
  ['agent-change-map', ['unit/agent_change_map.cpp'], []],
  ['zoom-view', ['unit/zoom_view.cpp'], []],
  ['key-pipeline', ['unit/key_pipeline.cpp'], []],
  ['keyboard-layout', ['unit/keyboard_layout.cpp'], []],
  [
    'event-pacer',
    ['unit/event_pacer.cpp'],
    [andromeda_core_dep],
    [],
    [
      '-Wl,--wrap=wl_event_loop_add_timer',
      '-Wl,--wrap=wl_event_loop_add_idle',
      '-Wl,--wrap=wl_event_source_timer_update',
    ],
  ],
  ['keyboard-leds', ['unit/keyboard_leds.cpp'], [wayland_server_dep]],
  ['keyboard-state', ['unit/keyboard_state.cpp'], [wayland_server_dep]],
  ['input-capture-geometry', ['unit/input_capture_geometry.cpp'], []],
  ['input-capture-permissions', ['unit/input_capture_permissions.cpp'], [andromeda_core_dep]],
  ['layer-shell-permissions', ['unit/layer_shell_permissions.cpp'], [andromeda_core_dep]],
  ['eis-socket', ['unit/eis_socket.cpp'], [andromeda_core_dep, wayland_server_dep]],
  ['surface-layouts', ['unit/surface_layouts.cpp'], []],
  ['shortcuts-inhibit', ['unit/shortcuts_inhibit.cpp'], []],
  ['shortcut-keysym', ['unit/shortcut_keysym.cpp'], []],
  ['mac-edit-chord', ['unit/mac_edit_chord.cpp'], []],
  ['display-layouts', ['unit/display_layouts.cpp'], [andromeda_core_dep]],
  ['auto-rotate', ['unit/auto_rotate.cpp'], [andromeda_core_dep]],
  ['lid-hold', ['unit/lid_hold.cpp'], [andromeda_core_dep]],
  ['global-shortcuts', ['unit/global_shortcuts.cpp'], []],
  ['global-shortcut-store', ['unit/global_shortcut_store.cpp'], [andromeda_core_dep]],
  ['xcursor-matcher', ['unit/xcursor_matcher.cpp'], []],
  ['output-direction', ['unit/output_direction.cpp'], []],
  ['output-identity', ['unit/output_identity.cpp'], []],
  ['mirror-placement', ['unit/mirror_placement.cpp'], [andromeda_core_dep]],
  ['login-pointer', ['unit/login_pointer.cpp'], [andromeda_core_dep]],
  ['held-planes', ['unit/held_planes.cpp'], [andromeda_core_dep]],
  ['output-mode-selection', ['unit/output_mode_selection.cpp'], []],
  ['cursor-plane-pace', ['unit/cursor_plane_pace.cpp'], []],
  ['late-latch', ['unit/late_latch.cpp'], []],
  ['frame-pace', ['unit/frame_pace.cpp'], []],
  ['precise-timer', ['unit/precise_timer.cpp'], [wayland_server_dep]],
  ['output-frame-schedule', ['unit/output_frame_schedule.cpp'], []],
  ['output-direct-scanout', ['unit/output_direct_scanout.cpp'], []],
  ['output-hdr-transition', ['unit/output_hdr_transition.cpp'], []],
  ['output-connector-hdr-state', ['unit/output_connector_hdr_state.cpp'], []],
  ['output-format-sequence', ['unit/output_format_sequence.cpp'], []],
  ['output-gamma-transition', ['unit/output_gamma_transition.cpp'], []],
  ['output-commit-state', ['unit/output_commit_state.cpp'], []],
  ['hdr-metadata', ['unit/hdr_metadata.cpp'], [andromeda_core_dep]],
  ['color-description', ['unit/color_description.cpp'], [andromeda_core_dep]],
  ['hdr-format', ['unit/hdr_format.cpp'], []],
  ['tracked', ['unit/tracked.cpp'], []],
  ['listener', ['unit/listener.cpp'], [wayland_server_dep]],
  ['sdr-format', ['unit/sdr_format.cpp'], []],
  ['layout-struts', ['unit/layout_struts.cpp'], []],
  ['layout-motion', ['unit/layout_motion.cpp'], []],
  ['scrolling-layout', ['unit/scrolling_layout.cpp'], []],
  ['dwindle-layout', ['unit/dwindle_layout.cpp'], []],
  ['master-layout', ['unit/master_layout.cpp'], []],
  ['tile-slot', ['unit/tile_slot.cpp'], []],
  ['floating-layout', ['unit/floating_layout.cpp'], []],
  ['tabbed-layout', ['unit/tabbed_layout.cpp'], []],
  ['border-ring', ['unit/border_ring.cpp'], []],
  ['glass-adapt', ['unit/glass_adapt.cpp'], []],
  ['glass-role', ['unit/glass_role.cpp'], []],
  ['role-inks', ['unit/role_inks.cpp'], [andromeda_core_dep]],
  ['rounded-glass-coverage', ['unit/rounded_glass_coverage.cpp'], []],
  ['effect-draw', ['unit/effect_draw.cpp'], []],
  ['ssd-frame-geometry', ['unit/ssd_frame_geometry.cpp'], []],
  ['floating', ['unit/floating.cpp'], []],
  ['launch-origin', ['unit/launch_origin.cpp'], []],
  ['client-maximize-gate', ['unit/client_maximize_gate.cpp'], []],
  ['float-return', ['unit/float_return.cpp'], []],
  ['opening-rules', ['unit/opening_rules.cpp'], []],
  ['snap', ['unit/snap.cpp'], []],
  ['drag-physics', ['unit/drag_physics.cpp'], []],
  ['preset-cycle', ['unit/preset_cycle.cpp'], []],
  ['maximize', ['unit/maximize.cpp'], []],
  ['deferred-unfullscreen', ['unit/deferred_unfullscreen.cpp'], []],
  ['config-section', ['unit/config_section.cpp'], []],
  ['config-change', ['unit/config_change.cpp'], []],
  ['settings-commits', ['unit/settings_commits.cpp'], []],
  [
    'config-schema',
    ['unit/config_schema.cpp'],
    [andromeda_core_dep],
    ['-DANDROMEDA_SETTINGS_SCOPES="' + meson.project_source_root() / 'protocols/settings-scopes.toml' + '"'],
  ],
  [
    'config-load',
    ['unit/config_load.cpp'],
    [andromeda_core_dep],
    [
      '-DANDROMEDA_EXAMPLE_CONFIG="' + meson.project_source_root() / 'examples/config.toml' + '"',
      '-DANDROMEDA_SOURCE_ROOT="' + meson.project_source_root() + '"',
    ],
  ],
  ['allocator-policy', ['unit/allocator_policy.cpp'], []],
  ['drm-policy', ['unit/drm_policy.cpp'], []],
  ['config-watcher', ['unit/config_watcher.cpp'], [andromeda_core_dep]],
  ['managed-settings', ['unit/managed_settings.cpp'], [andromeda_core_dep]],
  ['window-rule-settings', ['unit/window_rule_settings.cpp'], [andromeda_core_dep]],
  ['action-registry', ['unit/action_registry.cpp'], [andromeda_core_dep]],
  ['ipc-commands', ['unit/ipc_commands.cpp'], [andromeda_core_dep]],
  ['ipc-channel', ['unit/ipc_channel.cpp'], []],
  ['json-text', ['unit/json_text.cpp'], []],
  ['file-text', ['unit/file_text.cpp'], [], ['-I' + meson.project_source_root()]],
  ['config-resolve', ['unit/config_resolve.cpp'], []],
  # Reads docs/user/actions.md from the source tree: the doc's tables are generated from the same spec strings the CLI
  # prints, so the compiled table and the page cannot drift apart unnoticed.
  [
    'docs-actions',
    ['unit/docs_actions.cpp'],
    [],
    ['-DANDROMEDA_DOCS_ACTIONS_MD="' + meson.project_source_root() / 'docs/user/actions.md' + '"'],
  ],
]

if native_drm_policy_supported
  # Meson enables 64-bit file offsets; glibc redirects stat to stat64.
  stat_symbol = is_glibc ? 'stat64' : 'stat'
  unit_tests += [
    ['backend-manager', ['unit/backend_manager.cpp'], [andromeda_core_dep], [], ['-Wl,--wrap=' + stat_symbol]],
  ]
endif

# Without lcms2 no profile loads; from 2.16 on it gives a profile's name as UTF-8.
unit_lcms2_dep = dependency('lcms2', required: false)
if unit_lcms2_dep.found()
  unit_tests += [[
    'color-profile', ['unit/color_profile.cpp'], [andromeda_core_dep],
    ['-DLCMS_NAMES_ARE_UTF8=@0@'.format(unit_lcms2_dep.version().version_compare('>=2.16').to_int())],
  ]]
endif

unit_test_targets = []
foreach unit_test : unit_tests
  # Optional compile and link args for tests needing paths, flags, or device I/O wrappers.
  unit_test_args = unit_test.length() > 3 ? unit_test[3] : []
  unit_test_link_args = unit_test.length() > 4 ? unit_test[4] : []
  test_exe = executable(
    unit_test[0] + '-test',
    unit_test[1],
    include_directories: include_directories('unit'),
    dependencies: [andromeda_pure_dep] + unit_test[2],
    cpp_args: unit_test_args,
    link_args: unit_test_link_args,
  )
  unit_test_targets += test_exe
  # Config-load also validates the packaged example, including out-of-tree builds.
  test(unit_test[0], test_exe, workdir: meson.project_source_root())
endforeach

# The token generator's GTK, Qt and fcitx5 emitters against golden files (protocol/tests).
test(
  'design-tokens-golden',
  find_program('python3'),
  args: [files('../protocols/design-tokens-tests/test_gen_design_tokens.py')],
)

test(
  'validate-config',
  find_program('validate_config.sh'),
  args: [andromeda],
)

test(
  'cli-debug',
  find_program('python3'),
  args: [files('cli_debug.py'), andromeda],
)

dbus_run_session = find_program('dbus-run-session', required: false)
if libsystemd_dep.found() and dbus_run_session.found()
  test(
    'cli-update',
    dbus_run_session,
    args: ['--', find_program('python3'), files('cli_update_bus.py'), andromeda],
  )
  sleep_watch_child = executable(
    'sleep-watch-child',
    'unit/sleep_watch_child.cpp',
    dependencies: [andromeda_core_dep],
  )
  test(
    'sleep-watch',
    dbus_run_session,
    args: ['--', find_program('python3'), files('sleep_watch_bus.py'), sleep_watch_child],
  )
endif

# Harness helper, not a unit test: drives virtual pointer and modifier input against a running compositor. The headless backend has no input devices, so protocol
# input is the only way to exercise pointer hit-testing and grabs.
pointer_client = executable(
  'pointer-client',
  [
    'harness/clients/pointer_client.cpp',
    virtual_pointer_client_h,
    virtual_pointer_client_c,
    virtual_keyboard_client_h,
    virtual_keyboard_client_c,
  ],
  dependencies: [wayland_client_dep, xkbcommon_dep],
)

pointer_modifiers_client = executable(
  'pointer-modifiers-client',
  [
    'harness/clients/pointer_modifiers_client.cpp',
    input_method_client_h, input_method_client_c,
    ext_session_lock_client_h, ext_session_lock_client_c,
    virtual_pointer_client_h, virtual_pointer_client_c,
    virtual_keyboard_client_h, virtual_keyboard_client_c,
    layer_shell_client_h, layer_shell_client_c, xdg_shell_client_c,
  ],
  dependencies: [wayland_client_dep, xkbcommon_dep],
)

# Harness helper that checks deferred virtual-keyboard keymaps as seen by regular wl_keyboard clients.
keyboard_keymap_client = executable(
  'keyboard-keymap-client',
  [
    'harness/clients/keyboard_keymap_client.cpp',
    virtual_keyboard_client_h,
    virtual_keyboard_client_c,
  ],
  dependencies: [wayland_client_dep, xkbcommon_dep],
)

# Harness helper that reproduces the keyboard ownership of a real input method.
input_method_client = executable(
  'input-method-client',
  [
    'harness/clients/input_method_client.cpp',
    input_method_client_h,
    input_method_client_c,
    virtual_keyboard_client_h,
    virtual_keyboard_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that owns a mapped surface and initiates a data-device drag.
drag_client = executable(
  'drag-client',
  [
    'harness/clients/drag_client.cpp',
    toplevel_drag_client_h, toplevel_drag_c,
    layer_shell_client_h, layer_shell_client_c,
    xdg_shell_client_h, xdg_shell_client_c,
    xdg_activation_client_h, xdg_activation_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Staging protocols the surface-protocols and layer clients speak.
staging_client_sources = []
foreach name : [
  'single-pixel-buffer',
  'alpha-modifier',
  'xdg-dialog',
  'xdg-toplevel-icon',
  'xdg-system-bell',
  'fifo',
  'commit-timing',
  'xdg-toplevel-drag',
]
  xml = wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging' / name / name + '-v1.xml'
  staging_client_sources += custom_target(
    name + '-v1-client-protocol.h',
    input: xml,
    output: name + '-v1-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
  )
  staging_client_sources += custom_target(
    name + '-v1-client-protocol.c',
    input: xml,
    output: name + '-v1-client-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
  )
endforeach

# Speaks the protocol to the manager, so it comes after the client sources.
fifo_test = executable(
  'fifo-test',
  ['unit/fifo.cpp', staging_client_sources],
  include_directories: include_directories('unit'),
  dependencies: [andromeda_pure_dep, andromeda_core_dep, wayland_client_dep],
)
unit_test_targets += fifo_test
test('fifo', fifo_test, workdir: meson.project_source_root())

commit_timing_test = executable(
  'commit-timing-test',
  ['unit/commit_timing.cpp', staging_client_sources],
  include_directories: include_directories('unit'),
  dependencies: [andromeda_pure_dep, andromeda_core_dep, wayland_client_dep],
)
unit_test_targets += commit_timing_test
test('commit-timing', commit_timing_test, workdir: meson.project_source_root())

# Harness helper that reserves an exclusive zone on a named output. Output
# restoration checks use it to reproduce a panel returning after windows do.
layer_client = executable(
  'layer-client',
  [
    'harness/clients/layer_client.cpp',
    layer_shell_client_h,
    layer_shell_client_c,
    xdg_shell_client_h,
    xdg_shell_client_c,
    background_effect_client_h,
    background_effect_client_c,
    dsk_surface_client_h,
    dsk_surface_client_c,
    xdg_activation_client_h,
    xdg_activation_client_c,
  ] + staging_client_sources,
  dependencies: [wayland_client_dep],
)

# Harness helper that checks whether a Wayland global is visible to a newly
# connected client.
global_client = executable(
  'global-client',
  [
    'harness/clients/global_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    xdg_decoration_client_h,
    xdg_decoration_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that sets the regular clipboard through the legacy data-control
# protocol and receives it through the standardized replacement.
data_control_client = executable(
  'data-control-client',
  [
    'harness/clients/data_control_client.cpp',
    wlr_data_control_client_h,
    wlr_data_control_client_c,
    ext_data_control_client_h,
    ext_data_control_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that holds data-control devices on both protocols and reports what the compositor shows them as the
# keyboard focus moves between clients (the clipboard gate).
data_control_gate_client = executable(
  'data-control-gate-client',
  [
    'harness/clients/data_control_gate_client.cpp',
    desktop_client_h,
    desktop_server_c,
    layer_shell_client_c,
    xdg_shell_client_c,
    wlr_data_control_client_h,
    wlr_data_control_client_c,
    ext_data_control_client_h,
    ext_data_control_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that reports the active workspace through ext-workspace-v1.
workspace_client = executable(
  'workspace-client',
  ['harness/clients/workspace_client.cpp', ext_workspace_client_h, ext_workspace_client_c],
  dependencies: [wayland_client_dep],
)

# Harness helper that checks the output membership advertised for a foreign
# toplevel, including while its workspace is inactive.
foreign_toplevel_client = executable(
  'foreign-toplevel-client',
  [
    'harness/clients/foreign_toplevel_client.cpp',
    foreign_toplevel_client_h,
    foreign_toplevel_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that requests an activation token with an app id hint (a launch) and prints it.
activation_token_client = executable(
  'activation-token-client',
  [
    'harness/clients/activation_token_client.cpp',
    xdg_activation_client_h,
    xdg_activation_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that unmaps its toplevel on a close request without destroying
# it, so the compositor keeps the View registered but unmapped.
unmap_client = executable(
  'unmap-client',
  [
    'harness/clients/unmap_client.cpp',
    dsk_surface_client_h,
    dsk_surface_client_c,
    xdg_shell_client_h,
    xdg_shell_client_c,
    xdg_activation_client_h,
    xdg_activation_client_c,
    xdg_toplevel_tag_client_h,
    xdg_toplevel_tag_client_c,
    xdg_dialog_client_h,
    xdg_dialog_client_c,
    xdg_foreign_client_h,
    xdg_foreign_client_c,
    content_type_client_h,
    content_type_client_c,
    color_management_client_h,
    color_management_client_c,
    tearing_control_client_h,
    tearing_control_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that creates a grabbed XDG popup and reports its dismissal.
popup_client = executable(
  'popup-client',
  ['harness/clients/popup_client.cpp', xdg_shell_client_h, xdg_shell_client_c],
  dependencies: [wayland_client_dep],
)

# Harness helper that names an unplaced or gone popup as the parent of another.
popup_parent_client = executable(
  'popup-parent-client',
  ['harness/clients/popup_parent_client.cpp', xdg_shell_client_h, xdg_shell_client_c],
  dependencies: [wayland_client_dep],
)

# Harness helper whose whole content is drawn by a full-window desynchronized
# wl_subsurface, the way Firefox presents its chrome and web content.
subsurface_client = executable(
  'subsurface-client',
  [
    'harness/clients/subsurface_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    dsk_surface_client_h,
    dsk_surface_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that queues three buffers on a synchronized subsurface before its parent commits.
sync_subsurface_client = executable(
  'sync-subsurface-client',
  ['harness/clients/sync_subsurface_client.cpp', xdg_shell_client_h, xdg_shell_client_c],
  dependencies: [wayland_client_dep],
)

# Harness helper that renders one buffer at the preferred fractional scale and
# publishes its logical size through wp_viewporter, the way a fractional-scale
# aware toolkit does.
fractional_client = executable(
  'fractional-client',
  [
    'harness/clients/fractional_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    viewporter_client_h,
    viewporter_client_c,
    fractional_scale_client_h,
    fractional_scale_client_c,
    legacy_decoration_client_h,
    legacy_decoration_client_c,
    xdg_decoration_client_h,
    xdg_decoration_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that maps one explicitly synchronized dmabuf, unmaps it, and
# waits for the compositor to signal the buffer's release point.
syncobj_client = executable(
  'syncobj-client',
  [
    'harness/clients/syncobj_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    linux_dmabuf_client_h,
    linux_dmabuf_client_c,
    linux_drm_syncobj_client_h,
    linux_drm_syncobj_client_c,
  ],
  dependencies: [wayland_client_dep, libdrm_dep, dependency('gbm')],
)

# Harness helper that draws like a fullscreen game and reports how old its frames are when the display shows them.
presentation_time_xml = wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'stable/presentation-time/presentation-time.xml'
game_client = executable(
  'game-client',
  [
    'harness/clients/game_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    linux_dmabuf_client_h,
    linux_dmabuf_client_c,
    custom_target(
      'presentation-time-client-protocol.h',
      input: presentation_time_xml,
      output: 'presentation-time-client-protocol.h',
      command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
    ),
    custom_target(
      'presentation-time-client-protocol.c',
      input: presentation_time_xml,
      output: 'presentation-time-client-protocol.c',
      command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
    ),
  ],
  dependencies: [wayland_client_dep, libdrm_dep],
)

# Harness helper that keeps an idle inhibitor attached to a mapped toplevel and
# reports when the compositor starts honoring its idle notification.
background_client = executable(
  'background-client',
  [
    'harness/clients/background_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    content_type_client_h,
    content_type_client_c,
    dsk_surface_client_h,
    dsk_surface_client_c,
  ],
  dependencies: [wayland_client_dep],
)

surface_protocols_client = executable(
  'surface-protocols-client',
  [
    'harness/clients/surface_protocols_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    viewporter_client_h,
    viewporter_client_c,
    dsk_app_menu_client_h,
    dsk_app_menu_client_c,
  ] + staging_client_sources,
  dependencies: [wayland_client_dep],
)

# Harness helper for xdg-session-management-v1: maps a toplevel in a new or a restored session and prints the events.
xdg_session_client = executable(
  'xdg-session-client',
  [
    'harness/clients/xdg_session_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    xdg_session_client_h,
    xdg_session_c,
  ],
  dependencies: [wayland_client_dep],
)

idle_inhibit_client = executable(
  'idle-inhibit-client',
  [
    'harness/clients/idle_inhibit_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    idle_inhibit_client_h,
    idle_inhibit_client_c,
    ext_idle_notify_client_h,
    ext_idle_notify_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that locks the session through ext-session-lock and unlocks it
# on demand, so checks can compare compositor state across a real lock cycle.
lock_client = executable(
  'lock-client',
  [
    'harness/clients/lock_client.cpp',
    dsk_surface_client_h,
    dsk_surface_client_c,
    ext_session_lock_client_h,
    ext_session_lock_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness wrapper that runs another Wayland client through a committed
# security-context listener.
security_context_client = executable(
  'security-context-client',
  [
    'harness/clients/security_context_client.cpp',
    security_context_client_h,
    security_context_client_c,
  ],
  dependencies: [wayland_client_dep],
)

color_feedback_client = executable(
  'color-feedback-client',
  [
    'harness/clients/color_feedback_client.cpp',
    xdg_shell_client_h,
    xdg_shell_client_c,
    color_management_client_h,
    color_management_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that logs the seat input events a window receives, for input state checks.
seat_log_sources = [
  'harness/clients/seat_log_client.cpp',
  constraint_client_protocols,
  xdg_shell_client_h,
  xdg_shell_client_c,
  xdg_foreign_client_h,
  xdg_foreign_client_c,
  keyboard_shortcuts_inhibit_client_h,
  keyboard_shortcuts_inhibit_client_c,
  text_input_client_h,
  text_input_client_c,
]
seat_log_client = executable(
  'seat-log-client',
  seat_log_sources,
  dependencies: [wayland_client_dep, xkbcommon_dep],
)
# The same client with a Chromium's marks in its program file, for input/chromium_finger_scroll.
chromium_log_client = executable(
  'chromium-log-client',
  [seat_log_sources, 'harness/clients/chromium_stand_in.cpp'],
  dependencies: [wayland_client_dep, xkbcommon_dep],
)

# Harness helper that maps an X11 window, logs its keyboard events, and
# reports the X input focus together with the root active-window property.
xwayland_focus_client = executable(
  'xwayland-focus-client',
  ['harness/clients/xwayland_focus_client.cpp'],
  dependencies: [xcb_dep],
)

# Logs the X screen and window sizes an X11 program sees, for games on scaled outputs (tests/e2e/game_resolution.sh).
xwayland_size_client = executable(
  'xwayland-size-client',
  ['harness/clients/xwayland_size_client.cpp'],
  dependencies: [xcb_dep],
)

# An idle X11 client for controlled first-buffer and association ordering.
xwayland_association_client = executable(
  'xwayland-association-client',
  ['harness/clients/xwayland_association_client.cpp'],
  dependencies: [xcb_dep],
)

xwayland_dialog_client = executable(
  'xwayland-dialog-client',
  ['harness/clients/xwayland_dialog_client.cpp'],
  dependencies: [xcb_dep],
)

xwayland_popup_client = executable(
  'xwayland-popup-client',
  ['harness/clients/xwayland_popup_client.cpp'],
  dependencies: [xcb_dep],
)

xwayland_input_client = executable(
  'xwayland-input-client',
  ['harness/clients/xwayland_input_client.cpp'],
  dependencies: [xcb_dep, dependency('xcb-xtest')],
)

ei_peer_client = executable(
  'ei-peer-client',
  ['harness/clients/ei_peer_client.cpp'],
  dependencies: [dependency('libei-1.0', version: '>=1.3')],
)

# Eager X11 selection reader and owner for clipboard focus transitions.
xwayland_selection_client = executable(
  'xwayland-selection-client',
  ['harness/clients/xwayland_selection_client.cpp'],
  dependencies: [xcb_dep, dependency('xcb-xfixes')],
)

# ARGB windows whose bounding and input shapes change independently.
xwayland_shape_client = executable(
  'xwayland-shape-client',
  ['harness/clients/xwayland_shape_client.cpp'],
  dependencies: [xcb_dep, xcb_shape_dep],
)

# Harness pair that proves only Xwayland-owned theme cursor surfaces are
# promoted to compositor Xcursors. The X11 fixture also supplies an unmatched
# custom cursor, while the native fixture supplies matching theme pixels as an
# ownership control.
xwayland_cursor_client = executable(
  'xwayland-cursor-client',
  ['harness/clients/xwayland_cursor_client.cpp'],
  dependencies: [xcb_dep, xcb_render_dep, wlroots_dep],
)

# Reads the XSETTINGS manager's selection and settings property on DISPLAY.
xsettings_client = executable(
  'xsettings-client',
  ['harness/clients/xsettings_client.cpp'],
  dependencies: [xcb_dep],
)

wayland_cursor_client = executable(
  'wayland-cursor-client',
  ['harness/clients/wayland_cursor_client.cpp', xdg_shell_client_h, xdg_shell_client_c],
  dependencies: [wayland_client_dep, wlroots_dep],
)

# Harness helper that sends complete test or apply transactions through
# wlr-output-management, including logical output disable and re-enable.
output_management_client = executable(
  'output-management-client',
  [
    'harness/clients/output_management_client.cpp',
    output_mgmt_client_h,
    output_mgmt_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that sets an output's power through wlr-output-power-management and prints the reported mode.
output_power_client = executable(
  'output-power-client',
  [
    'harness/clients/output_power_client.cpp',
    output_power_client_h,
    output_power_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that drives dsk_output_manager_v1: prints mirror state and requests or clears mirrors.
desktop_client = executable(
  'desktop-client',
  [
    'harness/clients/desktop_client.cpp',
    desktop_client_h,
    desktop_server_c,
    layer_shell_client_h,
    layer_shell_client_c,
    xdg_shell_client_h,
    xdg_shell_client_c,
  ],
  dependencies: [wayland_client_dep],
)

# Harness helper that counts, bounds, and samples screenshot pixels for checks.
pixel_probe = executable(
  'pixel-probe',
  ['harness/clients/pixel_probe.cpp'],
  dependencies: [cairo_dep],
  # Checks call it for every captured frame; a debug build of the per-pixel loop would cost more than the capture.
  override_options: ['optimization=2'],
)

# Harness helper that captures one output through ext-image-copy-capture and reports every delivered frame;
# --cursor also asks for cursor metadata, which is what the compositor gates capture pacing on. --window ID captures
# a window instead, the way a portal window cast does; --thumbnail WxH captures it through
# andromeda_toplevel_thumbnail_manager_v1, and --save writes each frame as a PNG.
capture_client = executable(
  'capture-client',
  [
    'harness/clients/capture_client.cpp',
    ext_image_capture_source_client_h,
    ext_image_capture_source_client_c,
    ext_image_copy_capture_client_h,
    ext_image_copy_capture_client_c,
    ext_foreign_toplevel_list_client_h,
    ext_foreign_toplevel_list_client_c,
    linux_dmabuf_client_h,
    linux_dmabuf_client_c,
    toplevel_thumbnail_client_h,
    toplevel_thumbnail_protocol_c,
  ],
  dependencies: [wayland_client_dep, libdrm_dep, dependency('gbm'), cairo_dep],
)

# Harness helper that takes dsk_still_v1 captures and writes their buffers as PNGs.
still_client = executable(
  'still-client',
  [
    'harness/clients/still_client.cpp',
    desktop_client_h, desktop_server_c,
    layer_shell_client_h, layer_shell_client_c,
    xdg_shell_client_c,
    linux_dmabuf_client_h, linux_dmabuf_client_c,
    background_effect_client_h, background_effect_client_c,
  ],
  dependencies: [wayland_client_dep, libdrm_dep, dependency('gbm'), cairo_dep],
)

# Uses real backend devices in an isolated compositor to verify physical consent.
input_capture_compositor = executable(
  'input-capture-compositor',
  ['harness/clients/input_capture_compositor.cpp'],
  dependencies: [andromeda_core_dep],
)
input_capture_client = executable(
  'input-capture-client',
  ['harness/clients/input_capture_client.cpp', input_capture_client_h, input_capture_protocol_c],
  dependencies: [wayland_client_dep, dependency('libei-1.0', version: '>=1.3')],
)
remote_input_client = executable(
  'remote-input-client',
  ['harness/clients/remote_input_client.cpp', remote_input_client_h, remote_input_protocol_c],
  dependencies: [wayland_client_dep, dependency('libei-1.0', version: '>=1.3')],
)

harness_client_targets = [
  input_capture_compositor,
  input_capture_client,
  remote_input_client,
  color_feedback_client,
  pixel_probe,
  capture_client,
  still_client,
  pointer_client,
  pointer_modifiers_client,
  keyboard_keymap_client,
  input_method_client,
  drag_client,
  layer_client,
  global_client,
  data_control_client,
  data_control_gate_client,
  workspace_client,
  foreign_toplevel_client,
  activation_token_client,
  unmap_client,
  popup_client,
  popup_parent_client,
  subsurface_client,
  sync_subsurface_client,
  fractional_client,
  syncobj_client,
  game_client,
  idle_inhibit_client,
  xdg_session_client,
  background_client,
  surface_protocols_client,
  lock_client,
  security_context_client,
  seat_log_client,
  chromium_log_client,
  xwayland_focus_client,
  xwayland_association_client,
  xwayland_dialog_client,
  xwayland_popup_client,
  xwayland_input_client,
  ei_peer_client,
  xwayland_selection_client,
  xwayland_shape_client,
  xwayland_cursor_client,
  xsettings_client,
  wayland_cursor_client,
  output_management_client,
  output_power_client,
  desktop_client,
]
