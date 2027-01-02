project('noctalia', ['c', 'cpp'],
  version: files('VERSION'),
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'cpp_extensions=false',
    'warning_level=0',   # applied selectively to our target; avoids noise in vendored code
    'b_ndebug=if-release',
  ],
)

cc  = meson.get_compiler('c')
cpp = meson.get_compiler('cpp')


# Clang requires an opt-in flag to properly use experimental C++ libraries.
# GCC/libstdc++ doesn't need this since these libraries are unconditionally
# exposed.
is_libcxx = cpp.get_define('_LIBCPP_VERSION', prefix: '#include <version>' ) != ''
if is_libcxx
  add_project_arguments('-fexperimental-library', language: 'cpp')
  add_project_link_arguments('-lc++experimental', language: 'cpp')
endif

# Sanitizers are enabled via meson's built-in -Db_sanitize=address,undefined.
# lsan_suppressions.cpp is only needed when address sanitizer is active.
sanitize = get_option('b_sanitize') != 'none'

# Hardened standard-library assertions in debug builds only. A std::clamp(v, lo, hi)
# with hi < lo aborts here (distro packagers enable this in release, so users see
# the same abort), surfacing inverted-bound bugs loudly during development so they
# can be routed through util::clampOrdered. Release stays unhardened on purpose: a
# not-yet-converted raw std::clamp there should degrade to a wrong-but-non-fatal
# value rather than abort a user's session (converted sites log and return lo via
# clampOrdered). The cost is a few precondition branches (not the heavy _GLIBCXX_DEBUG).
if get_option('buildtype') != 'release'
  if is_libcxx
    add_project_arguments('-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE', language: 'cpp')
  else
    add_project_arguments('-D_GLIBCXX_ASSERTIONS', language: 'cpp')
  endif
endif

# Auto mode defines tests for unsanitized debug builds. `just build` targets
# only the shell executable, while `just test` builds and runs the test targets.
tests_opt = get_option('tests')
build_tests = tests_opt.enabled() or (tests_opt.auto() and get_option('buildtype') == 'debug' and not sanitize)

# ── Release-only optimizations ────────────────────────────────────────────────
if get_option('buildtype') in ['release', 'plain']
  add_project_arguments(
    '-ffunction-sections', '-fdata-sections',
    language: ['c', 'cpp'],
  )
  add_project_link_arguments(
    '-Wl,--gc-sections', '-Wl,--as-needed',
    language: ['c', 'cpp'],
  )
endif

if get_option('native_optimizations')
  add_project_arguments('-march=native', '-mtune=native', language: ['c', 'cpp'])
endif

# ── Dependencies ──────────────────────────────────────────────────────────────
sdbus_cpp_dep       = dependency('sdbus-c++')
wayland_client_dep  = dependency('wayland-client')
wayland_protos_dep  = dependency('wayland-protocols')
#egl_dep             = dependency('egl')
#glesv2_dep          = dependency('glesv2')
wayland_egl_dep     = dependency('wayland-egl')
freetype2_dep       = dependency('freetype2')
fontconfig_dep      = dependency('fontconfig')
cairo_dep           = dependency('cairo')
cairo_ft_dep        = dependency('cairo-ft')
pango_dep           = dependency('pango', version: '>=1.50')
pangocairo_dep      = dependency('pangocairo')
pangoft2_dep        = dependency('pangoft2')
harfbuzz_dep        = dependency('harfbuzz')
librsvg_dep         = dependency('librsvg-2.0')
xkbcommon_dep       = dependency('xkbcommon')
glib_dep            = dependency('glib-2.0')
gobject_dep         = dependency('gobject-2.0')
gio_dep             = dependency('gio-2.0')
gstreamer_dep       = dependency('gstreamer-1.0')
gstreamer_app_dep   = dependency('gstreamer-app-1.0')
gstreamer_video_dep = dependency('gstreamer-video-1.0')
gstreamer_allocators_dep = dependency('gstreamer-allocators-1.0')
libcrypto_dep       = dependency('libcrypto', version: '>=3.0')
libsodium_dep       = dependency('libsodium', version: '>=1.0.18')
libxcrypt_dep       = dependency('libxcrypt')
# PipeWire/SPA headers use GCC extensions that trigger -Wpedantic/-Wconversion;
# mark as system so the compiler suppresses those warnings.
pipewire_dep        = dependency('libpipewire-0.3', include_type: 'system')
wireplumber_dep     = dependency('wireplumber-0.5', include_type: 'system')
curl_dep            = dependency('libcurl')
libxml2_dep         = dependency('libxml-2.0')
md4c_dep            = dependency('md4c')
nlohmann_dep        = dependency('nlohmann_json')
tomlplusplus_dep    = dependency('tomlplusplus')
libical_dep         = dependency('libical')
qrencode_dep        = dependency('libqrencode')
dl_dep              = cpp.find_library('dl', required: false)

jemalloc_option = get_option('jemalloc')
is_glibc = cpp.get_define('__GLIBC__', prefix: '#include <features.h>') != ''
jemalloc_deps = []
jemalloc_cpp_args = []

if jemalloc_option.enabled() and not is_glibc
  error('jemalloc support requires glibc')
endif

# Not under sanitizers: the launcher preloads jemalloc, and ASan must come first in the initial library list.
if is_glibc and not sanitize
  jemalloc_dep = dependency('jemalloc', required: jemalloc_option)
  if jemalloc_dep.found()
    jemalloc_deps += [jemalloc_dep]
    jemalloc_cpp_args += [
      '-DNOCTALIA_USE_JEMALLOC=1',
      '-DNOCTALIA_JEMALLOC_PATH="' + (jemalloc_dep.get_variable(pkgconfig: 'libdir', default_value: '/usr/lib') / 'libjemalloc.so.2') + '"',
    ]
  endif
endif

egl_dep = dependency('egl', required: false)
gles2_dep = dependency('glesv2', required: false)


if not egl_dep.found()
  egl_dep = dependency('wayland-egl', required: false)
endif

if not egl_dep.found()
  egl_dep = dependency('epoxy')
endif

if not gles2_dep.found()
  gles2_dep = dependency('epoxy')
endif


# ── andromeda-ui: the toolkit (ui, render, wayland) shared with the greeter ────────────────────────
_desk_ui_sp = subproject('andromeda-ui', default_options: ['install_toolkit_themes=true'])
desk_ui_dep = _desk_ui_sp.get_variable('desk_ui_dep')
_assets_dir = _desk_ui_sp.get_variable('desk_ui_assets_dir')

# ── andromeda-services: D-Bus clients shared with the greeter and apps (M7) ───────────────────────────
_desk_system = subproject('andromeda-services', default_options: ['calculator=enabled'])
desk_system_dep = _desk_system.get_variable('desk_system_dep')
noctalia_calc_module = _desk_system.get_variable('noctalia_calc_module')

# ── Vendored: Material Color Utilities (Google) ───────────────────────────────
# Upstream uses #include "cpp/..." prefixes, so the include root is the
# material_color_utilities/ dir itself. Built as a quiet static library.
_mcu_sources = files(
  'third_party/material_color_utilities/cpp/blend/blend.cc',
  'third_party/material_color_utilities/cpp/cam/cam.cc',
  'third_party/material_color_utilities/cpp/cam/hct.cc',
  'third_party/material_color_utilities/cpp/cam/hct_solver.cc',
  'third_party/material_color_utilities/cpp/cam/viewing_conditions.cc',
  'third_party/material_color_utilities/cpp/contrast/contrast.cc',
  'third_party/material_color_utilities/cpp/dislike/dislike.cc',
  'third_party/material_color_utilities/cpp/dynamiccolor/dynamic_color.cc',
  'third_party/material_color_utilities/cpp/dynamiccolor/dynamic_scheme.cc',
  'third_party/material_color_utilities/cpp/dynamiccolor/material_dynamic_colors.cc',
  'third_party/material_color_utilities/cpp/palettes/tones.cc',
  'third_party/material_color_utilities/cpp/quantize/celebi.cc',
  'third_party/material_color_utilities/cpp/quantize/lab.cc',
  'third_party/material_color_utilities/cpp/quantize/wsmeans.cc',
  'third_party/material_color_utilities/cpp/quantize/wu.cc',
  'third_party/material_color_utilities/cpp/scheme/scheme_content.cc',
  'third_party/material_color_utilities/cpp/scheme/scheme_expressive.cc',
  'third_party/material_color_utilities/cpp/scheme/scheme_fidelity.cc',
  'third_party/material_color_utilities/cpp/scheme/scheme_fruit_salad.cc',
  'third_party/material_color_utilities/cpp/scheme/scheme_monochrome.cc',
  'third_party/material_color_utilities/cpp/scheme/scheme_neutral.cc',
  'third_party/material_color_utilities/cpp/scheme/scheme_rainbow.cc',
  'third_party/material_color_utilities/cpp/scheme/scheme_tonal_spot.cc',
  'third_party/material_color_utilities/cpp/scheme/scheme_vibrant.cc',
  'third_party/material_color_utilities/cpp/score/score.cc',
  'third_party/material_color_utilities/cpp/temperature/temperature_cache.cc',
  'third_party/material_color_utilities/cpp/utils/utils.cc',
)
_mcu_lib = static_library('material_color_utilities',
  _mcu_sources,
  include_directories: include_directories('third_party/material_color_utilities', is_system: true),
  cpp_args: ['-Wno-pedantic', '-Wno-conversion', '-Wno-shadow', '-Wno-unused-parameter'],
  override_options: ['warning_level=0'],
)
mcu_dep = declare_dependency(
  link_whole: _mcu_lib,
  include_directories: include_directories('third_party/material_color_utilities', is_system: true),
)

# ── System: stb_image_resize2 and stb_image_write (header-only) ─────────────────────────────────
if not cc.has_header('stb/stb_image_resize2.h')
  error('stb/stb_image_resize2.h not found')
endif
if not cc.has_header('stb/stb_image_write.h')
  error('stb/stb_image_write.h not found')
endif

# ── System: libwebp (WebP decode; thumbnail and screenshot encode; demux for animations) ─
libwebp_dep       = dependency('libwebp', required: true)
libwebpdemux_dep  = dependency('libwebpdemux', required: true)

# ── System: libjxl (JPEG XL decode and screenshot encode) ─────────────────────
libjxl_dep          = dependency('libjxl', required: true)
libjxl_threads_dep  = dependency('libjxl_threads', required: true)

# ── System: libsndfile (sound effect decoding) ───────────────────────────────
sndfile_dep = dependency('sndfile', required: true)

# ── Vendored: Luau (Roblox's Lua fork) ────────────────────────────────────────
# Built as a quiet static library; only VM + Compiler + Bytecode + Ast + Common are vendored.
_luau_sources = files(
  'third_party/luau/Common/src/BytecodeWire.cpp',
  'third_party/luau/Common/src/StringUtils.cpp',
  'third_party/luau/Common/src/TimeTrace.cpp',
  'third_party/luau/Ast/src/Allocator.cpp',
  'third_party/luau/Ast/src/Ast.cpp',
  'third_party/luau/Ast/src/Confusables.cpp',
  'third_party/luau/Ast/src/Cst.cpp',
  'third_party/luau/Ast/src/Lexer.cpp',
  'third_party/luau/Ast/src/Location.cpp',
  'third_party/luau/Ast/src/Parser.cpp',
  'third_party/luau/Ast/src/PrettyPrinter.cpp',
  'third_party/luau/Bytecode/src/BytecodeBuilder.cpp',
  'third_party/luau/Bytecode/src/BytecodeGraph.cpp',
  'third_party/luau/Compiler/src/BuiltinFolding.cpp',
  'third_party/luau/Compiler/src/Builtins.cpp',
  'third_party/luau/Compiler/src/Compiler.cpp',
  'third_party/luau/Compiler/src/ConstantFolding.cpp',
  'third_party/luau/Compiler/src/CostModel.cpp',
  'third_party/luau/Compiler/src/lcode.cpp',
  'third_party/luau/Compiler/src/TableShape.cpp',
  'third_party/luau/Compiler/src/Types.cpp',
  'third_party/luau/Compiler/src/ValueTracking.cpp',
  'third_party/luau/VM/src/lapi.cpp',
  'third_party/luau/VM/src/laux.cpp',
  'third_party/luau/VM/src/lbaselib.cpp',
  'third_party/luau/VM/src/lbitlib.cpp',
  'third_party/luau/VM/src/lbuffer.cpp',
  'third_party/luau/VM/src/lbuflib.cpp',
  'third_party/luau/VM/src/lbuiltins.cpp',
  'third_party/luau/VM/src/lcorolib.cpp',
  'third_party/luau/VM/src/ldblib.cpp',
  'third_party/luau/VM/src/ldebug.cpp',
  'third_party/luau/VM/src/ldo.cpp',
  'third_party/luau/VM/src/lfunc.cpp',
  'third_party/luau/VM/src/lgc.cpp',
  'third_party/luau/VM/src/lgcdebug.cpp',
  'third_party/luau/VM/src/linit.cpp',
  'third_party/luau/VM/src/lintlib.cpp',
  'third_party/luau/VM/src/lclass.cpp',
  'third_party/luau/VM/src/lclasslib.cpp',
  'third_party/luau/VM/src/lmathlib.cpp',
  'third_party/luau/VM/src/lmem.cpp',
  'third_party/luau/VM/src/lnumprint.cpp',
  'third_party/luau/VM/src/lobject.cpp',
  'third_party/luau/VM/src/loslib.cpp',
  'third_party/luau/VM/src/lperf.cpp',
  'third_party/luau/VM/src/lstate.cpp',
  'third_party/luau/VM/src/lstring.cpp',
  'third_party/luau/VM/src/lstrlib.cpp',
  'third_party/luau/VM/src/ltable.cpp',
  'third_party/luau/VM/src/ltablib.cpp',
  'third_party/luau/VM/src/ltm.cpp',
  'third_party/luau/VM/src/ludata.cpp',
  'third_party/luau/VM/src/lutf8lib.cpp',
  'third_party/luau/VM/src/lvector.cpp',
  'third_party/luau/VM/src/lveclib.cpp',
  'third_party/luau/VM/src/lvmexecute.cpp',
  'third_party/luau/VM/src/lvmload.cpp',
  'third_party/luau/VM/src/lvmutils.cpp',
)
_luau_inc = include_directories(
  'third_party/luau/Common/include',
  'third_party/luau/Ast/include',
  'third_party/luau/Bytecode/include',
  'third_party/luau/Compiler/include',
  'third_party/luau/VM/include',
  'third_party/luau/VM/src',
  is_system: true,
)
_luau_lib = static_library('luau',
  _luau_sources,
  include_directories: _luau_inc,
  cpp_args: ['-w'],
  override_options: ['warning_level=0'],
)
luau_dep = declare_dependency(
  link_whole: _luau_lib,
  include_directories: _luau_inc,
)

# ── Wayland protocol generation ───────────────────────────────────────────────
wayland_scanner    = find_program('wayland-scanner')
wayland_protos_dir = wayland_protos_dep.get_variable('pkgdatadir')

# Generates a (header, source) pair from a protocol XML path/target.
# Returns [h_target, c_target]: add c_target to sources.
# The c_target has an order-only dep on h_target so the header exists when
# the generated .c is compiled (it does #include "foo-client-protocol.h").
_protocol_sources = []
_protocol_headers = []

# Helper macro via foreach; each entry: [name, xml_input]
# xml_input can be a string (path) or a custom_target.

foreach _p : [
  # ── wlr-layer-shell needs namespace→name_space substitution first ──────────
  # Handled separately below.

  # ── system wayland-protocols ──────────────────────────────────────────────
  ['ext-workspace-v1',
    wayland_protos_dir / 'staging/ext-workspace/ext-workspace-v1.xml'],
  ['ext-foreign-toplevel-list-v1',
    wayland_protos_dir / 'staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml'],
  ['ext-data-control-v1',
    wayland_protos_dir / 'staging/ext-data-control/ext-data-control-v1.xml'],
  ['ext-session-lock-v1',
    wayland_protos_dir / 'staging/ext-session-lock/ext-session-lock-v1.xml'],
  ['ext-image-capture-source-v1',
    wayland_protos_dir / 'staging/ext-image-capture-source/ext-image-capture-source-v1.xml'],
  ['ext-image-copy-capture-v1',
    wayland_protos_dir / 'staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml'],
  ['linux-dmabuf-v1',
    wayland_protos_dir / 'stable/linux-dmabuf/linux-dmabuf-v1.xml'],

  # ── vendored / project-local protocols (loaded from protocols/) ───────────
  ['virtual-keyboard-unstable-v1',
    'protocols/virtual-keyboard-unstable-v1.xml'],
  ['wlr-foreign-toplevel-management-unstable-v1',
    'protocols/wlr-foreign-toplevel-management-unstable-v1.xml'],
  ['wlr-data-control-unstable-v1',
    'protocols/wlr-data-control-unstable-v1.xml'],
  ['wlr-gamma-control-unstable-v1',
    'protocols/wlr-gamma-control-unstable-v1.xml'],
  ['wlr-output-power-management-unstable-v1',
    'protocols/wlr-output-power-management-unstable-v1.xml'],
  ['wlr-screencopy-unstable-v1',
    'protocols/wlr-screencopy-unstable-v1.xml'],
  ['wlr-virtual-pointer-unstable-v1',
    'protocols/wlr-virtual-pointer-unstable-v1.xml'],
  ['desktop-unstable-v1',
    'protocols/desktop-unstable-v1.xml'],
  ['andromeda-toplevel-thumbnail-v1',
    'protocols/andromeda-toplevel-thumbnail-v1.xml'],
]
  _name = _p[0]
  _xml  = _p[1]

  _h = custom_target(_name + '-client-header',
    input:   _xml,
    output:  _name + '-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
  )
  _c = custom_target(_name + '-client-source',
    input:   _xml,
    output:  _name + '-client-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
    depends: _h,  # ensure .h exists before this .c is compiled (it #includes it)
  )
  _protocol_sources += _c
  _protocol_headers += _h
  # A test that serves a protocol compiles its code: private-code is hidden in the test library.
  if _name == 'wlr-screencopy-unstable-v1'
    _wlr_screencopy_code = _c
  endif
endforeach

# ── Main sources ──────────────────────────────────────────────────────────────
_noctalia_source_paths = [
  'src/app/application.cpp',
  'src/app/application_events.cpp',
  'src/app/application_activity.cpp',
  'src/app/application_agents.cpp',
  'src/agents/agent_desktop.cpp',
  'src/agents/agent_link.cpp',
  'src/agents/agent_list.cpp',
  'src/agents/agent_record.cpp',
  'src/shell/agents/agent_access_panel.cpp',
  'src/shell/agents/agent_desktop_window.cpp',
  'src/shell/agents/agent_panel.cpp',
  'src/shell/agents/agent_text.cpp',
  'src/app/application_ipc.cpp',
  'src/app/application_plugins.cpp',
  'src/app/application_poll_sources.cpp',
  'src/app/application_services.cpp',
  'src/app/app_settings.cpp',
  'src/app/bluetooth_pairing_notice.cpp',
  'src/app/compositor_notices.cpp',
  'src/app/plugin_api.cpp',
  'src/app/feature_list.cpp',
  'src/app/live/file_activities.cpp',
  'src/app/live/app_call_activities.cpp',
  'src/app/live/paused_job_activities.cpp',
  'src/app/live/phone_activities.cpp',
  'src/app/live/power_activities.cpp',
  'src/app/live/recording_activity.cpp',
  'src/app/live/timer_activity.cpp',
  'src/app/modules/alarms_module.cpp',
  'src/app/modules/away_module.cpp',
  'src/app/modules/bluetooth_module.cpp',
  'src/app/modules/brightness_module.cpp',
  'src/app/modules/calendar_module.cpp',
  'src/app/modules/clipboard_module.cpp',
  'src/app/modules/focus_module.cpp',
  'src/app/modules/hooks_module.cpp',
  'src/app/modules/idle_module.cpp',
  'src/app/modules/session_module.cpp',
  'src/app/modules/polkit_module.cpp',
  'src/app/modules/location_module.cpp',
  'src/app/modules/night_light_module.cpp',
  'src/app/modules/notes_module.cpp',
  'src/app/modules/notifications_module.cpp',
  'src/app/modules/screen_time_module.cpp',
  'src/app/modules/mpris_module.cpp',
  'src/app/modules/ui_modules.cpp',
  'src/app/modules/pipewire_module.cpp',
  'src/app/modules/network_module.cpp',
  'src/app/modules/proxy_module.cpp',
  'src/app/modules/power_modules.cpp',
  'src/app/modules/wallpaper_depth_module.cpp',
  'src/app/service_host.cpp',
  'src/app/shell_features.cpp',
  'src/app/panel_feature.cpp',
  'src/app/application_ui.cpp',
  'src/app/launcher_feature.cpp',
  'src/app/greeter_sync.cpp',
  'src/app/application_looks.cpp',
  'src/app/application_settings_window.cpp',
  'src/app/lock_app.cpp',
  'src/app/frozen_end.cpp',
  'src/app/main_loop.cpp',
  'src/app/owner_report.cpp',
  'src/app/single_instance_lock.cpp',
  'src/auth/biometric_enrollment.cpp',
  'src/auth/password_changer.cpp',
  'src/system/app_permissions.cpp',
  'src/auth/face_authenticator.cpp',
  'src/auth/fingerprint_authenticator.cpp',
  'src/auth/fingerprint_hold.cpp',
  'src/auth/pam_authenticator.cpp',
  'src/calendar/android_calendars.cpp',
  'src/calendar/caldav_client.cpp',
  'src/calendar/caldav_discovery.cpp',
  'src/calendar/calendar_cache.cpp',
  'src/calendar/calendar_credential_store.cpp',
  'src/calendar/calendar_discovery_state.cpp',
  'src/calendar/calendar_commands.cpp',
  'src/calendar/calendar_ipc.cpp',
  'src/calendar/calendar_reminder_monitor.cpp',
  'src/calendar/calendar_reminders.cpp',
  'src/calendar/calendar_service.cpp',
  'src/calendar/event_edit.cpp',
  'src/calendar/event_merge.cpp',
  'src/calendar/google_client.cpp',
  'src/calendar/google_oauth.cpp',
  'src/calendar/ical_parser.cpp',
  'src/calendar/local_events.cpp',
  'src/calendar/note_reminder_monitor.cpp',
  'src/calendar/note_reminders.cpp',
  'src/notes/notes_service.cpp',
  'src/notes/phrase_words.cpp',
  'src/calendar/sync_failure.cpp',
  'src/calendar/vdir_reader.cpp',
  'src/app/config_cli.cpp',
  'src/dbus/launcher_entry_watch.cpp',
  'src/dbus/mpris/mpris_art.cpp',
  'src/dbus/notification/notification_poll_source.cpp',
  'src/dbus/notification/notification_portal.cpp',
  'src/dbus/notification/notification_service.cpp',
  'src/dbus/link/link_service.cpp',
  'src/system/app_handoff.cpp',
  'src/dbus/link/link_device_state.cpp',
  'src/dbus/link/quickshare_service.cpp',
  'src/dbus/andromeda/lock_notice_client.cpp',
  'src/dbus/andromeda/lock_service.cpp',
  'src/dbus/andromeda/alarm_bus_service.cpp',
  'src/dbus/andromeda/calendar_bus_service.cpp',
  'src/dbus/andromeda/shell_service.cpp',
  'src/dbus/andromeda/wallpaper_bus_service.cpp',
  'src/debug/debug_ipc.cpp',
  'src/debug/debug_service.cpp',
  'src/hooks/battery_hook_state.cpp',
  'src/hooks/hook_manager.cpp',
  'src/idle/idle_inhibitor.cpp',
  'src/idle/idle_grace_overlay.cpp',
  'src/idle/away_cameras.cpp',
  'src/idle/away_watch.cpp',
  'src/idle/idle_manager.cpp',
  'src/idle/idle_action.cpp',
  'src/idle/presence_watch.cpp',
  'src/idle/plugin_idle_watches.cpp',
  'src/ipc/ipc_client.cpp',
  'src/ipc/ipc_events.cpp',
  'src/ipc/service_ipc.cpp',
  'src/ipc/pixel_stream_client.cpp',
  'src/ipc/pixel_stream_server.cpp',
  'src/ipc/pixel_stream_service.cpp',
  'src/shell/settings/settings_provider.cpp',
  'src/net/uri.cpp',
  'src/notification/app_call.cpp',
  'src/notification/focus_timer.cpp',
  'src/notification/focus_triggers.cpp',
  'src/notification/notification_display_name.cpp',
  'src/notification/notification_kind.cpp',
  'src/notification/notification_link.cpp',
  'src/notification/verification_code.cpp',
  'src/pipewire/pipewire_service.cpp',
  'src/pipewire/pipewire_error.cpp',
  'src/pipewire/audio_glyphs.cpp',
  'src/pipewire/audio_media_class.cpp',
  'src/pipewire/audio_route_selection.cpp',
  'src/pipewire/hdmi_audio_switch.cpp',
  'src/pipewire/privacy_capture_classification.cpp',
  'src/pipewire/wireplumber_mixer.cpp',
  'src/pipewire/pipewire_spectrum.cpp',
  'src/pipewire/speaker_auto_mute.cpp',
  'src/scripting/plugin_catalog.cpp',
  'src/scripting/plugin_file_cache.cpp',
  'src/scripting/plugin_git.cpp',
  'src/scripting/plugin_ipc.cpp',
  'src/scripting/plugin_lint.cpp',
  'src/scripting/plugins_config.cpp',
  'src/scripting/plugins_ipc.cpp',
  'src/scripting/plugin_manager.cpp',
  'src/scripting/plugin_service_host.cpp',
  'src/scripting/plugin_source_locks.cpp',
  'src/scripting/plugin_source_paths.cpp',
  'src/session/session_settings.cpp',
  'src/alerts/battery_warning_monitor.cpp',
  'src/system/xkb_layout_catalog.cpp',
  'src/compositors/compositor_ipc.cpp',
  'src/system/app_launch_ipc.cpp',
  'src/system/default_app_candidates.cpp',
  'src/system/display_manager.cpp',
  'src/shell/bar/bar.cpp',
  'src/shell/bar/bar_focus.cpp',
  'src/shell/bar/bar_hiding.cpp',
  'src/shell/bar/bar_instance_state.cpp',
  'src/shell/bar/bar_ipc.cpp',
  'src/shell/bar/bar_islands.cpp',
  'src/shell/bar/bar_surface.cpp',
  'src/shell/bar/bar_widget_feature.cpp',
  'src/shell/bar/bar_widget_host.cpp',
  'src/shell/clipboard/clipboard_paste.cpp',
  'src/shell/dock/dock.cpp',
  'src/shell/dock_context_menu.cpp',
  'src/shell/dock/dock_focus.cpp',
  'src/shell/dock/dock_instance.cpp',
  'src/dock/dock_drop.cpp',
  'src/shell/dock/dock_items.cpp',
  'src/dock/dock_model.cpp',
  'src/shell/desktop/desktop_widget.cpp',
  'src/shell/desktop/desktop_widget_factory.cpp',
  'src/shell/desktop/desktop_widget_features.cpp',
  'src/shell/desktop/cards/battery_card.cpp',
  'src/shell/desktop/cards/battery_card_model.cpp',
  'src/shell/desktop/cards/card_glass.cpp',
  'src/shell/desktop/cards/card_paint.cpp',
  'src/shell/desktop/cards/card_samples.cpp',
  'src/shell/desktop/cards/day_card.cpp',
  'src/shell/desktop/cards/day_card_model.cpp',
  'src/shell/desktop/cards/focus_card.cpp',
  'src/shell/desktop/cards/focus_card_model.cpp',
  'src/shell/desktop/cards/music_card.cpp',
  'src/shell/desktop/cards/music_card_model.cpp',
  'src/shell/desktop/cards/notes_card.cpp',
  'src/shell/desktop/cards/notes_card_model.cpp',
  'src/shell/desktop/cards/photo_card.cpp',
  'src/shell/desktop/cards/photo_card_model.cpp',
  'src/shell/desktop/cards/photo_paint.cpp',
  'src/shell/desktop/cards/quick_card.cpp',
  'src/shell/desktop/cards/quick_card_model.cpp',
  'src/shell/desktop/cards/weather_card.cpp',
  'src/shell/desktop/cards/weather_card_model.cpp',
  'src/shell/desktop/cards/widget_card.cpp',
  'src/shell/desktop/cards/button_card.cpp',
  'src/shell/desktop/cards/month_card.cpp',
  'src/shell/desktop/cards/countdown_card.cpp',
  'src/shell/desktop/cards/phone_card.cpp',
  'src/shell/desktop/cards/recent_card.cpp',
  'src/shell/desktop/cards/system_card.cpp',
  'src/shell/desktop/cards/system_card_model.cpp',
  'src/shell/desktop/cards/text_card.cpp',
  'src/shell/desktop/cards/volume_card.cpp',
  'src/shell/desktop/cards/world_clock_card.cpp',
  'src/shell/desktop/cards/world_clock_model.cpp',
  'src/shell/desktop/desktop_widget_looks.cpp',
  'src/shell/desktop/desktop_widget_settings_registry.cpp',
  'src/shell/desktop_layer/desktop_widgets_controller.cpp',
  'src/shell/desktop_layer/desktop_widgets_host.cpp',
  'src/widgets/lockscreen_login_box.cpp',
  'src/shell/desktop/widget_layout.cpp',
  'src/shell/desktop/widget_setting_rows.cpp',
  'src/shell/desktop_layer/edit/tidy_up.cpp',
  'src/shell/desktop_layer/edit/widget_catalogue.cpp',
  'src/shell/desktop_layer/edit/widget_edit_overlay.cpp',
  'src/shell/desktop_layer/edit/widget_edit_session.cpp',
  'src/shell/desktop_layer/edit/desktop_tools.cpp',
  'src/shell/desktop_layer/edit/drop_frame.cpp',
  'src/shell/desktop_layer/edit/widget_edit_view.cpp',
  'src/shell/desktop_layer/edit/widget_menu.cpp',
  'src/shell/desktop_layer/edit/widget_style.cpp',
  'src/shell/desktop_layer/edit/widget_style_panel.cpp',
  'src/shell/desktop/clock_model.cpp',
  'src/shell/desktop/glass_clock_widget.cpp',
  'src/shell/lockscreen/lockscreen_widgets_controller.cpp',
  'src/shell/lockscreen/lockscreen_widgets_host.cpp',
  'src/shell/desktop/widgets/desktop_audio_visualizer_widget.cpp',
  'src/shell/desktop/widgets/desktop_button_widget.cpp',
  'src/shell/desktop/widgets/desktop_calendar_widget.cpp',
  'src/shell/desktop/widgets/desktop_clock_widget.cpp',
  'src/shell/desktop/widgets/desktop_fancy_audio_visualizer_widget.cpp',
  'src/shell/desktop/widgets/desktop_label_widget.cpp',
  'src/shell/desktop/widgets/desktop_login_box_widget.cpp',
  'src/shell/desktop/widgets/desktop_media_player_widget.cpp',
  'src/shell/desktop/widgets/desktop_sticker_widget.cpp',
  'src/shell/desktop/widgets/desktop_sysmon_widget.cpp',
  'src/shell/desktop/widgets/desktop_volume_widget.cpp',
  'src/shell/desktop/widgets/plugin_desktop_widget.cpp',
  'src/shell/desktop/widgets/desktop_weather_widget.cpp',
  'src/shell/clipboard/clipboard_panel.cpp',
  'src/shell/network/enterprise_certificate.cpp',
  'src/shell/network/enterprise_failure.cpp',
  'src/shell/network/enterprise_sign_in.cpp',
  'src/shell/network/qr_scan.cpp',
  'src/shell/calendar/calendar_page.cpp',
  'src/shell/group_card.cpp',
  'src/shell/control_center/charge_limit.cpp',
  'src/shell/control_center/control_center_panel.cpp',
  'src/shell/control_center/detail/detail_page.cpp',
  'src/shell/control_center/detail/detail_pages.cpp',
  'src/shell/control_center/detail/wifi_scan_page.cpp',
  'src/shell/control_center/sheet/quick_page.cpp',
  'src/shell/shortcuts/plugin_shortcut.cpp',
  'src/shell/shortcuts/shortcut_registry.cpp',
  'src/shell/control_center/sheet/weather_page.cpp',
  'src/shell/control_center/sheet/power_menu_page.cpp',
  'src/shell/notification_center/notification_center_model.cpp',
  'src/shell/notification_center/notification_center_panel.cpp',
  'src/shell/notifications/notification_icon.cpp',
  'src/shell/notification_center/notification_ipc.cpp',
  'src/shell/notifications/notification_reply_field.cpp',
  'src/shell/calendar_panel/calendar_panel.cpp',
  'src/shell/timer_card.cpp',
  'src/shell/calendar_panel/timer_panel.cpp',
  'src/shell/stats/game_part.cpp',
  'src/shell/stats/game_view.cpp',
  'src/shell/safe_mode/safe_mode_panel.cpp',
  'src/shell/stats/stats_panel.cpp',
  'src/shell/switcher/window_switcher.cpp',
  'src/shell/switcher/window_switcher_style.cpp',
  'src/shell/switcher/window_switcher_carousel_style.cpp',
  'src/shell/switcher/window_switcher_compact_style.cpp',
  'src/shell/switcher/window_switcher_caption.cpp',
  'src/shell/switcher/window_switcher_tile.cpp',
  'src/shell/greeter/greeter_appearance_sync.cpp',
  'src/shell/editor/clock_samples.cpp',
  'src/shell/editor/editor_chrome.cpp',
  'src/shell/editor/picture_colours.cpp',
  'src/shell/editor/picture_list.cpp',
  'src/shell/editor/picture_shelf.cpp',
  'src/shell/editor/text_tools.cpp',
  'src/shell/editor/shape_pad.cpp',
  'src/shell/lockscreen/lock_alert.cpp',
  'src/shell/lockscreen/lock_call_card.cpp',
  'src/shell/lockscreen/lock_timer_card.cpp',
  'src/shell/lockscreen/lock_cards.cpp',
  'src/shell/lockscreen/lock_editor.cpp',
  'src/shell/lockscreen/lock_editor_free.cpp',
  'src/shell/lockscreen/lock_editor_text.cpp',
  'src/shell/lockscreen/lock_editor_slots.cpp',
  'src/shell/lockscreen/lock_free_layout.cpp',
  'src/shell/lockscreen/lock_client.cpp',
  'src/shell/lockscreen/lock_helper.cpp',
  'src/shell/lockscreen/lock_helper_process.cpp',
  'src/shell/lockscreen/lock_shader.cpp',
  'src/shell/lockscreen/lock_video.cpp',
  'src/shell/lockscreen/lock_thumbnail.cpp',
  'src/lock_notice/lock_notice_groups.cpp',
  'src/shell/lockscreen/lock_recovery.cpp',
  'src/shell/lockscreen/lock_screen.cpp',
  'src/shell/lockscreen/lockscreen_session_actions.cpp',
  'src/shell/lockscreen/lock_phone_row.cpp',
  'src/shell/lockscreen/lock_saver.cpp',
  'src/shell/lockscreen/lock_surface.cpp',
  'src/shell/lockscreen/lockscreen_transition.cpp',
  'src/shell/osd/accessibility_osd.cpp',
  'src/shell/osd/screen_flash.cpp',
  'src/shell/osd/audio_osd.cpp',
  'src/shell/osd/osd_ipc.cpp',
  'src/shell/osd/media_osd.cpp',
  'src/shell/osd/brightness_osd.cpp',
  'src/shell/osd/keyboard_backlight_osd.cpp',
  'src/shell/osd/lock_keys_osd.cpp',
  'src/shell/osd/keyboard_layout_osd.cpp',
  'src/shell/osd/privacy_osd.cpp',
  'src/shell/osd/osd_overlay.cpp',
  'src/shell/osd/toast_overlay.cpp',
  'src/shell/captions/captions_panel.cpp',
  'src/shell/captions/captions_places.cpp',
  'src/shell/hover_click/hover_click_panel.cpp',
  'src/shell/quick_capture/quick_capture_panel.cpp',
  'src/shell/large_text/large_text.cpp',
  'src/shell/shelf/file_card.cpp',
  'src/shelf/held_files.cpp',
  'src/shelf/listing.cpp',
  'src/shell/shelf/shelf.cpp',
  'src/shelf/shelf_store.cpp',
  'src/shell/shelf/shelf_panel.cpp',
  'src/shell/shelf/shelf_edge.cpp',
  'src/shell/island/live_activity_island.cpp',
  'src/shell/live_activity/left_behind.cpp',
  'src/shell/live_activity/live_place_view.cpp',
  'src/shell/live_activity/live_panel.cpp',
  'src/shell/hot_corners/hot_corners.cpp',
  'src/shell/osk/osk_panel.cpp',
  'src/shell/panel/plugin_panel.cpp',
  'src/shell/plugin_layer/plugin_layer.cpp',
  'src/shell/plugin_layer/plugin_layer_host.cpp',
  'src/shell/polkit/askpass_broker.cpp',
  'src/shell/polkit/askpass_request.cpp',
  'src/shell/polkit/auth_dialog_state.cpp',
  'src/shell/polkit/polkit_panel.cpp',
  'src/shell/network/vpn_prompt_panel.cpp',
  'src/session/session_action_meta.cpp',
  'src/session/session_action_runner.cpp',
  'src/session/power_inhibitors.cpp',
  'src/shell/session/session_ipc.cpp',
  'src/shell/session/power_overlay.cpp',
  'src/shell/profile/people_tile.cpp',
  'src/session/session_guard.cpp',
  'src/shell/display_mode/display_mode_panel.cpp',
  'src/app/safe_mode.cpp',
  'src/shell/desktop_layout/desktop_layout.cpp',
  'src/shell/setup_wizard/setup_wizard_import.cpp',
  'src/shell/setup_wizard/setup_wizard_panel.cpp',
  'src/shell/settings/bar_shown_lanes.cpp',
  'src/shell/setup/setup_client.cpp',
  'src/shell/setup/setup_folder.cpp',
  'src/shell/setup/setup_folder_model.cpp',
  'src/shell/setup/setup_import_model.cpp',
  'src/shell/setup/setup_keep_prompt.cpp',
  'src/shell/setup/setup_steps.cpp',
  'src/shell/setup/setup_steps_model.cpp',
  'src/shell/settings/setup_words.cpp',
  'src/shell/settings/bar_widget_editor.cpp',
  'src/shell/settings/biometric_enroll_sheet.cpp',
  'src/compositors/settings_writes.cpp',
  'src/shell/settings/config_export_dialog_modal.cpp',
  'src/shell/settings/settings_content.cpp',
  'src/shell/settings/settings_content_changes.cpp',
  'src/shell/settings/settings_content_common.cpp',
  'src/shell/settings/settings_content_desktop_layout.cpp',
  'src/shell/settings/settings_group.cpp',
  'src/shell/settings/settings_hosted_page.cpp',
  'src/shell/settings/settings_content_plugins.cpp',
  'src/shell/settings/settings_color_profiles.cpp',
  'src/shell/settings/display_undo.cpp',
  'src/shell/settings/settings_content_displays.cpp',
  'src/shell/settings/gesture_choices.cpp',
  'src/shell/settings/agents_model.cpp',
  'src/shell/settings/settings_content_agents.cpp',
  'src/shell/settings/settings_when.cpp',
  'src/shell/settings/settings_content_appearance.cpp',
  'src/shell/settings/settings_content_gestures.cpp',
  'src/shell/settings/settings_content_window_rules.cpp',
  'src/shell/settings/settings_window_window_rules.cpp',
  'src/shell/settings/settings_content_dock.cpp',
  'src/shell/settings/settings_content_games.cpp',
  'src/shell/settings/settings_content_launcher.cpp',
  'src/shell/settings/stats_value_rows.cpp',
  'src/shell/settings/settings_content_notifications.cpp',
  'src/shell/settings/settings_content_accessibility.cpp',
  'src/shell/settings/settings_content_screenshot.cpp',
  'src/shell/settings/settings_display_models.cpp',
  'src/shell/settings/settings_window_displays.cpp',
  'src/shell/settings/settings_content_input.cpp',
  'src/shell/settings/settings_content_shortcuts.cpp',
  'src/shell/settings/settings_window_input.cpp',
  'src/shell/settings/settings_content_datetime.cpp',
  'src/shell/settings/settings_window_changes.cpp',
  'src/shell/settings/settings_window_home.cpp',
  'src/shell/settings/settings_window_datetime.cpp',
  'src/shell/settings/settings_content_language.cpp',
  'src/shell/settings/settings_window_language.cpp',
  'src/shell/settings/settings_content_default_apps.cpp',
  'src/shell/settings/settings_window_default_apps.cpp',
  'src/shell/settings/settings_content_devices.cpp',
  'src/shell/settings/settings_content_problems.cpp',
  'src/shell/settings/settings_content_software_update.cpp',
  'src/shell/settings/settings_window_devices.cpp',
  'src/shell/settings/settings_window_problems.cpp',
  'src/shell/settings/settings_content_setup.cpp',
  'src/shell/settings/settings_window_setup.cpp',
  'src/shell/settings/settings_window_setup_folder.cpp',
  'src/shell/settings/settings_window_software_update.cpp',
  'src/shell/settings/settings_content_wifi.cpp',
  'src/shell/settings/settings_content_windows.cpp',
  'src/shell/settings/settings_window_wifi.cpp',
  'src/shell/settings/settings_window_network.cpp',
  'src/shell/settings/settings_content_vpn.cpp',
  'src/shell/settings/settings_vpn_route.cpp',
  'src/shell/settings/vpn_page.cpp',
  'src/shell/settings/proxy_page.cpp',
  'src/shell/settings/settings_content_proxy.cpp',
  'src/shell/settings/settings_window_privacy.cpp',
  'src/shell/settings/settings_page_rows.cpp',
  'src/shell/settings/settings_alert.cpp',
  'src/shell/settings/settings_content_bluetooth.cpp',
  'src/shell/settings/settings_content_printers.cpp',
  'src/shell/settings/printers_model.cpp',
  'src/shell/settings/android_info.cpp',
  'src/shell/settings/android_model.cpp',
  'src/shell/settings/settings_content_android.cpp',
  'src/shell/settings/settings_window_android.cpp',
  'src/shell/settings/settings_window_agents.cpp',
  'src/shell/settings/settings_window_printers.cpp',
  'src/shell/settings/settings_content_network.cpp',
  'src/shell/settings/settings_content_sound.cpp',
  'src/shell/settings/speaker_sound.cpp',
  'src/shell/settings/speaker_tuning.cpp',
  'src/shell/settings/settings_content_users.cpp',
  'src/shell/settings/settings_content_privacy.cpp',
  'src/shell/settings/global_shortcuts_page_state.cpp',
  'src/shell/settings/settings_content_power.cpp',
  'src/shell/settings/settings_power_use.cpp',
  'src/shell/settings/settings_content_workspaces.cpp',
  'src/shell/settings/settings_content_about.cpp',
  'src/shell/settings/settings_content_automation.cpp',
  'src/shell/settings/settings_content_services.cpp',
  'src/shell/settings/settings_window_automation.cpp',
  'src/shell/settings/plugin_store_content.cpp',
  'src/shell/settings/plugin_store_tile.cpp',
  'src/shell/settings/settings_control_factory.cpp',
  'src/shell/settings/idle_times.cpp',
  'src/shell/settings/settings_choices.cpp',
  'src/shell/settings/settings_content_bar.cpp',
  'src/shell/settings/settings_content_lock.cpp',
  'src/shell/settings/settings_content_login_screen.cpp',
  'src/shell/settings/settings_content_wallpaper.cpp',
  'src/shell/settings/settings_window_wallpaper.cpp',
  'src/shell/settings/settings_content_notification_filter.cpp',
  'src/shell/settings/duration_choices.cpp',
  'src/shell/settings/notification_apps.cpp',
  'src/system/update_problem.cpp',
  'src/shell/settings/settings_content_session_action.cpp',
  'src/shell/settings/settings_bar_management.cpp',
  'src/shell/settings/settings_registry.cpp',
  'src/shell/settings/settings_registry_bar.cpp',
  'src/shell/settings/settings_registry_compositor.cpp',
  'src/shell/settings/settings_registry_general.cpp',
  'src/shell/settings/settings_registry_helpers.cpp',
  'src/shell/settings/settings_registry_shell.cpp',
  'src/shell/settings/settings_registry_speech.cpp',
  'src/shell/settings/settings_registry_picture_text.cpp',
  'src/shell/settings/settings_registry_system.cpp',
  'src/shell/settings/settings_home.cpp',
  'src/shell/settings/settings_sidebar.cpp',
  'src/shell/settings/settings_pages.cpp',
  'src/shell/settings/settings_picture.cpp',
  'src/shell/settings/settings_pieces.cpp',
  'src/shell/settings/settings_bar_picture.cpp',
  'src/shell/settings/settings_row_pieces.cpp',
  'src/shell/settings/settings_places.cpp',
  'src/shell/settings/settings_search.cpp',
  'src/shell/settings/quick_setting.cpp',
  'src/shell/settings/settings_window_navigation.cpp',
  'src/widgets/font_family_catalog.cpp',
  'src/widgets/desktop_widget_form.cpp',
  'src/widgets/placed_widgets.cpp',
  'src/widgets/widget_grid.cpp',
  'src/widgets/plugin_setting_specs.cpp',
  'src/widgets/setting_spec.cpp',
  'src/shell/bar/bar_widget_registry.cpp',
  'src/shell/settings/widget_add_popup.cpp',
  'src/shell/settings/settings_dialog_presenter.cpp',
  'src/shell/settings/settings_modal_host.cpp',
  'src/shell/settings/settings_sheet.cpp',
  'src/shell/settings/settings_sheet_modal.cpp',
  'src/shell/settings/settings_window_mutations.cpp',
  'src/shell/settings/settings_window_popups.cpp',
  'src/shell/settings/settings_window_scene.cpp',
  'src/shell/settings/settings_window.cpp',
  'src/shell/test/test_panel.cpp',
  'src/shell/bar/widgets/tray_drawer_panel.cpp',
  'src/shell/bar/widgets/tray_settings.cpp',
  'src/shell/tray/tray_menu.cpp',
  'src/shell/window_menu/window_menu.cpp',
  'src/system/window_rule_choices.cpp',
  'src/system/tray_theme_path_index.cpp',
  'src/app/speech_features.cpp',
  'src/app/picture_text_features.cpp',
  'src/speech/caption_text.cpp',
  'src/speech/live_captions.cpp',
  'src/speech/read_aloud.cpp',
  'src/models/model_text.cpp',
  'src/shell/live_activity/copy_text.cpp',
  'src/speech/voice_typing.cpp',
  'src/system/accessibility_bus.cpp',
  'src/system/accessibility_follow.cpp',
  'src/system/accessibility_text.cpp',
  'src/lockscreen/lock_wallpaper_selection.cpp',
  'src/wallpaper/wallpaper_paths.cpp',
  'src/wallpaper/wallpaper_selection.cpp',
  'src/wallpaper/wallpaper_geometry.cpp',
  'src/shell/wallpaper/wallpaper_day.cpp',
  'src/shell/wallpaper/wallpaper_shuffle_state.cpp',
  'src/shell/wallpaper/wallpaper.cpp',
  'src/wallpaper/live_picture.cpp',
  'src/wallpaper/wallpaper_depth.cpp',
  'src/shell/auth/clock_depth.cpp',
  'src/shell/auth/glass_group.cpp',
  'src/shell/lockscreen/lock_glass.cpp',
  'src/shell/auth/clock_placer.cpp',
  'src/shell/bar/widget.cpp',
  'src/bar/widget_action.cpp',
  'src/shell/bar/widget_action_dispatcher.cpp',
  'src/shell/bar/widget_custom_image.cpp',
  'src/shell/bar/widget_factory.cpp',
  'src/bar/widget_gesture.cpp',
  'src/shell/bar/widget_gesture_defaults.cpp',
  'src/shell/bar/widgets/active_window_widget.cpp',
  'src/shell/bar/widgets/active_window_widget_definition.cpp',
  'src/shell/bar/widgets/battery_widget.cpp',
  'src/shell/bar/widgets/battery_widget_definition.cpp',
  'src/shell/bar/widgets/bluetooth_widget.cpp',
  'src/shell/bar/widgets/bluetooth_widget_definition.cpp',
  'src/shell/bar/widgets/phone_widget.cpp',
  'src/shell/phone/phone_panel.cpp',
  'src/phone/phone_state.cpp',
  'src/shell/bar/widgets/control_center_widget.cpp',
  'src/shell/bar/widgets/control_center_widget_definition.cpp',
  'src/shell/bar/widgets/clipboard_widget.cpp',
  'src/shell/bar/widgets/clipboard_widget_definition.cpp',
  'src/shell/bar/widgets/clock_widget.cpp',
  'src/shell/bar/widgets/clock_widget_definition.cpp',
  'src/shell/bar/widgets/debug_indicator_widget.cpp',
  'src/shell/bar/widgets/safe_mode_widget.cpp',
  'src/shell/bar/widgets/sticky_keys_widget.cpp',
  'src/shell/bar/widgets/keyboard_layout_widget.cpp',
  'src/shell/bar/widgets/keyboard_layout_widget_definition.cpp',
  'src/shell/live_activity/live_faces.cpp',
  'src/shell/bar/widgets/live_pill_widget.cpp',
  'src/shell/bar/widgets/live_pill_widget_definition.cpp',
  'src/shell/bar/widgets/stats_widget.cpp',
  'src/shell/live_activity/stats_symbol.cpp',
  'src/shell/bar/widgets/stats_widget_definition.cpp',
  'src/shell/bar/widgets/live_places_widget.cpp',
  'src/shell/bar/widgets/live_places_widget_definition.cpp',
  'src/shell/bar/widgets/lock_keys_widget.cpp',
  'src/shell/bar/widgets/lock_keys_widget_definition.cpp',
  'src/shell/bar/widgets/nightlight_widget.cpp',
  'src/shell/bar/widgets/nightlight_widget_definition.cpp',
  'src/shell/bar/widgets/launcher_widget.cpp',
  'src/shell/bar/widgets/launcher_widget_definition.cpp',
  'src/shell/bar/widgets/media_widget.cpp',
  'src/shell/bar/widgets/media_widget_definition.cpp',
  'src/shell/bar/widgets/network_widget.cpp',
  'src/shell/bar/widgets/network_widget_definition.cpp',
  'src/shell/bar/widgets/notification_widget.cpp',
  'src/shell/bar/widgets/notification_widget_definition.cpp',
  'src/shell/bar/widgets/plugin_widget.cpp',
  'src/shell/bar/widgets/power_profile_widget.cpp',
  'src/shell/bar/widgets/power_profile_widget_definition.cpp',
  'src/shell/bar/widgets/privacy_widget.cpp',
  'src/shell/bar/widgets/privacy_widget_definition.cpp',
  'src/shell/bar/widgets/screenshot_widget_definition.cpp',
  'src/shell/bar/widgets/session_widget.cpp',
  'src/shell/bar/widgets/session_widget_definition.cpp',
  'src/shell/bar/widgets/settings_widget.cpp',
  'src/shell/bar/widgets/settings_widget_definition.cpp',
  'src/shell/bar/widgets/on_screen_keyboard_widget.cpp',
  'src/shell/bar/widgets/on_screen_keyboard_widget_definition.cpp',
  'src/shell/bar/widgets/bar_eye_mind.cpp',
  'src/shell/bar/widgets/show_desktop_widget.cpp',
  'src/shell/bar/widgets/show_desktop_widget_definition.cpp',
  'src/shell/bar/widgets/dock_more_popup.cpp',
  'src/shell/bar/widgets/dock_trash_widget.cpp',
  'src/shell/bar/widgets/shelf_widget.cpp',
  'src/shell/bar/widgets/shelf_widget_definition.cpp',
  'src/shell/bar/widgets/spacer_widget.cpp',
  'src/shell/bar/widgets/spacer_widget_definition.cpp',
  'src/shell/bar/widgets/dock_pill_motion.cpp',
  'src/shell/bar/widgets/taskbar_widget.cpp',
  'src/shell/bar/widgets/taskbar_widget_definition.cpp',
  'src/shell/bar/widgets/tray_widget.cpp',
  'src/shell/bar/widgets/tray_widget_definition.cpp',
  'src/shell/bar/widgets/volume_widget.cpp',
  'src/shell/bar/widgets/volume_widget_definition.cpp',
  'src/shell/bar/widgets/brightness_widget.cpp',
  'src/shell/bar/widgets/brightness_widget_definition.cpp',
  'src/shell/bar/widgets/weather_widget.cpp',
  'src/shell/bar/widgets/weather_widget_definition.cpp',
  'src/shell/bar/widgets/workspaces_widget.cpp',
  'src/shell/bar/widgets/workspaces_widget_definition.cpp',
  'src/system/dependency_service.cpp',
  'src/system/system_font.cpp',
  'src/system/system_report.cpp',
  'src/system/app_open.cpp',
  'src/system/media_player_open.cpp',
  'src/system/brightness_schedule.cpp',
  'src/system/brightness_service.cpp',
  'src/system/keyboard_backlight_service.cpp',
  'src/system/lock_keys_service.cpp',
  'src/system/distro_info.cpp',
  'src/system/hardware_info.cpp',
  'src/system/window_app.cpp',
  'src/system/easyeffects_service.cpp',
  'src/system/day_night_schedule.cpp',
  'src/system/gamma_service.cpp',
  'src/system/location_service.cpp',
  'src/system/location_agent.cpp',
  'src/compositors/screencopy_capture.cpp',
  'src/capture/pointer_cursor_capture.cpp',
  'src/compositors/toplevel_thumbnail_capture.cpp',
  'src/compositors/screencopy_util.cpp',
  'src/capture/still_request.cpp',
  'src/capture/still_layout.cpp',
  'src/capture/still_port.cpp',
  'src/capture/capture_session.cpp',
  'src/capture/capture_session_owner.cpp',
  'src/capture/screenshot_capture.cpp',
  'src/capture/screenshot_image.cpp',
  'src/capture/portal_cast.cpp',
  'src/capture/gif_writer.cpp',
  'src/capture/recording_controls.cpp',
  'src/capture/recording_controls_layout.cpp',
  'src/capture/recording_drawing.cpp',
  'src/capture/recording_elements.cpp',
  'src/capture/recording_export.cpp',
  'src/capture/recording_interface.cpp',
  'src/capture/recording_parts.cpp',
  'src/capture/recording_pipeline.cpp',
  'src/capture/recording_state.cpp',
  'src/capture/recording_strip.cpp',
  'src/capture/recording_timeline.cpp',
  'src/capture/recording_trim.cpp',
  'src/capture/screen_record_ipc.cpp',
  'src/capture/screen_recorder.cpp',
  'src/capture/code_reader.cpp',
  'src/capture/color_reader.cpp',
  'src/capture/screenshot_service.cpp',
  'src/capture/capture_selection.cpp',
  'src/capture/capture_preview.cpp',
  'src/capture/capture_preview_ui.cpp',
  'src/capture/page_stitcher.cpp',
  'src/capture/page_capture.cpp',
  'src/capture/page_scroller.cpp',
  'src/capture/page_preview.cpp',
  'src/capture/page_view.cpp',
  'src/capture/capture_overlay.cpp',
  'src/capture/capture_overlay_countdown.cpp',
  'src/capture/capture_bar.cpp',
  'src/capture/screen_text.cpp',
  'src/capture/markup_client.cpp',
  'src/shell/bar/widgets/screenshot_widget.cpp',
  'src/shell/bar/widgets/window_menu_widget.cpp',
  'src/shell/bar/widgets/app_menu_rows.cpp',
  'src/shell/bar/widgets/app_menu_source.cpp',
  'src/dbus/appmenu/dbus_menu_client.cpp',
  'src/shell/bar/widgets/dsk_menu_client.cpp',
  'src/shell/bar/widgets/gtk_menu_client.cpp',
  'src/dbus/desktop_file_ops.cpp',
  'src/shell/desktop_layer/desktop_icon_places.cpp',
  'src/shell/desktop_layer/desktop_icons.cpp',
  'src/system/screen_time_service.cpp',
  'src/system/app_opened.cpp',
  'src/system/cache_limits.cpp',
  'src/shell/activity/activity_window.cpp',
  'src/shell/activity/activity_table.cpp',
  'src/shell/activity/activity_inspector.cpp',
  'src/shell/wallpaper/wallpaper_app_window.cpp',
  'src/system/activity_actions.cpp',
  'src/system/crash_report.cpp',
  'src/system/activity_details.cpp',
  'src/system/activity_sample.cpp',
  'src/system/battery_history.cpp',
  'src/system/battery_impact.cpp',
  'src/system/screen_on_time.cpp',
  'src/system/activity_service.cpp',
  'src/system/container_service.cpp',
  'src/system/activity_monitor.cpp',
  'src/system/window_rules_service.cpp',
  'src/system/background_activity.cpp',
  'src/alerts/background_activity_monitor.cpp',
  'src/system/background_warning_state.cpp',
  'src/system/cgroup_stats.cpp',
  'src/system/weather_service.cpp',
  'src/system/xdg_autostart.cpp',
  'src/time/time_service.cpp',
  'src/calendar/calendar_view.cpp',
  'src/scripting/pixel_stream_view.cpp',
  'src/shell/settings/keybind_recorder.cpp',
  'src/scripting/ui_tree_reconciler.cpp',
  'src/scripting/ui_tree_reconciler_pointer.cpp',
  'src/scripting/ui_tree_reconciler_props.cpp',
  'src/alarm/alarm.cpp',
  'src/alarm/alarm_service.cpp',
  'src/alarm/alarm_wake.cpp',
  'src/countdown/countdown.cpp',
  'src/countdown/countdown_service.cpp',
  'src/util/checksum.cpp',
  'src/util/event_link.cpp',
  'src/util/qr_image.cpp',
  'src/compositors/andromeda/andromeda_audio_provider.cpp',
  'src/compositors/andromeda/andromeda_games.cpp',
  'src/compositors/mirror_control.cpp',
  'src/compositors/display_layout.cpp',
  'src/compositors/output_management.cpp',
  'src/compositors/rotation_lock.cpp',
  'src/theme/color.cpp',
  'src/theme/contrast.cpp',
  'src/theme/accent_pick.cpp',
  'src/theme/shell_palette.cpp',
  'src/theme/palette_transform.cpp',
  'src/theme/builtin_palettes.cpp',
  'src/theme/dev_tokens.cpp',
  'src/theme/fixed_palette.cpp',
  'src/theme/toolkit_theme_files.cpp',
  'src/theme/live_appearance_sync.cpp',
  'src/theme/scheme_follow.cpp',
  'src/theme/theme_resolve.cpp',
  'src/theme/theme_controller.cpp',
  'src/theme/desktop_theme.cpp',
  'src/theme/theme_service.cpp',
  'src/cli/completions.cpp',
  'src/cli/parse.cpp',
  'src/ipc/cli.cpp',
]

# `just build shell` uses clang on a computer with little memory, `just quick` wherever it is installed; packages use GCC.
# Clang takes a third to a half of GCC's memory: it loads from a precompiled header only what a file uses, and the header
# brings its templates compiled. All its files share the header's flags, so none compiles for size.
_clang_build = cpp.get_id() == 'clang'
# Code that runs on a user action or a rare event compiles for size: -Os halves its code at no measured cost. Frame,
# layout, start-up and search paths stay at the build's level; debug builds stay unoptimised.
_noctalia_cold_args = get_option('optimization') in ['0', 'g'] or _clang_build ? [] : ['-Os']
# The quick build (just quick <feature>) compiles without optimization.
_quick_build = get_option('optimization') == '0'
# These builds read the standard headers once, from a precompiled header. With GCC that saves time only without
# optimization.
_shared_pch = _quick_build or _clang_build
_quick_args = _quick_build and not _clang_build ? ['--param=ggc-min-expand=1000', '--param=ggc-min-heapsize=1048576'] : []
# What GCC's -Wconversion leaves out, and a C name for a function that only the shell and its plug-in call.
_quick_args += _clang_build ? ['-Wno-sign-conversion', '-Wno-return-type-c-linkage'] : []
# ccache cannot reuse a file whose precompiled header holds a time. The header also holds the full paths of what it read,
# so the build folder is part of its command: ccache, which treats all worktrees as one folder, keeps one for each.
_quick_pch_args = _clang_build ? [
  '-fpch-instantiate-templates', '-Xclang', '-fno-pch-timestamp',
  '-DANDROMEDA_PCH_DIR="' + meson.current_build_dir() + '"',
] : []
# GCC reads a header again when its bytes differ from those the precompiled header was made of. This keeps comments and
# spaces in what ccache compares, so an edit of only those makes a new precompiled header.
_quick_pch_args += _shared_pch and not _clang_build ? ['-fdirectives-only'] : []
_noctalia_cold_dirs = ['src/shell/settings/', 'src/calendar/', 'src/compositors/', 'src/dbus/']
# The shell's features, each one file in src/app/features (src/app/shell_feature.h). A pointer event goes to the first
# that takes it.
_shell_features = [
  'stats', # the view around a game takes every press while it shows
  'setup',
  'control_center',
  'launcher', # its switches are the control center's
  'shelf',
  'hover_click',
  'speech',
  'picture_text', # reads aloud through speech
  'large_text',
  'clipboard',
  'live_card',
  'notification_center',
  'calendar',
  'timer',
  'phone',
  'quick_capture',
  'tray_drawer',
  'display_mode',
  'level_displays',
  'prompts',
  'safe_mode',
  'hot_corners',
  'window_menu',
  'speaker_offer',
  'test_panel',
]
if get_option('growth_test')
  _shell_features += 'growth'
endif
_shell_feature_list = configuration_data()
_shell_feature_list.set('SHELL_FEATURES', 'X(' + ') X('.join(_shell_features) + ')')
configure_file(output: 'shell_feature_list.h', configuration: _shell_feature_list)
foreach feature : _shell_features
  _noctalia_source_paths += 'src/app/features/@0@.cpp'.format(feature)
endforeach
# Every source belongs to one library by its folder: a feature, the app layer that joins the features, or the services
# and shared UI below them (the layers of docs/modules.toml).
_feature_dirs = {
  'activity': 'src/shell/activity/',
  'agents': 'src/shell/agents/',
  'bar': 'src/shell/bar/',
  'calendar': 'src/shell/calendar_panel/',
  'capture': 'src/capture/',
  'captions': 'src/shell/captions/',
  'clipboard': 'src/shell/clipboard/',
  'control-center': 'src/shell/control_center/',
  'desktop-layer': 'src/shell/desktop_layer/',
  'desktop-layout': 'src/shell/desktop_layout/',
  'display-mode': 'src/shell/display_mode/',
  'dock': 'src/shell/dock/',
  'greeter-sync': 'src/shell/greeter/',
  'hot-corners': 'src/shell/hot_corners/',
  'hover-click': 'src/shell/hover_click/',
  'island': 'src/shell/island/',
  'large-text': 'src/shell/large_text/',
  'lock-screen': 'src/shell/lockscreen/',
  'notification-center': 'src/shell/notification_center/',
  'phone': 'src/shell/phone/',
  'plugin-layer': 'src/shell/plugin_layer/',
  'polkit': 'src/shell/polkit/',
  'quick-capture': 'src/shell/quick_capture/',
  'safe-mode': 'src/shell/safe_mode/',
  'session': 'src/shell/session/',
  'shelf': 'src/shell/shelf/',
  'stats': 'src/shell/stats/',
  'switcher': 'src/shell/switcher/',
  'tray': 'src/shell/tray/',
  'wallpaper': 'src/shell/wallpaper/',
  'window-menu': 'src/shell/window_menu/',
}
_app_dirs = [
  'src/app/', 'src/askpass/', 'src/debug/', 'src/greeter/', 'src/shell/settings/', 'src/shell/setup/',
  'src/shell/setup_wizard/', 'src/shell/test/',
]
_feature_sources = {}
_app_sources = []
_app_cold_sources = []
_shared_sources = []
_shared_cold_sources = []
foreach path : _noctalia_source_paths
  owner = ''
  foreach name, dir : _feature_dirs
    if path.startswith(dir)
      owner = name
    endif
  endforeach
  app = false
  foreach dir : _app_dirs
    app = app or path.startswith(dir)
  endforeach
  cold = false
  foreach dir : _noctalia_cold_dirs
    cold = cold or path.startswith(dir)
  endforeach
  if owner != ''
    _feature_sources += {owner: _feature_sources.get(owner, []) + files(path)}
  elif app and cold
    _app_cold_sources += files(path)
  elif app
    _app_sources += files(path)
  elif cold
    _shared_cold_sources += files(path)
  else
    _shared_sources += files(path)
  endif
endforeach


git_program = find_program('git', required: false)
if git_program.found()
  _git_revision_h = vcs_tag(
    input: 'src/core/git_revision.h.in',
    output: 'noctalia_git_revision.h',
    command: [git_program, 'describe', '--tags', '--always', '--dirty=-dirty', '--abbrev=12'],
    fallback: 'unknown',
  )
else
  _git_revision_config = configuration_data()
  _git_revision_config.set('VCS_TAG', 'unknown')
  _git_revision_h = configure_file(
    input: 'src/core/git_revision.h.in',
    output: 'noctalia_git_revision.h',
    configuration: _git_revision_config,
  )
endif

# Headers clang-tidy needs before any compile has run (see `just lint`).
_generated_headers = _protocol_headers
if git_program.found()
  _generated_headers += _git_revision_h
endif
alias_target('generated-headers', _generated_headers)

# ── Include directories ────────────────────────────────────────────────────────
_noctalia_inc = [
  include_directories('src'),
  # '.' adds both the source root and the corresponding build-dir root, so
  # generated protocol headers (written to the build root) are found by #include.
  include_directories('.'),
]

# ── Application library and executable ────────────────────────────────────────
# Rarely used libraries take only their compile flags: they load on first use (core/lazy_library.h). Each gets
# LAZY_SONAME_<macro>, the soname of the library this build links against (the list as in andromeda-ui/meson.build).
_lazy_args = []
_lazy_sonames = []
foreach _l : [
  ['curl', 'CURL'],
  ['ical', 'ICAL'],
  ['sndfile', 'SNDFILE'],
  ['qrencode', 'QRENCODE'],
  ['gstreamer-1.0', 'GSTREAMER'],
  ['gstapp-1.0', 'GSTAPP'],
  ['gstvideo-1.0', 'GSTVIDEO'],
  ['gstallocators-1.0', 'GSTALLOCATORS'],
  ['pam', 'PAM'],
]
  _lazy_path = run_command(cpp.cmd_array(), '-print-file-name=lib' + _l[0] + '.so', check: true).stdout().strip()
  _lazy_soname = run_command(find_program('readelf'), '-d', _lazy_path, check: true, env: {'LC_ALL': 'C'}).stdout()
  _lazy_soname = _lazy_soname.split('Library soname: [')[1].split(']')[0]
  _lazy_args += '-DLAZY_SONAME_@0@="@1@"'.format(_l[1], _lazy_soname)
  _lazy_sonames += _lazy_soname
endforeach
configure_file(output: 'lazy-sonames.txt', command: ['printf', '%s\\n'] + _lazy_sonames, capture: true)
_lazy_dep = declare_dependency(compile_args: _lazy_args)
_noctalia_system_dependencies = [
  sdbus_cpp_dep,
  wayland_client_dep,
  egl_dep,
  gles2_dep,
  wayland_egl_dep,
  freetype2_dep,
  fontconfig_dep,
  cairo_dep,
  cairo_ft_dep,
  pango_dep,
  pangocairo_dep,
  pangoft2_dep,
  harfbuzz_dep,
  librsvg_dep,
  xkbcommon_dep,
  glib_dep,
  gobject_dep,
  gio_dep,
  gstreamer_dep.partial_dependency(compile_args: true, includes: true),
  gstreamer_app_dep.partial_dependency(compile_args: true, includes: true),
  gstreamer_video_dep.partial_dependency(compile_args: true, includes: true),
  gstreamer_allocators_dep.partial_dependency(compile_args: true, includes: true),
  libcrypto_dep,
  libsodium_dep,
  libxcrypt_dep.partial_dependency(compile_args: true, includes: true),
  pipewire_dep,
  wireplumber_dep,
  curl_dep.partial_dependency(compile_args: true, includes: true),
  nlohmann_dep,
  libxml2_dep,
  libical_dep.partial_dependency(compile_args: true, includes: true),
  tomlplusplus_dep,
  md4c_dep.partial_dependency(compile_args: true, includes: true),
  libwebp_dep.partial_dependency(compile_args: true, includes: true),
  libwebpdemux_dep.partial_dependency(compile_args: true, includes: true),
  libjxl_dep.partial_dependency(compile_args: true, includes: true),
  libjxl_threads_dep.partial_dependency(compile_args: true, includes: true),
  sndfile_dep.partial_dependency(compile_args: true, includes: true),
  qrencode_dep.partial_dependency(compile_args: true, includes: true),
] + (dl_dep.found() ? [dl_dep] : [])

# Headers and flags only. A static library with the code itself hands a linker such as mold a second copy of Luau next to
# the one in the test library, and Luau's flag list, built before main, then has no end.
_noctalia_dependencies = [
  _lazy_dep,
  desk_ui_dep.partial_dependency(compile_args: true, includes: true, sources: true),
  desk_system_dep.partial_dependency(compile_args: true, includes: true, sources: true),
] + _noctalia_system_dependencies + [
  mcu_dep.partial_dependency(includes: true),
  luau_dep.partial_dependency(includes: true),
]
# With the code: only for what is linked in the end.
_noctalia_link_dependencies = [_lazy_dep, desk_ui_dep, desk_system_dep] + _noctalia_system_dependencies + [mcu_dep, luau_dep]

_noctalia_compile_definitions = [
  '-DNOCTALIA_INSTALL_PREFIX="' + get_option('prefix') + '"',
  '-DNOCTALIA_INSTALL_DATADIR="' + get_option('datadir') + '"',
  '-DNOCTALIA_INSTALL_LIBDIR="' + get_option('libdir') + '"',
  '-DNOCTALIA_VERSION="' + meson.project_version() + '"',
] + jemalloc_cpp_args

_noctalia_cpp_args = [
  '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow',
  '-Werror=return-type',
] + _noctalia_compile_definitions

# Meson precompiles a header once per target (120 to 300 MB each with GCC), so in the quick build one library does it for
# all targets with the same flags: the standard headers for the layers below the UI, more for the rest. The compiler
# reads the result from that library's directory but does not name it as a dependency, so every file also includes a
# stamp that changes with it.
_pch_deps = {'std': declare_dependency(), 'feature': declare_dependency()}
_pch_args = {'std': [], 'feature': []}
if _shared_pch
  foreach _name : ['std', 'feature']
    _pch_args += {_name: (_clang_build
      ? ['-include-pch', meson.current_build_dir() / ('libpch-' + _name + '.a.p') / (_name + '.h.pch')]
      : ['-fpch-preprocess', '-Winvalid-pch', '-include', _name + '.h']) + ['-include', 'pch-' + _name + '-stamp.h']}
    _pch_lib = static_library('pch-' + _name,
      sources: files('pch/empty.cpp') + _protocol_headers,
      dependencies: _noctalia_dependencies,
      include_directories: _noctalia_inc,
      cpp_args: [_noctalia_cpp_args, _quick_args, _quick_pch_args],
      cpp_pch: 'pch' / (_name + '.h'),
    )
    _pch_deps += {_name: declare_dependency(
      sources: custom_target('pch-' + _name + '-stamp', input: _pch_lib, output: 'pch-' + _name + '-stamp.h', command: ['touch', '@OUTPUT@']),
      include_directories: _pch_lib.private_dir_include(),
      compile_args: _pch_args[_name],
    )}
  endforeach
endif
_std_pch_dep = _pch_deps['std']
_feature_pch_dep = _pch_deps['feature']

# Production sources and generated protocols compile once, for the shell and for the tests.
# Lock, greeter and polkit auth UI, with the people it offers to switch to; the greeter-mode launcher links it too.
noctalia_auth_ui_lib = static_library('noctalia_auth_ui',
  sources: files(
    'src/dbus/andromeda/people_service.cpp',
    'src/shell/auth/analog_clock.cpp',
    'src/shell/auth/auth_chrome.cpp',
    'src/shell/auth/auth_clock.cpp',
    'src/shell/auth/auth_column.cpp',
    'src/shell/auth/password_peek.cpp',
    'src/shell/auth/person_avatar.cpp',
    'src/shell/auth/auth_layout.cpp',
    'src/shell/auth/clock_search.cpp',
    'src/shell/auth/clock_spot.cpp',
    'src/shell/auth/clock_style.cpp',
    'src/shell/auth/clock_view.cpp',
    'src/shell/auth/cut_ink.cpp',
    'src/shell/auth/flip_clock.cpp',
    'src/shell/auth/greeting_line.cpp',
    'src/shell/auth/greeting_style.cpp',
    'src/shell/auth/lock_eye.cpp',
    'src/shell/auth/lock_eye_mind.cpp',
    'src/shell/auth/logo_mark.cpp',
    'src/shell/auth/logo_motion.cpp',
    'src/shell/auth/ryoku_auth_scene.cpp',
    'src/shell/auth/still_front.cpp',
    'src/shell/osk/osk_accents.cpp',
    'src/shell/osk/osk_board.cpp',
    'src/shell/osk/osk_keymap.cpp',
    'src/shell/osk/osk_model.cpp',
    'src/shell/osk/osk_overlay.cpp',
    'src/shell/osk/osk_view.cpp',
    'src/wallpaper/depth_front.cpp',
  ),
  dependencies: [desk_ui_dep, desk_system_dep],
  include_directories: _noctalia_inc,
  cpp_args: _noctalia_cpp_args,
)

atomic_file_lib = static_library('atomic_file',
  sources: files('src/config/atomic_file.cpp'),
  dependencies: [desk_ui_dep],
  include_directories: _noctalia_inc,
  cpp_args: _noctalia_cpp_args,
)

launcher_model_lib = static_library('launcher_model',
  sources: files(
    'src/launcher/launcher_actions.cpp',
    'src/launcher/search_broker.cpp',
    'src/launcher/search_ranker.cpp',
    'src/launcher/usage_tracker.cpp',
    'src/launcher/web_links.cpp',
    'src/launcher/habit_text.cpp',
    'src/launcher/provider_roles.cpp',
  ),
  dependencies: [desk_ui_dep, desk_system_dep],
  include_directories: _noctalia_inc,
  cpp_args: [_noctalia_cpp_args, _quick_args, _quick_pch_args],
  cpp_pch: _shared_pch ? ['pch/std.h'] : [],
)

launcher_model_dep = declare_dependency(
  link_with: launcher_model_lib,
  dependencies: [desk_ui_dep, desk_system_dep],
  include_directories: _noctalia_inc,
  compile_args: _noctalia_compile_definitions,
)

# Below the features, each library using only the toolkit and the ones before it: services, config, scripting, chrome.
shell_services_lib = static_library('shell_services',
  sources: files(
    'src/app_catalog/app_identity.cpp',
    'src/app_catalog/desktop_entry.cpp',
    'src/app_catalog/internal_app_metadata.cpp',
    'src/calculator/calculator_service.cpp',
    'src/clipboard/clipboard_journal.cpp',
    'src/clipboard/clipboard_service.cpp',
    'src/core/shared_worker.cpp',
    'src/net/http_client.cpp',
    'src/net/url_open.cpp',
    'src/security/encrypted_file_store.cpp',
    'src/security/secret_collection_probe.cpp',
    'src/security/secret_service_state.cpp',
    'src/security/secret_store.cpp',
    'src/security/secure_key.cpp',
    'src/security/storage_key_provider.cpp',
    'src/system/desktop_entry_launch.cpp',
    'src/system/desktop_file_consent.cpp',
    'src/system/launch_files.cpp',
    'src/system/recent_files.cpp',
    'src/system/terminal_launch.cpp',
    'src/util/executable_lookup.cpp',
  ) + _protocol_sources + _protocol_headers,
  # Its C sources cannot take the C++ header.
  dependencies: [_noctalia_dependencies, _std_pch_dep.partial_dependency(includes: true, sources: true)],
  include_directories: _noctalia_inc,
  cpp_args: [_noctalia_cpp_args, _quick_args, _pch_args['std']],
)

shell_services_cold_lib = static_library('shell_services_cold',
  sources: files(
    'src/compositors/andromeda/andromeda_event_handler.cpp',
    'src/compositors/andromeda/andromeda_keyboard_backend.cpp',
    'src/compositors/andromeda/andromeda_output_backend.cpp',
    'src/compositors/andromeda/andromeda_runtime.cpp',
    'src/compositors/andromeda/andromeda_workspace_backend.cpp',
    'src/compositors/area_scroller.cpp',
    'src/compositors/compositor_detect.cpp',
    'src/compositors/compositor_platform.cpp',
    'src/compositors/compositor_runtime.cpp',
    'src/compositors/ext_foreign_toplevels.cpp',
    'src/compositors/ext_workspace/ext_workspace_backend.cpp',
    'src/compositors/ext_workspace/ext_workspace_output_backend.cpp',
    'src/compositors/settings_control.cpp',
    'src/compositors/shell_wayland_connection.cpp',
    'src/compositors/shortcut_actions.cpp',
    'src/compositors/virtual_keyboard_service.cpp',
    'src/compositors/wayland_toplevels.cpp',
    'src/compositors/wayland_workspaces.cpp',
    'src/compositors/workspace_alert_service.cpp',
    'src/dbus/file_manager1.cpp',
  ) + _protocol_headers,
  dependencies: [_noctalia_dependencies, _std_pch_dep],
  include_directories: _noctalia_inc,
  cpp_args: [_noctalia_cpp_args, _noctalia_cold_args, _quick_args],
)

# Without app/feature_list.cpp: the program that links it defines config::featureSettings().
shell_config_lib = static_library('shell_config',
  sources: files(
    'src/cli/help.cpp',
    'src/bar/panel_anchor_settings.cpp',
    'src/config/app_icon_settings.cpp',
    'src/config/color_spec.cpp',
    'src/config/graphics_settings.cpp',
    'src/config/keybind_defaults.cpp',
    'src/config/locale_settings.cpp',
    'src/config/look_settings.cpp',
    'src/config/output_selector.cpp',
    'src/config/setup_settings.cpp',
    'src/config/shadow_settings.cpp',
    'src/auth/sign_in_settings.cpp',
    'src/clipboard/clipboard_settings.cpp',
    'src/compositors/compositor_link_settings.cpp',
    'src/net/offline_settings.cpp',
    'src/system/app_launch_settings.cpp',
    'src/system/automount_settings.cpp',
    'src/system/screen_time_settings.cpp',
    'src/config/change_journal.cpp',
    'src/config/config_export.cpp',
    'src/config/accessibility_settings.cpp',
    'src/config/theme_settings.cpp',
    'src/config/config_merge.cpp',
    'src/config/config_migrations.cpp',
    'src/config/config_origins.cpp',
    'src/config/config_overrides.cpp',
    'src/config/config_service.cpp',
    'src/config/config_validate.cpp',
    'src/config/feature_values.cpp',
    'src/config/legacy_home_move.cpp',
    'src/config/schema/config_schema.cpp',
    'src/config/schema/config_sections.cpp',
    'src/config/state_store.cpp',
    'src/config/widget_config.cpp',
    'src/core/build_info.cpp',
    'src/ipc/ipc_service.cpp',
    'src/theme_files/theme_package.cpp',
    'src/theme_files/theme_store.cpp',
    'src/time/clock_text.cpp',
  ) + _protocol_headers + [_git_revision_h],
  dependencies: [_noctalia_dependencies, _std_pch_dep],
  include_directories: _noctalia_inc,
  cpp_args: [_noctalia_cpp_args, _quick_args],
)

shell_scripting_lib = static_library('shell_scripting',
  sources: files(
    'src/notification/focus.cpp',
    'src/notification/notification_filter.cpp',
    'src/notification/notification_history_store.cpp',
    'src/notification/notification_image.cpp',
    'src/notification/notification_manager.cpp',
    'src/pipewire/sound_player.cpp',
    'src/scripting/luau_host.cpp',
    'src/scripting/plugin_bindings.cpp',
    'src/scripting/plugin_i18n.cpp',
    'src/scripting/plugin_layer_config.cpp',
    'src/scripting/plugin_manifest.cpp',
    'src/scripting/plugin_panel_shell.cpp',
    'src/scripting/plugin_permissions.cpp',
    'src/scripting/plugin_registry.cpp',
    'src/scripting/plugin_script_watcher.cpp',
    'src/scripting/plugin_state_store.cpp',
    'src/scripting/script_io_pool.cpp',
    'src/scripting/script_runtime.cpp',
    'src/scripting/script_worker_pool.cpp',
    'src/system/cpu_freq.cpp',
    'src/system/cpu_stat.cpp',
    'src/system/cpu_temp_sensor.cpp',
    'src/system/disk_mounts.cpp',
    'src/system/format_units.cpp',
    'src/system/intel_gpu.cpp',
    'src/system/system_monitor_service.cpp',
  ) + _protocol_headers,
  dependencies: [_noctalia_dependencies, _feature_pch_dep],
  include_directories: _noctalia_inc,
  cpp_args: [_noctalia_cpp_args, _quick_args],
)

# The panel manager, the chrome around it and the settings it reads.
shell_chrome_lib = static_library('shell_chrome',
  sources: files(
    'src/alerts/battery_settings.cpp',
    'src/bar/bar_overrides.cpp',
    'src/bar/bar_settings.cpp',
    'src/calendar/calendar_settings.cpp',
    'src/bar/bar_settings_file.cpp',
    'src/bar/bar_settings_schema.cpp',
    'src/bar/bar_widget_config.cpp',
    'src/control_center/control_center_settings.cpp',
    'src/dbus/bluetooth/bluetooth_settings.cpp',
    'src/dbus/mpris/mpris_settings.cpp',
    'src/capture/picture_text_settings.cpp',
    'src/capture/screenshot_settings.cpp',
    'src/launcher/launcher_settings.cpp',
    'src/shell/switcher/window_switcher_settings.cpp',
    'src/shell/greeter/greeter_sync_settings.cpp',
    'src/shell/panel/panel_settings.cpp',
    'src/desktop_icons/desktop_icons_settings.cpp',
    'src/dock/dock_geometry.cpp',
    'src/dock/dock_settings.cpp',
    'src/hooks/hook_settings.cpp',
    'src/idle/idle_settings.cpp',
    'src/notes/notes_settings.cpp',
    'src/lockscreen/lockscreen_settings.cpp',
    'src/notification/notification_settings.cpp',
    'src/pipewire/audio_settings.cpp',
    'src/security/storage_settings.cpp',
    'src/shell/announcer.cpp',
    'src/shell/chrome_edges.cpp',
    'src/shell/chrome_motion.cpp',
    'src/shell/chrome_transition.cpp',
    'src/shell/chrome_windows.cpp',
    'src/shell/clock_icon.cpp',
    'src/shell/color_spec_picker.cpp',
    'src/shell/focus/pressables.cpp',
    'src/shell/focus/shell_focus.cpp',
    'src/shell/focus/shell_focus_model.cpp',
    'src/shell/hot_corners/hot_corners_settings.cpp',
    'src/shell/keyboard_layout_label.cpp',
    'src/shell/osd/osd_settings.cpp',
    'src/shell/osk/osk_settings.cpp',
    'src/shell/panel/panel_click_shield.cpp',
    'src/shell/panel/panel_manager.cpp',
    'src/shell/panel/persistent_panel_host.cpp',
    'src/shell/path_browse.cpp',
    'src/shell/profile/avatar_path.cpp',
    'src/shell/row_clicks.cpp',
    'src/shell/tooltip/taskbar_preview.cpp',
    'src/shell/wallpaper_illustration.cpp',
    'src/system/pinned_apps.cpp',
    'src/system/system_settings.cpp',
    'src/system/brightness_settings.cpp',
    'src/system/location_settings.cpp',
    'src/system/night_light_settings.cpp',
    'src/system/weather_settings.cpp',
    'src/wallpaper/wallpaper_choices.cpp',
    'src/wallpaper/wallpaper_settings.cpp',
  ) + _protocol_headers,
  dependencies: [_noctalia_dependencies, _feature_pch_dep],
  include_directories: _noctalia_inc,
  cpp_args: [_noctalia_cpp_args, _quick_args],
)

launcher_lib = static_library('launcher',
  sources: files(
    'src/launcher/app_provider.cpp',
    'src/launcher/clipboard_provider.cpp',
    'src/launcher/command_provider.cpp',
    'src/launcher/dmenu_cli.cpp',
    'src/launcher/dmenu_ipc.cpp',
    'src/launcher/dmenu_provider.cpp',
    'src/launcher/dmenu_socket_path.cpp',
    'src/launcher/dmenu_stdin_provider.cpp',
    'src/launcher/emoji_provider.cpp',
    'src/launcher/files_provider.cpp',
    'src/launcher/focus_provider.cpp',
    'src/launcher/math_provider.cpp',
    'src/launcher/menu_provider.cpp',
    'src/launcher/panel_catalog.cpp',
    'src/launcher/panel_provider.cpp',
    'src/launcher/people_provider.cpp',
    'src/launcher/plugin_launcher_provider.cpp',
    'src/launcher/quicklink_provider.cpp',
    'src/launcher/script_provider.cpp',
    'src/launcher/session_provider.cpp',
    'src/launcher/snippet_provider.cpp',
    'src/launcher/sticker_provider.cpp',
    'src/launcher/store_provider.cpp',
    'src/launcher/symbol_provider.cpp',
    'src/launcher/timer_provider.cpp',
    'src/launcher/typed_path.cpp',
    'src/launcher/wallpaper_provider.cpp',
    'src/launcher/web_search_provider.cpp',
    'src/launcher/window_provider.cpp',
    'src/shell/launcher/launcher_panel.cpp',
    'src/shell/launcher/launcher_panel_actions.cpp',
    'src/shell/launcher/launcher_panel_control.cpp',
    'src/shell/launcher/launcher_panel_habits.cpp',
    'src/shell/launcher/launcher_panel_input.cpp',
    'src/shell/launcher/launcher_panel_modes.cpp',
    'src/shell/launcher/launcher_panel_navigation.cpp',
    'src/shell/launcher/launcher_panel_start.cpp',
    'src/shell/launcher/launcher_panel_suggestions.cpp',
  ) + _protocol_headers,
  dependencies: [_noctalia_dependencies, _feature_pch_dep],
  include_directories: _noctalia_inc,
  cpp_args: [_noctalia_cpp_args, _quick_args],
)

# The rest of the services and the UI that several features share.
shell_shared_lib = static_library('shell_shared',
  sources: _shared_sources + _protocol_headers + [_git_revision_h],
  dependencies: [_noctalia_dependencies, _feature_pch_dep],
  include_directories: _noctalia_inc,
  cpp_args: [_noctalia_cpp_args, _quick_args],
)
shell_shared_cold_lib = static_library('shell_shared_cold',
  sources: _shared_cold_sources + _protocol_headers + [_git_revision_h],
  dependencies: [_noctalia_dependencies, _feature_pch_dep],
  include_directories: _noctalia_inc,
  cpp_args: [_noctalia_cpp_args, _noctalia_cold_args, _quick_args],
)

_feature_libs = {'launcher': launcher_lib}
foreach name, sources : _feature_sources
  _feature_libs += {name: static_library('feature-' + name,
    sources: sources + _protocol_headers,
    dependencies: [_noctalia_dependencies, _feature_pch_dep],
    include_directories: _noctalia_inc,
    cpp_args: [_noctalia_cpp_args, _quick_args],
  )}
endforeach

noctalia_core_lib = static_library('noctalia_core',
  sources: _app_sources + _protocol_headers + [_git_revision_h],
  dependencies: [_noctalia_dependencies, _feature_pch_dep],
  include_directories: _noctalia_inc,
  cpp_args: [_noctalia_cpp_args, _quick_args],
)

# Target arguments follow the build's -O level in the compile line, so -Os wins.
noctalia_cold_lib = static_library('noctalia_cold',
  sources: _app_cold_sources + _protocol_headers + [_git_revision_h],
  dependencies: [_noctalia_dependencies, _feature_pch_dep],
  include_directories: _noctalia_inc,
  cpp_args: [_noctalia_cpp_args, _noctalia_cold_args, _quick_args],
)

_shell_base_libs = [
  noctalia_auth_ui_lib,
  shell_services_lib,
  shell_services_cold_lib,
  shell_config_lib,
  shell_scripting_lib,
  shell_chrome_lib,
  shell_shared_lib,
  shell_shared_cold_lib,
  launcher_model_lib,
  atomic_file_lib,
]
_shell_module_libs = [noctalia_core_lib, noctalia_cold_lib] + _shell_base_libs
foreach name, lib : _feature_libs
  _shell_module_libs += lib
endforeach
_shell_module_objects = []
foreach _lib : _shell_module_libs
  _shell_module_objects += _lib.extract_all_objects(recursive: false)
endforeach

# The whole shell and its toolkit once, for all tests: a test is only its own code, and is linked again only when the
# symbols of this library change. Never installed.
andromeda_test_shell_lib = shared_library('andromeda-test-shell',
  sources: _protocol_headers,
  objects: _shell_module_objects,
  link_whole: [_desk_ui_sp.get_variable('desk_ui_lib'), _desk_system.get_variable('desk_system_lib')],
  dependencies: _noctalia_link_dependencies,
  build_by_default: false,
)
noctalia_core_dep = declare_dependency(
  link_with: andromeda_test_shell_lib,
  dependencies: _noctalia_dependencies,
  include_directories: _noctalia_inc,
  compile_args: _noctalia_compile_definitions,
  sources: _protocol_headers,
)

# The same without any feature or the app layer. A feature's own checks link it, so a use of another feature is a link error.
_shell_base_objects = []
foreach _lib : _shell_base_libs
  _shell_base_objects += _lib.extract_all_objects(recursive: false)
endforeach
andromeda_test_base_lib = shared_library('andromeda-test-base',
  sources: _protocol_headers,
  objects: _shell_base_objects,
  link_whole: [_desk_ui_sp.get_variable('desk_ui_lib'), _desk_system.get_variable('desk_system_lib')],
  dependencies: _noctalia_link_dependencies,
  # The program that links it defines config::featureSettings().
  override_options: ['b_lundef=false'],
  build_by_default: false,
)
# The protocol tables are hidden symbols of the library above.
_test_protocols_lib = static_library('test_protocols',
  sources: _protocol_sources + _protocol_headers,
  dependencies: _noctalia_dependencies,
  build_by_default: false,
)
shell_base_test_dep = declare_dependency(
  link_with: [andromeda_test_base_lib, _test_protocols_lib],
  dependencies: noctalia_core_dep.partial_dependency(compile_args: true, includes: true, sources: true),
)

# The shell and its library tree; `andromeda-shell` loads it with dlopen except in greeter mode. -Bsymbolic binds the
# module to its own andromeda-ui copy, never the launcher's; -z defs keeps an undefined symbol a link error, as it was
# for the executable, instead of a dlopen failure at start. The version script exports only the entry point.
noctalia_shell_module = shared_module('andromeda-shell',
  sources: files('src/app/shell_main.cpp') + _protocol_headers,
  dependencies: _noctalia_link_dependencies,
  include_directories: _noctalia_inc,
  cpp_args: _noctalia_cpp_args,
  objects: _shell_module_objects,
  link_args: ['-Wl,-Bsymbolic', '-Wl,-z,defs', '-Wl,--version-script=' + meson.current_source_dir() / 'src/app/shell_module.map'],
  link_depends: files('src/app/shell_module.map'),
  name_prefix: '',
  install: true,
  install_dir: get_option('libdir') / 'noctalia',
)

# ZXing (Apache-2.0) reads QR codes and bar codes in a picture. The shell loads this module with the first picture to
# read (src/capture/code_reader.cpp); a build without it says that codes can't be read.
zxing_dep = dependency('zxing', version: '>=2.3', required: get_option('codes'))
if zxing_dep.found()
  andromeda_codes_module = shared_module('andromeda-codes',
    sources: files('src/capture/code_engine.cpp'),
    dependencies: zxing_dep,
    include_directories: include_directories('src'),
    name_prefix: '',
    gnu_symbol_visibility: 'hidden',
    install: true,
    install_dir: get_option('libdir') / 'noctalia',
  )
endif

# Small on purpose: greeter mode runs from it before any login (.agent/DESIGN.md "Shell greeter mode").
noctalia_greeter_module = shared_module('andromeda-greeter',
  sources: files('src/greeter/greeter_main.cpp', 'src/greeter/greeter_host.cpp', 'src/greeter/greetd_client.cpp',
    'protocols/ipc_channel.cpp', 'tools/greeter-apply-appearance/src/greeter/lockscreen_sync.cpp')
    + _protocol_headers,
  dependencies: [desk_ui_dep, desk_system_dep, tomlplusplus_dep, nlohmann_dep, libsodium_dep, xkbcommon_dep],
  include_directories: _noctalia_inc + [include_directories('tools/greeter-apply-appearance/src')],
  cpp_args: _noctalia_cpp_args,
  link_with: noctalia_auth_ui_lib,
  link_args: ['-Wl,-Bsymbolic', '-Wl,-z,defs', '-Wl,--version-script=' + meson.current_source_dir() / 'src/greeter/greeter_module.map'],
  link_depends: files('src/greeter/greeter_module.map'),
  name_prefix: '',
  install: true,
  install_dir: get_option('libdir') / 'noctalia',
)

# No library but the C++ runtime: a shell run starts it twice (src/main.cpp, jemalloc).
noctalia_exe = executable('andromeda-shell',
  sources: files('src/main.cpp')
    # The sanitizer runtime reads the suppressions from the executable, not from the RTLD_LOCAL module.
    + (sanitize ? files('src/core/lsan_suppressions.cpp') : []),
  dependencies: [desk_ui_dep.partial_dependency(includes: true)] + (dl_dep.found() ? [dl_dep] : []),
  include_directories: _noctalia_inc,
  cpp_args: _noctalia_cpp_args,
  install: true,
)

askpass_exe = executable('andromeda-askpass',
  sources: files('src/askpass/askpass_main.cpp', 'protocols/ipc_channel.cpp'),
  cpp_args: _noctalia_cpp_args,
  install: true,
)

subdir('tools/greeter-apply-appearance')

# The cursor themes in Settings > Mouse and Touchpad: drawn at install, because their files are links and big images.
_cursor_builder = executable('andromeda-build-cursors',
  sources: files('cursors/build_cursors.cpp'),
  dependencies: [librsvg_dep, cairo_dep, gobject_dep],
  build_by_default: true,
)
meson.add_install_script(_cursor_builder, get_option('datadir') / 'icons',
  files('cursors/Glass.svg', 'cursors/Ink.svg', 'cursors/Nib.svg', 'cursors/Orbit.svg', 'cursors/Outline.svg',
    'cursors/Pearl.svg'),
)

install_subdir(_assets_dir,
  install_dir: get_option('datadir') / 'noctalia' / 'assets',
  strip_directory: true,
  exclude_files: ['dev.andromeda.Settings.desktop', 'dev.andromeda.Annotator.desktop', 'dev.andromeda.Activity.desktop'],
)

install_data(
  'data/andromeda-shell.portal',
  install_dir: get_option('datadir') / 'xdg-desktop-portal' / 'portals',
)
install_data(
  'data/org.freedesktop.impl.portal.desktop.andromeda.shell.service',
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
)
install_data(
  _desk_ui_sp.get_variable('desk_ui_asset_desktop_entries'),
  install_dir: get_option('datadir') / 'applications',
)

install_data(
  _desk_ui_sp.get_variable('desk_ui_asset_app_icons'),
  install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps',
)

if build_tests
  wayland_server_dep = dependency('wayland-server')

  _wlr_screencopy_test_server_h = custom_target('wlr-screencopy-unstable-v1-test-server-header',
    input: 'protocols/wlr-screencopy-unstable-v1.xml',
    output: 'wlr-screencopy-unstable-v1-test-server-protocol.h',
    command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
  )

  _idle_test_server_h = custom_target('ext-idle-notify-v1-test-server-header',
    input: wayland_protos_dir / 'staging/ext-idle-notify/ext-idle-notify-v1.xml',
    output: 'ext-idle-notify-v1-test-server-protocol.h',
    command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
  )

  _core_test_groups = {
    'settings': [
      'android_info',
      'app_access',
      'first_start_state',
      'gesture_choices',
      'idle_times',
      'launcher_setting_rows',
      'launcher_settings',
      'path_browse',
      'settings_agents',
      'settings_choices',
      'settings_day_pictures',
      'settings_duration_choices',
      'settings_games',
      'settings_layout',
      'settings_pages',
      'settings_proxy',
      'settings_reachable_rows',
      'settings_rows_generated',
      'settings_rows_roundtrip',
      'settings_scopes',
      'settings_search',
      'settings_tile_open',
      'settings_update_problem',
      'window_rule_choices',
    ],
    'displays': [
      'andromeda_keyboard_backend',
      'andromeda_physical_displays',
      'andromeda_workspace_slide',
      'desktop_layout_switch',
      'ext_toplevel_capture_target',
      'global_shortcuts_page_state',
      'global_shortcuts_session_state',
      'keyboard_layout_label',
      'monitor_selector',
      'panel_edge_placement',
      'panel_lifecycle',
      'panel_slot',
      'settings_color_profiles',
      'settings_display_models',
      'settings_displays',
      'settings_windows_page',
      'surface_blur_region',
      'surface_presence',
      'surface_rest',
      'surface_scale_drain',
      'surface_state_commit',
      'toplevel_thumbnail_capture',
      'wayland_output_scale',
      'window_minimize_state',
      'window_switcher_membership',
    ],
    'config': [
      'change_journal',
      'config_animation_move',
      'config_hand_edit',
      'config_migration',
      'config_notices',
      'config_override_mutation',
      'config_path_resolution',
      'config_reload_readers',
      'config_scale_seed',
      'config_schema_roundtrip',
      'config_system_layer',
      'config_wallpaper_batch',
      'config_wallpaper_precedence',
      'config_watch_echo',
      'config_widget',
      'dconf_read',
      'legacy_home_move',
      'safe_mode',
      'state_store',
    ],
    'plugins': [
      'plugin_bindings',
      'plugin_catalog',
      'plugin_cpu_allowance',
      'plugin_file_privacy',
      'plugin_git_export',
      'plugin_i18n',
      'plugin_lifecycle',
      'plugin_manifest',
      'plugin_permissions',
      'plugin_process',
      'plugin_source_locks',
      'plugin_source_paths',
      'plugin_update_timer',
    ],
    'notifications': [
      'app_mutes',
      'bluetooth_pairing_notice',
      'lock_notice_groups',
      'notification_dnd',
      'notification_filter',
      'notification_history_dismiss',
      'notification_history_encryption',
      'notification_history_image_bounds',
      'notification_history_utf8',
      'notification_inline_reply',
      'notification_internal_history',
      'notification_kind',
      'notification_link',
      'notification_owner_model',
      'notification_popup',
      'notification_settings_page',
      'app_call',
      'one_alert',
      'verification_code',
      'workspace_alert_service',
    ],
    'dock': [
      'bar_shown_lanes',
      'capsule_group_lane_override',
      'capsule_group_reconcile',
      'capsule_group_style_persist',
      'dock_drag_hold',
      'dock_drop_launch',
      'dock_edge_overlap',
      'dock_launch_nobus',
      'dock_panel',
      'dock_shelf',
      'dock_shelf_press',
      'dock_slide',
      'island_lanes',
      'widget_action',
    ],
    'calendar': [
      'bikram_sambat',
      'caldav_client',
      'calendar_cache_permissions',
      'calendar_credential_store',
      'calendar_discovery_state',
      'calendar_late_cache',
      'calendar_local_edit',
      'calendar_reminder_monitor',
      'calendar_reminders',
      'calendar_stale_refresh',
      'calendar_view_passed_event',
      'event_edit',
      'event_link',
      'event_merge',
      'google_client_calendar_list',
      'google_client_reminders',
      'ical_parser',
      'time_format',
      'time_locale',
      'vdir_reader',
    ],
    'theme': [
      'accent_pick',
      'desktop_theme',
      'font_family_catalog',
      'palette_tone',
      'scheme_follow',
      'shell_palette',
      'system_font',
      'theme_controller_model',
      'theme_freeze_switch',
      'theme_package',
      'theme_resolve',
      'theme_shell_mode',
      'theme_store',
      'theme_switch_model',
      'token_slots',
    ],
    'notes-and-clipboard': [
      'clipboard_persistence_model',
      'clipboard_storage_permissions',
      'note_reminders',
      'notes_card',
      'notes_card_model',
      'notes_service',
      'secret_service_state',
      'secret_store',
      'security_primitives',
    ],
    'desktop-widgets': [
      'battery_card_model',
      'card_glass',
      'clock_model',
      'day_card_model',
      'depth_front',
      'desktop_icon_places',
      'desktop_widget_output',
      'editor_looks',
      'focus_card_model',
      'glass_group',
      'list_reflow',
      'music_card_model',
      'new_card_models',
      'photo_card_model',
      'quick_card_model',
      'wallpaper_depth',
      'wallpaper_library',
      'wallpaper_scan_symlink',
      'weather_card_model',
      'widget_grid',
      'widget_layout',
    ],
    'live-activity': [
      'alarm',
      'alarm_service',
      'away_module',
      'came_back',
      'center_pick',
      'countdown',
      'countdown_service',
      'finished_downloads',
      'focus',
      'focus_module',
      'focus_timer',
      'focus_triggers',
      'live_places',
      'live_rest_faces',
      'live_rest_plan',
      'live_timer_face',
      'stats_pick',
      'timer_card',
    ],
    'accessibility': [
      'accessible_tree',
      'caption_text',
      'copy_text',
      'fcitx_status',
      'glyph_change_render',
      'i18n_language_tag',
      'i18n_supported_languages',
      'joined_letters_render',
      'live_captions',
      'osk_model',
      'osk_render',
      'picture_read',
      'picture_text_settings',
      'privacy_capture_classification',
      'read_aloud',
      'screen_flash_limit',
      'speech_models',
      'speech_settings',
      'voice_typing',
    ],
    'auth-and-session': [
      'auth_layout',
      'away_cameras',
      'clock_style',
      'display_manager',
      'expired_password',
      'face_auth_machine',
      'fingerprint_auth_machine',
      'greeting_line',
      'greeting_style',
      'lock_before_sleep',
      'lock_eye',
      'lock_eye_mind',
      'lock_hint_render',
      'lock_picture_render',
      'lock_row_render',
      'logo_mark',
      'logo_motion',
      'pam_fingerprint',
      'password_peek',
      'polkit_helper_turn',
      'power_inhibitors',
      'refused_sleep',
      'screen_off_lock',
      'session_action_runner',
      'session_outdated',
      'still_front',
    ],
    'audio': [
      'andromeda_audio_provider',
      'audio_default_requests',
      'audio_glyphs',
      'audio_media_class',
      'audio_profile_intents',
      'audio_route_selection',
      'away_profiles',
      'hdmi_audio_switch',
      'mpris_blacklist',
      'pipewire_error',
      'sound_alert',
      'speaker_sound',
    ],
    'network': [
      'bluetooth_uuid_names',
      'enterprise_cert_store',
      'enterprise_certificate',
      'enterprise_credentials',
      'enterprise_failure',
      'hotspot_clients',
      'hotspot_state',
      'iwd_diagnostics',
      'link_commands',
      'location_service',
      'network_backend',
      'network_display',
      'network_manager_security',
      'network_qr',
      'nm_vpn_secrets',
      'qr_scan',
      'vpn_files',
      'vpn_keeper',
      'wifi_join_form',
      'wifi_search',
    ],
    'system': [
      'activity_grouping',
      'activity_sample',
      'ambient_brightness',
      'app_energy_log',
      'app_opened_log',
      'background_activity',
      'background_warning_state',
      'battery_health',
      'battery_history',
      'battery_hook_state',
      'battery_tone',
      'battery_warning_threshold',
      'brightness_schedule',
      'cache_limits',
      'cpu_freq',
      'cpu_stat',
      'cpu_temp_sensor',
      'dimmed_levels',
      'disk_mounts',
      'game_tools',
      'idle_dim',
      'screen_activity_log',
      'screen_on_time',
      'system_monitor_service',
      'upower_device_catalog',
    ],
    'app-catalog': [
      'app_graphics',
      'desktop_entry_launch',
      'desktop_entry_symlink',
      'desktop_entry_watch',
      'desktop_file_consent',
      'format_units',
      'freedesktop_key_file',
      'launch_files',
      'launcher_entries',
      'screen_time_store',
      'tray_identifier',
      'tray_theme_path_index',
      'uri',
      'uri_codec',
      'xdg_autostart',
    ],
    'core': [
      'agent_list',
      'async_file_writer',
      'blocking_pool',
      'child_signals',
      'cli_help',
      'cli_parse',
      'crash_records',
      'frozen_end',
      'ipc_service',
      'latest_request_model',
      'log',
      'pipe_io',
      'process',
      'service_host',
      'service_readiness',
      'setup_client',
      'setup_folder_model',
      'setup_import_model',
      'setup_steps_model',
      'setup_words',
      'shared_worker',
      'signal',
      'string_utils',
      'systemd_unit_name',
      'update_run',
    ],
    'input-and-controls': [
      'button_layout',
      'chrome_hiding',
      'chrome_transition',
      'context_menu_popup',
      'control_motion',
      'dialog_request',
      'grid_item_cursor',
      'input_area',
      'input_bidi',
      'input_dispatcher',
      'input_late_paste',
      'input_password_mode',
      'input_readline_shortcuts',
      'key_chord_names',
      'multi_click',
      'popup_glass_motion',
      'reorder_drag',
      'scroll_view_motion',
      'scrollbar_geometry',
      'shell_focus',
      'tab_strip',
      'touch_fingers',
      'ui_tree_reconciler',
      'virtual_grid_view_gesture',
      'virtual_list_view',
    ],
    'render': [
      'animation_manager',
      'bounded_cache',
      'cairo_text_renderer',
      'damage_region',
      'galaxy_render',
      'gpu_cache_release',
      'ico_decoder',
      'icon_color_scheme',
      'icon_resolver',
      'icon_resolver_cache',
      'image_file_loader_data_uri',
      'image_load',
      'image_orientation',
      'image_source_log',
      'jxl_decoder',
      'live_art',
      'live_motion',
      'live_pace',
      'live_render',
      'live_svg',
      'node_paint_order',
      'offscreen_render',
      'pixel_snap',
      'pixel_stream_client',
      'render_occlusion',
      'rounded_rect_region',
      'texture_parking',
      'texture_retry',
      'webp_decoder',
      'zoom_pan',
    ],
    'layout': [
      'flex_layout',
      'layout_measure_reuse',
      'selection_list',
    ],
  }

  _separate_core_tests = [
    'wayland_toplevels_identity',
    'pam_authenticator',
    'color_profile',
    'clipboard_service',
    'hook_manager',
    'app_identity',
    'dock_pinned_apps',
  ]
  # The tests of one feature: they link its library and the shared layers, no other feature.
  _feature_test_names = {
    'agents': [
      'agent_panels',
    ],
    'bar': [
      'bar_eye_mind',
      'bar_fixed_start',
      'bar_frost',
      'bar_ink',
      'bar_scrim',
      'bar_symbol_margin',
      'bar_width_motion',
      'island_dot_window',
      'app_island_motion',
      'app_menu_rows',
      'dock_pill_motion',
      'taskbar_widget',
      'widget_definition',
      'widget_settings_schema',
      'workspaces_widget',
    ],
    'captions': [
      'captions_places',
    ],
    'capture': [
      'screenshot_ipc_request',
      'screen_text',
    ],
    'control-center': [
      'control_center_devices',
      'control_center_quick',
      'control_center_tiles',
      'upower_charge_limit',
      'wifi_other_form',
    ],
    'desktop-layer': [
      'desktop_icon_name',
      'tidy_up',
      'widget_catalogue',
      'widget_edit_session',
      'widget_menu',
      'widget_edit_view',
      'widget_style',
      'widget_style_panel',
    ],
    'dock': [
      'dock_launch',
      'dock_preview',
      'dock_state',
    ],
    'greeter-sync': [
      'greeter_appearance_sync',
    ],
    'island': [
      'banner_corner',
      'island_queue',
      'island_morph',
      'island_lane_layout',
      'island_banner_swap',
      'island_banner_swipe',
      'island_privacy_rows',
    ],
    'large-text': [
      'large_text',
    ],
    'launcher': [
      'app_provider_typo',
      'command_provider',
      'default_apps',
      'desktop_entry_localization',
      'dmenu_exec',
      'dmenu_ipc',
      'emoji_provider',
      'files_provider',
      'launcher_category_state',
      'launcher_full_look',
      'launcher_panel_pick',
      'launcher_sheet',
      'math_provider',
      'menu_provider',
      'plugin_launcher_provider',
      'quicklink_provider',
      'script_provider',
      'snippet_panel',
      'snippet_provider',
      'store_provider',
      'typed_path',
      'window_provider',
    ],
    'lock-screen': [
      'greetd_conversation_model',
      'lock_call_card',
      'lock_timer_card',
      'lock_reason_hint',
      'lock_lifecycle',
      'password_attempt_model',
      'password_pause',
      'password_requirement',
      'lock_client_state',
      'unlock_fade',
      'lock_recovery',
      'lock_prompt_hint',
      'lock_free_layout',
      'lockscreen_session_actions',
    ],
    'notification-center': [
      'notification_center_panel',
      'notification_center_model',
    ],
    'polkit': [
      'askpass_request',
      'auth_dialog_state',
    ],
    'session': [
      'session_end_blockers',
      'session_end_phase',
    ],
    'shelf': [
      'shelf',
    ],
    'stats': [
      'stats_card',
    ],
    'switcher': [
      'window_switcher_mode',
      'window_switcher_shortcut_state',
    ],
    'wallpaper': [
      'wallpaper_day',
      'wallpaper_external_outputs',
      'wallpaper_shuffle_state',
    ],
  }

  _launcher_model_test_names = [
    'launcher_actions',
    'launcher_view',
    'search_broker',
    'search_ranker',
    'web_links',
  ]

  # The settings of the shared layers, and of the bar for its own tests.
  _test_feature_lists = {}
  foreach _name, _args : {'shared': [], 'bar': ['-DWITH_BAR_WIDGETS']}
    _test_feature_lists += {_name: static_library('test_feature_list_' + _name,
      sources: files('tests/feature_list.cpp') + _protocol_headers,
      dependencies: _noctalia_dependencies,
      include_directories: _noctalia_inc,
      cpp_args: _noctalia_cpp_args + _args,
      build_by_default: false,
    )}
  endforeach

  _group_test_options = _desk_ui_sp.get_variable('desk_group_test_options')
  _group_test_args = _quick_args + _desk_ui_sp.get_variable('desk_group_test_args')

  # As _feature_pch_dep, with the flags of a test program.
  _test_pch_dep = declare_dependency()
  if _shared_pch
    _test_pch_lib = static_library('pch-test',
      sources: files('pch/empty.cpp') + _protocol_headers,
      dependencies: noctalia_core_dep.partial_dependency(compile_args: true, includes: true, sources: true),
      override_options: _group_test_options,
      pic: false,
      cpp_args: [_group_test_args, _quick_pch_args],
      cpp_pch: 'pch/std.h',
      build_by_default: false,
    )
    _test_pch_dep = declare_dependency(
      sources: custom_target('pch-test-stamp', input: _test_pch_lib, output: 'pch-test-stamp.h', command: ['touch', '@OUTPUT@']),
      include_directories: _test_pch_lib.private_dir_include(),
      compile_args: (_clang_build
        ? ['-include-pch', meson.current_build_dir() / 'libpch-test.a.p' / 'std.h.pch']
        : ['-fpch-preprocess', '-Winvalid-pch', '-include', 'std.h']) + ['-include', 'pch-test-stamp.h'],
    )
  endif

  _test_groups = []
  _no_test_pch = declare_dependency()
  foreach _subject, _names : _core_test_groups
    _test_groups += [['test-core-' + _subject, noctalia_core_dep, _names, '', _no_test_pch]]
  endforeach
  _test_groups += [
    # Fewer definitions than the other tests: GCC refuses their precompiled header.
    ['test-launcher-model', launcher_model_dep, _launcher_model_test_names, 'launcher', _no_test_pch],
    ['', noctalia_core_dep, _separate_core_tests, '', _no_test_pch],
  ]
  _feature_tests = {}
  foreach _feature, _lib : _feature_libs
    _list = _test_feature_lists.get(_feature, _test_feature_lists['shared'])
    # Links the whole feature with the shared layers alone: a use of another feature is an undefined symbol.
    _feature_tests += {_feature: [executable(_feature + '-alone',
      sources: files('tests/feature_alone.cpp'),
      link_whole: _lib,
      link_with: _list,
      dependencies: shell_base_test_dep,
    )]}
    _test_groups += [[
      'test-' + _feature,
      declare_dependency(link_with: [_lib, _list], dependencies: shell_base_test_dep),
      _feature_test_names.get(_feature, []), _feature, _test_pch_dep,
    ]]
  endforeach
  _group_test_exes = []
  foreach _test_group : _test_groups
    _program = _test_group[0]
    _test_dep = _test_group[1]
    _suite = _test_group[3]
    _names = []
    _sources = []
    foreach test_name : _test_group[2]
      if test_name == 'plugin_git_export' and not git_program.found()
        continue
      endif
      _names += [test_name]
      _sources += files('tests' / (test_name + '_test.cpp'))
    endforeach
    if _names.length() == 0
      continue
    endif

    if _program != ''
      _dispatcher = configure_file(
        input: _desk_ui_sp.get_variable('desk_test_main'),
        output: _program + '.cpp',
        configuration: {'TEST_NAMES': '"' + '", "'.join(_names) + '"'},
      )
      if _program == 'test-core-layout'
        _sources += files('tests/null_texture_manager.cpp')
      endif
      test_exe = executable(_program, _sources, _dispatcher,
        dependencies: [_test_dep, _test_group[4]],
        override_options: _group_test_options,
        cpp_args: _group_test_args,
      )
      _group_test_exes += [test_exe]
      if _suite != ''
        _feature_tests += {_suite: _feature_tests.get(_suite, []) + [test_exe]}
      endif
    endif

    foreach test_name : _names
      if _program == ''
        test_exe = executable(test_name + '_test',
          sources: files('tests' / (test_name + '_test.cpp')),
          dependencies: test_name == 'color_profile' ? [_test_dep, dependency('zlib')] : [_test_dep],
          override_options: ['b_ndebug=false'],
          cpp_args: _quick_args,
        )
      endif
      test_args = _program == '' ? [] : [test_name]
      if test_name == 'app_access' or test_name == 'desktop_entry_localization' or test_name == 'emoji_provider' or test_name == 'launcher_settings' or test_name == 'settings_reachable_rows' or test_name == 'settings_search'
        test_args += [_assets_dir]
      elif test_name == 'live_render'
        test_args += [meson.project_source_root() / 'tests' / 'live_wallpaper']
      elif test_name == 'setup_words'
        test_args += [_assets_dir]
      elif test_name == 'theme_package'
        test_args += [meson.project_source_root() / 'protocols' / 'theme-vocabulary.toml']
      elif test_name == 'settings_scopes'
        test_args += [meson.project_source_root() / 'protocols' / 'settings-scopes.toml']
      elif test_name == 'i18n_supported_languages'
        test_args += [_assets_dir / 'translations']
      elif test_name == 'settings_rows_generated'
        test_args += [
          meson.project_source_root() / 'tests' / 'settings_rows_generated' / 'hand_written_rows.tsv',
          _assets_dir / 'translations' / 'en.json',
          meson.project_source_root() / 'tests' / 'settings_rows_generated' / 'hand_written_allowed.tsv',
        ]
      endif
      # render_occlusion: 12800 GPU renders with readback; ~40 s on a debug build, more on llvmpipe.
      # desktop_layout_switch: every run of three layout picks, twice; 23 s on a debug build with nothing else running.
      # live_art: every live wallpaper frame by frame on the CPU; 21 s with nothing else running.
      test(test_name, test_exe, args: test_args, depends: test_name == 'math_provider' ? [noctalia_calc_module] : [],
        timeout: {'render_occlusion': 240, 'desktop_layout_switch': 90, 'live_art': 120}.get(test_name, 30), suite: _suite)
    endforeach
  endforeach
  foreach _feature, _exes : _feature_tests
    alias_target(_feature + '-tests', _exes, noctalia_calc_module)
  endforeach
  test('test_symbol_clashes', find_program('python3'),
    args: [_desk_ui_sp.get_variable('desk_test_symbol_clashes'), find_program('nm').full_path()] + _group_test_exes,
    timeout: 120,
  )

  # Greeter mode's client of greetd is in no test library.
  greetd_client_test_exe = executable('greetd_client_test',
    sources: files('tests/greetd_client_test.cpp', 'src/greeter/greetd_client.cpp'),
    include_directories: _noctalia_inc,
    dependencies: [desk_ui_dep, desk_system_dep, nlohmann_dep],
    cpp_args: _noctalia_cpp_args,
    override_options: ['b_ndebug=false'],
  )
  test('greetd_client', greetd_client_test_exe)

  fake_nvml = shared_library('nvidia-ml',
    sources: files('tests/system_monitor_sleep/fake_nvml.cpp'),
    soversion: '1',
    build_by_default: false,
  )
  fake_nvml_env = environment()
  fake_nvml_env.prepend('LD_LIBRARY_PATH', meson.current_build_dir())
  system_monitor_sleep_test_exe = executable('system_monitor_sleep_test',
    sources: files('tests/system_monitor_sleep_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  test('system_monitor_sleep', system_monitor_sleep_test_exe, depends: fake_nvml, env: fake_nvml_env, timeout: 30)

  slow_calc_module = shared_module('slow-calc',
    sources: files('tests/calculation_worker/slow_calc.cpp'),
    dependencies: noctalia_core_dep.partial_dependency(includes: true),
    name_prefix: '',
    build_by_default: false,
  )
  calculation_worker_test_exe = executable('calculation_worker_test',
    sources: files('tests/calculation_worker_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  test('calculation_worker', calculation_worker_test_exe, args: [slow_calc_module], timeout: 30)

  askpass_client_test_exe = executable('askpass_client_test',
    sources: files('tests/askpass_client_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  test('askpass_client', askpass_client_test_exe, args: [askpass_exe], depends: [askpass_exe])

  lock_helper_test_exe = executable('lock_helper_test',
    sources: files('tests/lock_helper_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  test('lock_helper', lock_helper_test_exe,
    args: [noctalia_exe, meson.current_source_dir() / 'tests' / 'lock_helper'],
    depends: [noctalia_exe, noctalia_shell_module],
    timeout: 60,
  )
  test('display_gone_at_start', find_program('python3'),
    args: [meson.project_source_root() / '..' / 'tests' / 'display_gone_at_start_test.py', noctalia_exe, 'lock'],
    depends: [noctalia_exe, noctalia_shell_module],
    timeout: 60,
  )

  screencopy_connection_isolation_exe = executable('screencopy_connection_isolation_test',
    sources: files('tests/screencopy_connection_isolation_test.cpp') + [_wlr_screencopy_test_server_h, _wlr_screencopy_code],
    dependencies: [noctalia_core_dep, wayland_server_dep],
    override_options: ['b_ndebug=false'],
  )
  test('screencopy_connection_isolation', screencopy_connection_isolation_exe)

  capture_session_test_exe = executable('capture_session_test',
    sources: files(
      'tests/capture_session_test.cpp', 'src/capture/capture_session.cpp', 'src/capture/capture_session_owner.cpp'
    ),
    include_directories: include_directories('src'),
    dependencies: desk_ui_dep.partial_dependency(includes: true),
    override_options: ['b_ndebug=false'],
  )
  test('capture_session', capture_session_test_exe)

  capture_selection_test_exe = executable('capture_selection_test',
    sources: files('tests/capture_selection_test.cpp', 'src/capture/capture_selection.cpp'),
    include_directories: include_directories('src'),
    override_options: ['b_ndebug=false'],
  )
  test('capture_selection', capture_selection_test_exe)

  capture_preview_test_exe = executable('capture_preview_test',
    sources: files('tests/capture_preview_test.cpp', 'src/capture/capture_preview.cpp'),
    include_directories: include_directories('src'),
    override_options: ['b_ndebug=false'],
  )
  test('capture_preview', capture_preview_test_exe)

  page_stitcher_test_exe = executable('page_stitcher_test',
    sources: files('tests/page_stitcher_test.cpp', 'src/capture/page_stitcher.cpp'),
    include_directories: include_directories('src'),
    override_options: ['b_ndebug=false', 'optimization=2'],
  )
  test('page_stitcher', page_stitcher_test_exe)

  page_scroller_test_exe = executable('page_scroller_test',
    sources: files('tests/page_scroller_test.cpp', 'src/capture/page_scroller.cpp'),
    include_directories: include_directories('src'),
    override_options: ['b_ndebug=false'],
  )
  test('page_scroller', page_scroller_test_exe)

  recording_state_test_exe = executable('recording_state_test',
    sources: files('tests/recording_state_test.cpp', 'src/capture/recording_state.cpp'),
    include_directories: include_directories('src'),
    override_options: ['b_ndebug=false'],
  )
  test('recording_state', recording_state_test_exe)

  recording_controls_layout_test_exe = executable('recording_controls_layout_test',
    sources: files('tests/recording_controls_layout_test.cpp', 'src/capture/recording_controls_layout.cpp'),
    include_directories: include_directories('src'),
    override_options: ['b_ndebug=false'],
  )
  test('recording_controls_layout', recording_controls_layout_test_exe)

  recording_timeline_test_exe = executable('recording_timeline_test',
    sources: files('tests/recording_timeline_test.cpp', 'src/capture/recording_timeline.cpp'),
    include_directories: include_directories('src'),
    override_options: ['b_ndebug=false'],
  )
  test('recording_timeline', recording_timeline_test_exe)

  recording_parts_test_exe = executable('recording_parts_test',
    sources: files('tests/recording_parts_test.cpp', 'src/capture/recording_parts.cpp'),
    include_directories: include_directories('src'),
    override_options: ['b_ndebug=false'],
  )
  test('recording_parts', recording_parts_test_exe)

  # Both skip without x264enc or ffmpeg.
  recording_pipeline_test_exe = executable('recording_pipeline_test',
    sources: files('tests/recording_pipeline_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  # Its limits are wall-clock milliseconds, which the tests beside it would use up.
  test('recording_pipeline', recording_pipeline_test_exe, timeout: 60, is_parallel: false)

  recording_export_test_exe = executable('recording_export_test',
    sources: files('tests/recording_export_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  test('recording_export', recording_export_test_exe, timeout: 60)

  gif_writer_test_exe = executable('gif_writer_test',
    sources: files('tests/gif_writer_test.cpp', 'src/capture/gif_writer.cpp'),
    include_directories: include_directories('src'),
    override_options: ['b_ndebug=false'],
  )
  test('gif_writer', gif_writer_test_exe)

  if zxing_dep.found()
    code_reader_test_exe = executable('code_reader_test',
      sources: files('tests/code_reader_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('code_reader', code_reader_test_exe, depends: [andromeda_codes_module], timeout: 120)
  endif

  color_reader_test_exe = executable('color_reader_test',
    sources: files('tests/color_reader_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  test('color_reader', color_reader_test_exe)

  png_encoder_test_exe = executable('png_encoder_test',
    sources: files('tests/png_encoder_test.cpp'),
    dependencies: desk_ui_dep,
    override_options: ['b_ndebug=false'],
  )
  test('png_encoder', png_encoder_test_exe)

  speaker_auto_mute_exe = executable('speaker_auto_mute_test',
    sources: files('tests/speaker_auto_mute_test.cpp', 'src/pipewire/speaker_auto_mute.cpp'),
    dependencies: desk_ui_dep.partial_dependency(includes: true),
    include_directories: include_directories('.', 'src'),
    link_args: ['-Wl,--wrap=open,--wrap=open64,--wrap=ioctl,--wrap=close'],
    override_options: ['b_ndebug=false'],
  )
  test('speaker_auto_mute', speaker_auto_mute_exe)

  idle_manager_exe = executable('idle_manager_test',
    sources: files('tests/idle_manager_test.cpp') + [_idle_test_server_h],
    dependencies: [noctalia_core_dep, wayland_server_dep],
    override_options: ['b_ndebug=false'],
  )
  test('idle_manager', idle_manager_exe)

  presence_watch_exe = executable('presence_watch_test',
    sources: files('tests/presence_watch_test.cpp'),
    dependencies: [noctalia_core_dep],
    override_options: ['b_ndebug=false'],
  )
  test('presence_watch', presence_watch_exe)

  test('design_lint', find_program('python3'),
    args: [meson.project_source_root() / '..' / 'docs' / 'design' / 'design_lint.py', '--root', meson.project_source_root() / '..'])

  brightness_service_exe = executable('brightness_service_test',
    sources: files('tests/brightness_service_test.cpp'),
    dependencies: [noctalia_core_dep, wayland_server_dep],
    override_options: ['b_ndebug=false'],
  )
  test('brightness_service', brightness_service_exe, timeout: 60)

  secret_collection_probe_integration_exe = executable('secret_collection_probe_integration_test',
    sources: files('tests/secret_collection_probe_integration_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  tray_registration_integration_exe = executable('tray_registration_integration_test',
    sources: files('tests/tray_registration_integration_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  fingerprint_integration_exe = executable('fingerprint_authenticator_integration_test',
    sources: files('tests/fingerprint_authenticator_integration_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  biometric_enrollment_integration_exe = executable('biometric_enrollment_integration_test',
    sources: files('tests/biometric_enrollment_integration_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  dbus_run_session = find_program('dbus-run-session', required: false)
  if dbus_run_session.found()
    manual_hibernate_exe = executable('manual_hibernate_integration_test',
      sources: files('tests/manual_hibernate_integration_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('manual_hibernate_integration', dbus_run_session,
      args: [
        '--', 'sh', '-c',
        'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
        'sh', manual_hibernate_exe.full_path(),
      ],
      depends: manual_hibernate_exe,
    )
    firmware_runner_exe = executable('firmware_reboot_integration_test',
      sources: files('tests/firmware_reboot_integration_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('firmware_reboot_integration', dbus_run_session,
      args: [
        '--', 'sh', '-c',
        'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
        'sh', firmware_runner_exe.full_path(),
      ],
      depends: firmware_runner_exe,
    )
    native_media_present_exe = executable('native_media_present_test',
      sources: files('tests/native_media_present_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('native_media_present', dbus_run_session,
      args: ['--', native_media_present_exe.full_path()], depends: native_media_present_exe,
    )
    mpris_next_track_exe = executable('mpris_next_track_test',
      sources: files('tests/mpris_next_track_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('mpris_next_track', dbus_run_session,
      args: ['--', mpris_next_track_exe.full_path()], depends: mpris_next_track_exe,
    )
    test('secret_collection_probe_integration',
      dbus_run_session,
      args: ['--', secret_collection_probe_integration_exe.full_path()],
      depends: secret_collection_probe_integration_exe,
    )
    proxy_module_exe = executable('proxy_module_test',
      sources: files('tests/proxy_module_test.cpp'),
      include_directories: include_directories('.'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('proxy_module', dbus_run_session,
      args: [
        '--config-file=' + meson.current_source_dir() / '..' / 'tests' / 'e2e' / 'private-bus.conf',
        '--', proxy_module_exe.full_path(),
      ],
      depends: proxy_module_exe,
    )
    desktop_file_ops_exe = executable('desktop_file_ops_test',
      sources: files('tests/desktop_file_ops_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('desktop_file_ops', dbus_run_session,
      args: ['--', desktop_file_ops_exe.full_path()],
      depends: desktop_file_ops_exe,
      timeout: 60,
    )
    dock_launch_bus_exe = executable('dock_launch_bus_test',
      sources: files('tests/dock_launch_bus_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('dock_launch_bus', dbus_run_session,
      args: ['--', dock_launch_bus_exe.full_path()],
      depends: dock_launch_bus_exe,
    )
    secret_service_prompt_integration_exe = executable('secret_service_prompt_integration_test',
      sources: files('tests/secret_service_prompt_integration_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('secret_service_prompt_integration',
      dbus_run_session,
      args: ['--', secret_service_prompt_integration_exe.full_path()],
      depends: secret_service_prompt_integration_exe,
    )
    polkit_owner_exe = executable('polkit_owner_integration_test',
      sources: files('tests/polkit_owner_integration_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('polkit_owner_integration', dbus_run_session,
      args: [
        '--', 'sh', '-c',
        'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
        'sh', polkit_owner_exe.full_path(),
      ],
      depends: polkit_owner_exe,
    )
    polkit_queue_exe = executable('polkit_queue_integration_test',
      sources: files('tests/polkit_queue_integration_test.cpp'),
      include_directories: include_directories('.'),
      dependencies: desk_system_dep,
      link_args: ['-Wl,--wrap=access,--wrap=connect'],
      override_options: ['b_ndebug=false'],
    )
    test('polkit_queue_integration', dbus_run_session,
      args: [
        '--', 'sh', '-c',
        'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
        'sh', polkit_queue_exe.full_path(),
      ],
      depends: polkit_queue_exe,
    )
    foreach name : [
      'bluetooth_adapter',
      'bluetooth_agent',
      'hibernate_trial',
      'inhibit_portal',
      'screensaver_inhibit',
      'software_update_check',
    ]
      _system_test_exe = executable(name + '_integration_test',
        sources: files('tests/' + name + '_integration_test.cpp'),
        include_directories: include_directories('.'),
        dependencies: desk_system_dep,
        override_options: ['b_ndebug=false'],
      )
      test(name + '_integration', dbus_run_session,
        args: [
          '--', 'sh', '-c',
          'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
          'sh', _system_test_exe.full_path(),
        ],
        depends: _system_test_exe,
      )
    endforeach
    location_agent_integration_exe = executable('location_agent_integration_test',
      sources: files('tests/location_agent_integration_test.cpp'),
      include_directories: include_directories('.'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('location_agent_integration',
      dbus_run_session,
      args: ['--', location_agent_integration_exe.full_path()],
      depends: location_agent_integration_exe,
    )
    name_owner_watch_integration_exe = executable('name_owner_watch_integration_test',
      sources: files('tests/name_owner_watch_integration_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('name_owner_watch_integration',
      dbus_run_session,
      args: ['--', name_owner_watch_integration_exe.full_path()],
      depends: name_owner_watch_integration_exe,
    )
    foreach mode : ['registration', 'discovery', 'vanished', 'connections', 'takeover']
      test('tray_' + mode + '_integration',
        dbus_run_session,
        args: ['--', tray_registration_integration_exe.full_path(), mode],
        depends: tray_registration_integration_exe,
      )
    endforeach
    gnome_keyring_daemon = find_program('gnome-keyring-daemon', required: false)
    if gnome_keyring_daemon.found()
      keyring_login_unlock_exe = executable('keyring_login_unlock_integration_test',
        sources: files('tests/keyring_login_unlock_integration_test.cpp'),
        dependencies: noctalia_core_dep,
        override_options: ['b_ndebug=false'],
      )
      # Starts the daemon the way pam_gnome_keyring does at login: --login with the password on stdin, then --start.
      test('keyring_login_unlock_integration',
        dbus_run_session,
        args: [
          '--', 'sh', '-c',
          'export HOME="$(mktemp -d)" && export XDG_DATA_HOME="$HOME/data" XDG_RUNTIME_DIR="$HOME/run" '
          + '&& mkdir -m 700 "$XDG_RUNTIME_DIR" && printf pw | "$1" --daemonize --login >/dev/null '
          + '&& "$1" --start --components=secrets >/dev/null && "$2"; rc=$?; rm -rf "$HOME"; exit $rc',
          'sh', gnome_keyring_daemon.full_path(), keyring_login_unlock_exe.full_path(),
        ],
        depends: keyring_login_unlock_exe,
      )
    endif
    test('fingerprint_authenticator_integration',
      dbus_run_session,
      args: [
        '--', 'sh', '-c',
        'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
        'sh', fingerprint_integration_exe.full_path(),
      ],
      depends: fingerprint_integration_exe,
    )
    test('biometric_enrollment_integration',
      dbus_run_session,
      args: [
        '--', 'sh', '-c',
        'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
        'sh', biometric_enrollment_integration_exe.full_path(),
      ],
      depends: biometric_enrollment_integration_exe,
    )
    gtk_menu_reload_integration_exe = executable('gtk_menu_reload_integration_test',
      sources: files('tests/gtk_menu_reload_integration_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('gtk_menu_reload_integration',
      dbus_run_session,
      args: ['--', gtk_menu_reload_integration_exe.full_path()],
      depends: gtk_menu_reload_integration_exe,
    )
    app_menu_integration_exe = executable('app_menu_integration_test',
      sources: files('tests/app_menu_integration_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('app_menu_integration',
      dbus_run_session,
      args: ['--', app_menu_integration_exe.full_path()],
      depends: app_menu_integration_exe,
    )
  endif

  bluetooth_property_integration_exe = executable('bluetooth_property_integration_test',
    sources: files('tests/bluetooth_property_integration_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  if dbus_run_session.found()
    test('bluetooth_property_integration',
      dbus_run_session,
      args: [
        '--', 'sh', '-c',
        'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
        'sh', bluetooth_property_integration_exe.full_path(),
      ],
      depends: bluetooth_property_integration_exe,
    )
  endif

  if dbus_run_session.found()
    action_outcomes_exe = executable('action_outcomes_test',
      sources: files('tests/action_outcomes_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('action_outcomes', dbus_run_session,
      args: [
        '--', 'sh', '-c',
        'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
        'sh', action_outcomes_exe.full_path(),
      ],
      depends: action_outcomes_exe,
    )
    app_updates_exe = executable('app_updates_test',
      sources: files('tests/app_updates_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('app_updates', dbus_run_session,
      args: [
        '--', 'sh', '-c',
        'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
        'sh', app_updates_exe.full_path(),
      ],
      depends: app_updates_exe,
    )
    accounts_service_exe = executable('accounts_service_test',
      sources: files('tests/accounts_service_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('accounts_service', find_program('sh'),
      args: [files('tests/accounts_service.sh'), accounts_service_exe.full_path()],
      depends: accounts_service_exe,
    )
    standalone_wireless_exe = executable('standalone_wireless_integration_test',
      sources: files('tests/standalone_wireless_integration_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('standalone_wireless_integration', dbus_run_session,
      args: [
        '--', 'sh', '-c',
        'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
        'sh', standalone_wireless_exe.full_path(),
      ],
      depends: standalone_wireless_exe,
    )
  endif

  if (dbus_run_session.found() and find_program('pipewire', required: false).found()
      and find_program('wireplumber', required: false).found())
    wireplumber_mono_exe = executable('wireplumber_mono_test',
      sources: files('tests/wireplumber_mono_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('wireplumber_mono', find_program('sh'),
      args: [files('tests/private_pipewire.sh'), wireplumber_mono_exe.full_path()],
      depends: wireplumber_mono_exe,
      timeout: 90,
    )
    pipewire_duck_exe = executable('pipewire_duck_test',
      sources: files('tests/pipewire_duck_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('pipewire_duck', find_program('sh'),
      args: [files('tests/private_pipewire.sh'), pipewire_duck_exe.full_path()],
      depends: pipewire_duck_exe,
      timeout: 90,
    )
    pipewire_wait_exe = executable('pipewire_wait_test',
      sources: files('tests/pipewire_wait_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('pipewire_wait', find_program('sh'),
      args: [files('tests/private_pipewire.sh'), pipewire_wait_exe.full_path()],
      depends: pipewire_wait_exe,
      timeout: 90,
    )
  endif

  if dbus_run_session.found()
    speech_client_exe = executable('speech_client_test',
      sources: files('tests/speech_client_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    # The bus has no service directories, so no real speech service is started.
    test('speech_client', dbus_run_session,
      args: [
        '--config-file=' + meson.project_source_root() / '..' / 'tests' / 'e2e' / 'private-bus.conf',
        '--', speech_client_exe.full_path(),
      ],
      depends: speech_client_exe,
    )

    shell_service_exe = executable('shell_service_test',
      sources: files('tests/shell_service_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('shell_service', dbus_run_session,
      args: [
        '--config-file=' + meson.project_source_root() / '..' / 'tests' / 'e2e' / 'private-bus.conf',
        '--', shell_service_exe.full_path(),
      ],
      depends: shell_service_exe,
    )

    wallpaper_bus_service_exe = executable('wallpaper_bus_service_test',
      sources: files('tests/wallpaper_bus_service_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('wallpaper_bus_service', dbus_run_session,
      args: [
        '--config-file=' + meson.project_source_root() / '..' / 'tests' / 'e2e' / 'private-bus.conf',
        '--', wallpaper_bus_service_exe.full_path(),
      ],
      depends: wallpaper_bus_service_exe,
    )

    accessibility_follow_exe = executable('accessibility_follow_test',
      sources: files('tests/accessibility_follow_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    # The bus has no service directories, so no real accessibility bus is started.
    test('accessibility_follow', dbus_run_session,
      args: [
        '--config-file=' + meson.project_source_root() / '..' / 'tests' / 'e2e' / 'private-bus.conf',
        '--', accessibility_follow_exe.full_path(),
      ],
      depends: accessibility_follow_exe,
    )
    accessibility_text_exe = executable('accessibility_text_test',
      sources: files('tests/accessibility_text_test.cpp'),
      dependencies: noctalia_core_dep,
      override_options: ['b_ndebug=false'],
    )
    test('accessibility_text', dbus_run_session,
      args: [
        '--config-file=' + meson.project_source_root() / '..' / 'tests' / 'e2e' / 'private-bus.conf',
        '--', accessibility_text_exe.full_path(),
      ],
      depends: accessibility_text_exe,
    )
  endif

  iwd_async_integration_exe = executable('iwd_async_integration_test',
    sources: files('tests/iwd_async_integration_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  if dbus_run_session.found()
    test('iwd_async_integration',
      dbus_run_session,
      args: [
        '--', 'sh', '-c',
        'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
        'sh', iwd_async_integration_exe.full_path(),
      ],
      depends: iwd_async_integration_exe,
    )
  endif

  wpa_async_integration_exe = executable('wpa_async_integration_test',
    sources: files('tests/wpa_async_integration_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  if dbus_run_session.found()
    test('wpa_async_integration',
      dbus_run_session,
      args: [
        '--', 'sh', '-c',
        'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
        'sh', wpa_async_integration_exe.full_path(),
      ],
      depends: wpa_async_integration_exe,
    )
  endif

  bluetooth_connect_pass_integration_exe = executable('bluetooth_connect_pass_integration_test',
    sources: files('tests/bluetooth_connect_pass_integration_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  if dbus_run_session.found()
    test('bluetooth_connect_pass_integration',
      dbus_run_session,
      args: [
        '--', 'sh', '-c',
        'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
        'sh', bluetooth_connect_pass_integration_exe.full_path(),
      ],
      depends: bluetooth_connect_pass_integration_exe,
      timeout: 60,
    )
  endif

  bluetooth_connection_notice_integration_exe = executable('bluetooth_connection_notice_integration_test',
    sources: files('tests/bluetooth_connection_notice_integration_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  if dbus_run_session.found()
    test('bluetooth_connection_notice_integration',
      dbus_run_session,
      args: [
        '--', 'sh', '-c',
        'export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"; exec "$1"',
        'sh', bluetooth_connection_notice_integration_exe.full_path(),
      ],
      depends: bluetooth_connection_notice_integration_exe,
      timeout: 60,
    )
  endif

  bus_caller_integration_exe = executable('bus_caller_integration_test',
    sources: files('tests/bus_caller_integration_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  if dbus_run_session.found()
    test('bus_caller_integration',
      dbus_run_session,
      args: ['--', bus_caller_integration_exe.full_path()],
      depends: bus_caller_integration_exe,
    )
  endif

  notification_portal_exe = executable('notification_portal_test',
    sources: files('tests/notification_portal_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  if dbus_run_session.found()
    test('notification_portal',
      dbus_run_session,
      args: ['--', notification_portal_exe.full_path()],
      depends: notification_portal_exe,
    )
  endif

  notification_reply_integration_exe = executable('notification_reply_integration_test',
    sources: files('tests/notification_reply_integration_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  if dbus_run_session.found()
    test('notification_reply_integration',
      dbus_run_session,
      args: ['--', notification_reply_integration_exe.full_path()],
      depends: notification_reply_integration_exe,
    )
  endif

  link_service_state_integration_exe = executable('link_service_state_integration_test',
    sources: files('tests/link_service_state_integration_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  if dbus_run_session.found()
    test('link_service_state_integration',
      dbus_run_session,
      args: ['--', link_service_state_integration_exe.full_path()],
      depends: link_service_state_integration_exe,
    )
  endif

  screensaver_uninhibit_integration_exe = executable('screensaver_uninhibit_integration_test',
    sources: files('tests/screensaver_uninhibit_integration_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  if dbus_run_session.found()
    test('screensaver_uninhibit_integration',
      dbus_run_session,
      args: ['--', screensaver_uninhibit_integration_exe.full_path()],
      depends: screensaver_uninhibit_integration_exe,
    )
  endif

  link_pairing_cancel_integration_exe = executable('link_pairing_cancel_integration_test',
    sources: files('tests/link_pairing_cancel_integration_test.cpp'),
    dependencies: noctalia_core_dep,
    override_options: ['b_ndebug=false'],
  )
  if dbus_run_session.found()
    test('link_pairing_cancel_integration',
      dbus_run_session,
      args: ['--', link_pairing_cancel_integration_exe.full_path()],
      depends: link_pairing_cancel_integration_exe,
    )
  endif

  config_validate_env = environment()
  config_validate_env.set('ANDROMEDA_CONFIG_HOME', meson.current_source_dir() / 'tests/config_validate/config-home')
  config_validate_env.set('NOCTALIA_STATE_HOME', meson.current_source_dir() / 'tests/config_validate/state-home')
  config_validate_env.set('NOCTALIA_DATA_HOME', meson.current_source_dir() / 'tests/config_validate/data-home')

  sh_program = find_program('sh')
  test('config_validate_cli',
    sh_program,
    args: ['tests/config_validate_cli_test.sh', noctalia_exe.full_path()],
    depends: [noctalia_exe, noctalia_shell_module],
    workdir: meson.current_source_dir(),
    env: config_validate_env,
  )
endif # build_tests
