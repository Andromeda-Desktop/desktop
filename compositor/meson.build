project(
  'andromeda',
  ['c', 'cpp'],
  version: files('VERSION'),
  meson_version: '>=1.3',
  default_options: [
    'cpp_std=c++23',
    'warning_level=2',
    'werror=false',
    'b_ndebug=if-release',
  ],
)

add_project_arguments(
  '-DWLR_USE_UNSTABLE',
  language: 'cpp',
)
fs = import('fs')
git_program = find_program('git', required: false)
if git_program.found()
  andromeda_git_revision_h = vcs_tag(
    input: 'src/core/git_revision.h.in',
    output: 'andromeda_git_revision.h',
    command: [git_program, 'describe', '--tags', '--always', '--dirty=-dirty', '--abbrev=12'],
    fallback: fs.is_file('REVISION') ? fs.read('REVISION').strip() : 'unknown',
  )
else
  andromeda_git_revision_config = configuration_data()
  andromeda_git_revision_config.set('VCS_TAG', fs.is_file('REVISION') ? fs.read('REVISION').strip() : 'unknown')
  andromeda_git_revision_h = configure_file(
    input: 'src/core/git_revision.h.in',
    output: 'andromeda_git_revision.h',
    configuration: andromeda_git_revision_config,
  )
endif

andromeda_version_h = vcs_tag(
  input: 'src/core/git_version.h.in',
  output: 'andromeda_version.h',
  command: ['git', 'describe', '--tags', '--abbrev=0', '--match', 'v*'],
  fallback: fs.read('VERSION').strip(),
)

andromeda_data_dir = get_option('prefix') / get_option('datadir')
andromeda_data_dir_config = configuration_data()
andromeda_data_dir_config.set_quoted('ANDROMEDA_DATA_DIR', andromeda_data_dir)
andromeda_data_dir_config.set_quoted('ANDROMEDA_BIN_DIR', get_option('prefix') / get_option('bindir'))
andromeda_data_dir_config.set_quoted('ANDROMEDA_LIBEXEC_DIR', get_option('prefix') / get_option('libexecdir'))
andromeda_data_dir_config.set_quoted('ANDROMEDA_TRANSLATIONS_SOURCE_DIR', meson.current_source_dir() / 'translations')
configure_file(
  input: 'src/config/data_dir.h.in',
  output: 'andromeda_data_dir.h',
  configuration: andromeda_data_dir_config,
)
add_project_arguments(
  '-DWLR_USE_UNSTABLE',
  language: 'c',
)

# Version floors here are the union of the compositor's needs and andromedafx's.
# Some distros install the wayland headers under a subdirectory added with `-I`, which makes
# GCC report `-Winvalid-offsetof` from every `wl_container_of` expansion. Treat them as
# system headers so the warning stays suppressed regardless of the install layout.
wayland_server_dep = dependency('wayland-server', version: '>=1.24', include_type: 'system')
wayland_client_dep = dependency('wayland-client', include_type: 'system')
wayland_protocols_dep = dependency('wayland-protocols', version: '>=1.47')
# andromedafx compiles against wlroots' private struct layouts, so it is pinned to
# one minor series rather than tracking whatever is installed. The floor is
# 0.20.1: its scene surface code reads `wlr_surface_output.suspended`.
# A distro without wlroots 0.20 (Ubuntu 26.04 ships 0.19) builds it from subprojects/wlroots.wrap as a shared library:
# andromedafx overrides wlroots symbols by ELF interposition, so a static wlroots would define them twice. Meson
# ignores a subproject libdir, so the package moves the library to wlroots_private_libdir (pkg/PKGBUILD).
# No -Werror: our NDEBUG leaves its assert-only variables unused.
wlroots_private_libdir = 'lib' / 'andromeda'
wlroots_dep = dependency(
  'wlroots-0.20',
  version: ['>=0.20.1', '<0.21.0'],
  default_options: [
    'default_library=shared',
    'werror=false',
    'examples=false',
    'session=enabled',
    'xwayland=enabled',
    'backends=drm,libinput,x11',
  ],
)
cpp = meson.get_compiler('cpp')

# Unit tests, harness clients, and andromedafx's checks are defined only when
# `tests` resolves to enabled. Auto mode covers unsanitized debug builds, so a
# distribution release build defines no test targets and `meson install` never
# builds one.
tests_opt = get_option('tests')
build_tests = tests_opt.enabled() or (
  tests_opt.auto()
  and get_option('buildtype') == 'debug'
  and get_option('b_sanitize') == 'none'
)

# Harness-only IPC commands are compiled out of anything but a debug build unless requested, so a release cannot
# expose them.
test_ipc_opt = get_option('test_ipc')
if test_ipc_opt.enabled() or (test_ipc_opt.auto() and get_option('buildtype') == 'debug')
  add_project_arguments('-DANDROMEDA_TEST_IPC', language: 'cpp')
endif

# get_variable works for the system wlroots (pkg-config) and the wrap (internal dependency); get_define does not.
if wlroots_dep.get_variable('have_session') != 'true'
  error('Andromeda requires wlroots built with session support')
endif
wlr_has_drm_backend = wlroots_dep.get_variable('have_drm_backend') == 'true'
add_project_arguments(
  '-DANDROMEDA_HAS_DRM_BACKEND=' + wlr_has_drm_backend.to_int().to_string(),
  language: 'cpp',
)
if wlroots_dep.get_variable('have_libinput_backend') != 'true'
  error('Andromeda requires wlroots built with the libinput backend')
endif
if wlroots_dep.get_variable('have_xwayland') != 'true'
  error('Andromeda requires wlroots built with Xwayland support')
endif

# jemalloc keeps a long-running compositor's heap compact: fewer arenas and fast page decay bound RSS. It interposes malloc only on glibc, so other libc builds
# skip it (auto) or fail (enabled).
jemalloc_option = get_option('jemalloc')
is_glibc = cpp.get_define('__GLIBC__', prefix: '#include <features.h>') != ''
jemalloc_deps = []
jemalloc_cpp_args = []

if jemalloc_option.enabled() and not is_glibc
  error('jemalloc support requires glibc')
endif

if is_glibc
  jemalloc_dep = dependency('jemalloc', required: jemalloc_option)
  if jemalloc_dep.found()
    jemalloc_deps += [jemalloc_dep]
    jemalloc_cpp_args += ['-DANDROMEDA_USE_JEMALLOC=1']
  endif
endif

xkbcommon_dep = dependency('xkbcommon', version: '>=1.11.0')
libinput_dep = dependency('libinput', version: '>=1.29')
libeis_dep = dependency('libeis-1.0', version: '>=1.3')
pixman_dep = dependency('pixman-1', version: '>=0.43.0')
tomlplusplus_dep = dependency('tomlplusplus')
nlohmann_json_dep = dependency('nlohmann_json')
cairo_dep = dependency('cairo')
pangocairo_dep = dependency('pangocairo')
librsvg_dep = dependency('librsvg-2.0')
libdrm_dep = dependency('libdrm', version: '>=2.4.129')
libdisplay_info_dep = dependency('libdisplay-info', version: '>=0.3.0')
libudev_dep = dependency('libudev', required: false)
# sd-bus reads the systemd-localed keymap a keyboard without XKB config uses.
libsystemd_dep = dependency('libsystemd', version: '>=243', required: get_option('localed'))
xcb_dep = dependency('xcb')
xcb_icccm_dep = dependency('xcb-icccm')
xcb_ewmh_dep = dependency('xcb-ewmh')
xcb_shape_dep = dependency('xcb-shape')
native_drm_policy_supported = wlr_has_drm_backend and libudev_dep.found()
native_drm_policy_deps = []
if native_drm_policy_supported
  native_drm_policy_deps += libudev_dep
endif
add_project_arguments(
  '-DANDROMEDA_HAS_NATIVE_DRM_POLICY=' + native_drm_policy_supported.to_int().to_string(),
  '-DANDROMEDA_HAS_SD_BUS=' + libsystemd_dep.found().to_int().to_string(),
  language: 'cpp',
)

wayland_scanner = find_program('wayland-scanner')

input_capture_server_h = custom_target(
  'andromeda-input-capture-v1-server-protocol.h',
  input: 'protocols/andromeda-input-capture-v1.xml',
  output: 'andromeda-input-capture-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
input_capture_client_h = custom_target(
  'andromeda-input-capture-v1-client-protocol.h',
  input: 'protocols/andromeda-input-capture-v1.xml',
  output: 'andromeda-input-capture-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
input_capture_protocol_c = custom_target(
  'andromeda-input-capture-v1-protocol.c',
  input: 'protocols/andromeda-input-capture-v1.xml',
  output: 'andromeda-input-capture-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
remote_input_server_h = custom_target(
  'andromeda-remote-input-v1-server-protocol.h',
  input: 'protocols/andromeda-remote-input-v1.xml',
  output: 'andromeda-remote-input-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
remote_input_client_h = custom_target(
  'andromeda-remote-input-v1-client-protocol.h',
  input: 'protocols/andromeda-remote-input-v1.xml',
  output: 'andromeda-remote-input-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
remote_input_protocol_c = custom_target(
  'andromeda-remote-input-v1-protocol.c',
  input: 'protocols/andromeda-remote-input-v1.xml',
  output: 'andromeda-remote-input-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
toplevel_thumbnail_server_h = custom_target(
  'andromeda-toplevel-thumbnail-v1-server-protocol.h',
  input: 'protocols/andromeda-toplevel-thumbnail-v1.xml',
  output: 'andromeda-toplevel-thumbnail-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
toplevel_thumbnail_client_h = custom_target(
  'andromeda-toplevel-thumbnail-v1-client-protocol.h',
  input: 'protocols/andromeda-toplevel-thumbnail-v1.xml',
  output: 'andromeda-toplevel-thumbnail-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
toplevel_thumbnail_protocol_c = custom_target(
  'andromeda-toplevel-thumbnail-v1-protocol.c',
  input: 'protocols/andromeda-toplevel-thumbnail-v1.xml',
  output: 'andromeda-toplevel-thumbnail-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

# andromedafx's vendored layer-shell scene helper needs this server header, so it
# is generated before the subdir that consumes it.
layer_shell_protocol_h = custom_target(
  'wlr-layer-shell-unstable-v1-protocol.h',
  input: 'protocols/wlr-layer-shell-unstable-v1.xml',
  output: 'wlr-layer-shell-unstable-v1-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)

# wlroots' layer-shell header includes the generated header by name, so any
# target reaching src/wlr.h needs it generated and on its include path. It lands
# in the build root, which only root-scope targets get for free.
output_power_protocol_h = custom_target(
  'wlr-output-power-management-unstable-v1-protocol.h',
  input: 'protocols/wlr-output-power-management-unstable-v1.xml',
  output: 'wlr-output-power-management-unstable-v1-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)

# The action IDL (actions/*.toml). The header declares one handler per action; src/provider/handlers.cpp defines
# them, so an IDL entry without a handler fails the link and a handler without an entry fails to compile.
compositor_actions = custom_target(
  'compositor-actions',
  input: files('../tools/idl/gen.py', 'actions/output.toml', 'actions/window.toml', 'actions/workspace.toml'),
  output: ['compositor_actions.h', 'compositor_actions.rs', 'compositor_help.json'],
  command: [find_program('python3'), '@INPUT0@', '--module', 'compositor', '--cpp-namespace', 'andromeda::idl',
            '--cpp-context', 'andromeda::ProviderContext', '--cpp', '@OUTPUT0@', '--rust', '@OUTPUT1@',
            '--help-json', '@OUTPUT2@', '@INPUT1@', '@INPUT2@', '@INPUT3@'],
)

design_tokens_h = custom_target(
  'design_tokens.h',
  input: ['protocols/gen-design-tokens.py', 'protocols/design-tokens.toml'],
  output: 'design_tokens.h',
  command: [find_program('python3'), '@INPUT0@', '@INPUT1@', '@OUTPUT@'],
)

# Also carries the generated design tokens, which config defaults read.
layer_shell_protocol_dep = declare_dependency(
  sources: [layer_shell_protocol_h, output_power_protocol_h, design_tokens_h],
  include_directories: include_directories('.'),
)

# Off by default: an enabled client opens a listening socket. The probe is
# `___tracy_connected` because the no-op stub still links and records nothing.
tracy_dep = dependency('tracy', required: get_option('tracy'))
if tracy_dep.found()
  if not cpp.has_function(
    '___tracy_connected',
    args: ['-DTRACY_ENABLE', '-DTRACY_ON_DEMAND'],
    prefix: '#include <tracy/TracyC.h>',
    dependencies: tracy_dep,
  )
    error('the Tracy client must be built with TRACY_ENABLE=ON and TRACY_ON_DEMAND=ON')
  endif
  # C++ needs the same definitions so both sets of zones share one timeline.
  add_project_arguments('-DTRACY_ENABLE', '-DTRACY_ON_DEMAND', language: 'cpp')
endif

# Andromeda's fork of the wlroots scene graph and renderer. No installed package
# can supply it, so it is never probed for.
subdir('andromedafx')

# wlroots cursor-shape header pulls enum defs from wayland-protocols.
wayland_protocols_enums = declare_dependency(
  include_directories: include_directories(
    wayland_protocols_dep.get_variable(pkgconfig: 'includedir'),
    is_system: true,
  ),
)

layer_shell_client_h = custom_target(
  'wlr-layer-shell-unstable-v1-client-protocol.h',
  input: 'protocols/wlr-layer-shell-unstable-v1.xml',
  output: 'wlr-layer-shell-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
layer_shell_client_c = custom_target(
  'wlr-layer-shell-unstable-v1-client-protocol.c',
  input: 'protocols/wlr-layer-shell-unstable-v1.xml',
  output: 'wlr-layer-shell-unstable-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

wlr_data_control_client_h = custom_target(
  'wlr-data-control-unstable-v1-client-protocol.h',
  input: 'protocols/wlr-data-control-unstable-v1.xml',
  output: 'wlr-data-control-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
wlr_data_control_client_c = custom_target(
  'wlr-data-control-unstable-v1-client-protocol.c',
  input: 'protocols/wlr-data-control-unstable-v1.xml',
  output: 'wlr-data-control-unstable-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

ext_data_control_client_h = custom_target(
  'ext-data-control-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-data-control/ext-data-control-v1.xml',
  output: 'ext-data-control-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
ext_data_control_client_c = custom_target(
  'ext-data-control-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-data-control/ext-data-control-v1.xml',
  output: 'ext-data-control-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

foreign_toplevel_client_h = custom_target(
  'wlr-foreign-toplevel-management-unstable-v1-client-protocol.h',
  input: 'protocols/wlr-foreign-toplevel-management-unstable-v1.xml',
  output: 'wlr-foreign-toplevel-management-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
foreign_toplevel_client_c = custom_target(
  'wlr-foreign-toplevel-management-unstable-v1-client-protocol.c',
  input: 'protocols/wlr-foreign-toplevel-management-unstable-v1.xml',
  output: 'wlr-foreign-toplevel-management-unstable-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xdg_shell_client_h = custom_target(
  'xdg-shell-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'stable/xdg-shell/xdg-shell.xml',
  output: 'xdg-shell-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_shell_client_c = custom_target(
  'xdg-shell-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'stable/xdg-shell/xdg-shell.xml',
  output: 'xdg-shell-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
background_effect_client_h = custom_target(
  'ext-background-effect-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-background-effect/ext-background-effect-v1.xml',
  output: 'ext-background-effect-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
background_effect_client_c = custom_target(
  'ext-background-effect-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-background-effect/ext-background-effect-v1.xml',
  output: 'ext-background-effect-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

toplevel_drag_xml = wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-toplevel-drag/xdg-toplevel-drag-v1.xml'
toplevel_drag_server_h = custom_target(
  'xdg-toplevel-drag-v1-server-protocol.h',
  input: toplevel_drag_xml,
  output: 'xdg-toplevel-drag-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
toplevel_drag_client_h = custom_target(
  'xdg-toplevel-drag-v1-client-protocol.h',
  input: toplevel_drag_xml,
  output: 'xdg-toplevel-drag-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
toplevel_drag_c = custom_target(
  'xdg-toplevel-drag-v1-protocol.c',
  input: toplevel_drag_xml,
  output: 'xdg-toplevel-drag-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

# Vendored from wayland-protocols 1.50 (staging, MIT): Ubuntu 26.04 and Debian testing ship older wayland-protocols without it.
xdg_session_xml = files('protocols/xdg-session-management-v1.xml')
xdg_session_server_h = custom_target(
  'xdg-session-management-v1-protocol.h',
  input: xdg_session_xml,
  output: 'xdg-session-management-v1-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
xdg_session_client_h = custom_target(
  'xdg-session-management-v1-client-protocol.h',
  input: xdg_session_xml,
  output: 'xdg-session-management-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_session_c = custom_target(
  'xdg-session-management-v1-protocol.c',
  input: xdg_session_xml,
  output: 'xdg-session-management-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

text_input_client_h = custom_target(
  'text-input-unstable-v3-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/text-input/text-input-unstable-v3.xml',
  output: 'text-input-unstable-v3-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
text_input_client_c = custom_target(
  'text-input-unstable-v3-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/text-input/text-input-unstable-v3.xml',
  output: 'text-input-unstable-v3-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

legacy_decoration_client_h = custom_target(
  'server-decoration-client-protocol.h',
  input: 'protocols/server-decoration.xml',
  output: 'server-decoration-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
legacy_decoration_client_c = custom_target(
  'server-decoration-client-protocol.c',
  input: 'protocols/server-decoration.xml',
  output: 'server-decoration-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xdg_decoration_client_h = custom_target(
  'xdg-decoration-unstable-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml',
  output: 'xdg-decoration-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_decoration_client_c = custom_target(
  'xdg-decoration-unstable-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml',
  output: 'xdg-decoration-unstable-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xdg_activation_client_h = custom_target(
  'xdg-activation-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-activation/xdg-activation-v1.xml',
  output: 'xdg-activation-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_activation_client_c = custom_target(
  'xdg-activation-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-activation/xdg-activation-v1.xml',
  output: 'xdg-activation-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xdg_toplevel_tag_client_h = custom_target(
  'xdg-toplevel-tag-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-toplevel-tag/xdg-toplevel-tag-v1.xml',
  output: 'xdg-toplevel-tag-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_toplevel_tag_client_c = custom_target(
  'xdg-toplevel-tag-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-toplevel-tag/xdg-toplevel-tag-v1.xml',
  output: 'xdg-toplevel-tag-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xdg_dialog_client_h = custom_target(
  'xdg-dialog-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-dialog/xdg-dialog-v1.xml',
  output: 'xdg-dialog-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_dialog_client_c = custom_target(
  'xdg-dialog-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/xdg-dialog/xdg-dialog-v1.xml',
  output: 'xdg-dialog-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

xdg_foreign_client_h = custom_target(
  'xdg-foreign-unstable-v2-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/xdg-foreign/xdg-foreign-unstable-v2.xml',
  output: 'xdg-foreign-unstable-v2-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
xdg_foreign_client_c = custom_target(
  'xdg-foreign-unstable-v2-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/xdg-foreign/xdg-foreign-unstable-v2.xml',
  output: 'xdg-foreign-unstable-v2-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

content_type_client_h = custom_target(
  'content-type-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/content-type/content-type-v1.xml',
  output: 'content-type-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
content_type_client_c = custom_target(
  'content-type-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/content-type/content-type-v1.xml',
  output: 'content-type-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

color_management_client_h = custom_target(
  'color-management-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/color-management/color-management-v1.xml',
  output: 'color-management-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
color_management_client_c = custom_target(
  'color-management-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/color-management/color-management-v1.xml',
  output: 'color-management-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

tearing_control_client_h = custom_target(
  'tearing-control-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/tearing-control/tearing-control-v1.xml',
  output: 'tearing-control-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
tearing_control_client_c = custom_target(
  'tearing-control-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/tearing-control/tearing-control-v1.xml',
  output: 'tearing-control-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

# Staging protocols the compositor serves itself, since wlroots has no helper for them yet.
staging_server_sources = []
foreach name : ['fifo', 'commit-timing', 'ext-background-effect']
  xml = wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging' / name / name + '-v1.xml'
  staging_server_sources += custom_target(
    name + '-v1-protocol.h',
    input: xml,
    output: name + '-v1-protocol.h',
    command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
  )
  staging_server_sources += custom_target(
    name + '-v1-protocol.c',
    input: xml,
    output: name + '-v1-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
  )
endforeach

desktop_client_h = custom_target(
  'desktop-unstable-v1-client-protocol.h',
  input: 'protocols/desktop-unstable-v1.xml',
  output: 'desktop-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)

desktop_server_h = custom_target(
  'desktop-unstable-v1-protocol.h',
  input: 'protocols/desktop-unstable-v1.xml',
  output: 'desktop-unstable-v1-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
desktop_server_c = custom_target(
  'desktop-unstable-v1-protocol.c',
  input: 'protocols/desktop-unstable-v1.xml',
  output: 'desktop-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

dsk_surface_client_h = custom_target(
  'dsk-surface-v1-client-protocol.h',
  input: 'protocols/dsk-surface-v1.xml',
  output: 'dsk-surface-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
dsk_surface_client_c = custom_target(
  'dsk-surface-v1-client-protocol.c',
  input: 'protocols/dsk-surface-v1.xml',
  output: 'dsk-surface-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
dsk_surface_server_h = custom_target(
  'dsk-surface-v1-protocol.h',
  input: 'protocols/dsk-surface-v1.xml',
  output: 'dsk-surface-v1-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
dsk_surface_server_c = custom_target(
  'dsk-surface-v1-protocol.c',
  input: 'protocols/dsk-surface-v1.xml',
  output: 'dsk-surface-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

focus_grab_server_h = custom_target(
  'hyprland-focus-grab-v1-protocol.h',
  input: 'protocols/hyprland-focus-grab-v1.xml',
  output: 'hyprland-focus-grab-v1-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
focus_grab_server_c = custom_target(
  'hyprland-focus-grab-v1-protocol.c',
  input: 'protocols/hyprland-focus-grab-v1.xml',
  output: 'hyprland-focus-grab-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

dsk_app_menu_server_h = custom_target(
  'dsk-app-menu-v1-protocol.h',
  input: 'protocols/dsk-app-menu-v1.xml',
  output: 'dsk-app-menu-v1-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
dsk_app_menu_server_c = custom_target(
  'dsk-app-menu-v1-protocol.c',
  input: 'protocols/dsk-app-menu-v1.xml',
  output: 'dsk-app-menu-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
dsk_app_menu_client_h = custom_target(
  'dsk-app-menu-v1-client-protocol.h',
  input: 'protocols/dsk-app-menu-v1.xml',
  output: 'dsk-app-menu-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
dsk_app_menu_client_c = custom_target(
  'dsk-app-menu-v1-client-protocol.c',
  input: 'protocols/dsk-app-menu-v1.xml',
  output: 'dsk-app-menu-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

kde_appmenu_server_h = custom_target(
  'kde-appmenu-protocol.h',
  input: 'protocols/kde-appmenu.xml',
  output: 'kde-appmenu-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
kde_appmenu_server_c = custom_target(
  'kde-appmenu-protocol.c',
  input: 'protocols/kde-appmenu.xml',
  output: 'kde-appmenu-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
gtk_shell_server_h = custom_target(
  'gtk-shell-protocol.h',
  input: 'protocols/gtk-shell.xml',
  output: 'gtk-shell-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
gtk_shell_server_c = custom_target(
  'gtk-shell-protocol.c',
  input: 'protocols/gtk-shell.xml',
  output: 'gtk-shell-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

color_management_server_h = custom_target(
  'color-management-v1-server-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/color-management/color-management-v1.xml',
  output: 'color-management-v1-server-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
color_management_server_c = custom_target(
  'color-management-v1-server-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/color-management/color-management-v1.xml',
  output: 'color-management-v1-server-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
xdg_output_server_h = custom_target(
  'xdg-output-unstable-v1-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/xdg-output/xdg-output-unstable-v1.xml',
  output: 'xdg-output-unstable-v1-protocol.h',
  command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
)
xdg_output_server_c = custom_target(
  'xdg-output-unstable-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/xdg-output/xdg-output-unstable-v1.xml',
  output: 'xdg-output-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

viewporter_client_h = custom_target(
  'viewporter-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'stable/viewporter/viewporter.xml',
  output: 'viewporter-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
viewporter_client_c = custom_target(
  'viewporter-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'stable/viewporter/viewporter.xml',
  output: 'viewporter-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

fractional_scale_client_h = custom_target(
  'fractional-scale-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/fractional-scale/fractional-scale-v1.xml',
  output: 'fractional-scale-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
fractional_scale_client_c = custom_target(
  'fractional-scale-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/fractional-scale/fractional-scale-v1.xml',
  output: 'fractional-scale-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

linux_dmabuf_client_h = custom_target(
  'linux-dmabuf-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'stable/linux-dmabuf/linux-dmabuf-v1.xml',
  output: 'linux-dmabuf-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
linux_dmabuf_client_c = custom_target(
  'linux-dmabuf-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'stable/linux-dmabuf/linux-dmabuf-v1.xml',
  output: 'linux-dmabuf-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

linux_drm_syncobj_client_h = custom_target(
  'linux-drm-syncobj-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/linux-drm-syncobj/linux-drm-syncobj-v1.xml',
  output: 'linux-drm-syncobj-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
linux_drm_syncobj_client_c = custom_target(
  'linux-drm-syncobj-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/linux-drm-syncobj/linux-drm-syncobj-v1.xml',
  output: 'linux-drm-syncobj-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

ext_image_capture_source_client_h = custom_target(
  'ext-image-capture-source-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-image-capture-source/ext-image-capture-source-v1.xml',
  output: 'ext-image-capture-source-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)

ext_image_capture_source_client_c = custom_target(
  'ext-image-capture-source-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-image-capture-source/ext-image-capture-source-v1.xml',
  output: 'ext-image-capture-source-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

ext_image_copy_capture_client_h = custom_target(
  'ext-image-copy-capture-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml',
  output: 'ext-image-copy-capture-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)

ext_image_copy_capture_client_c = custom_target(
  'ext-image-copy-capture-v1-client-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml',
  output: 'ext-image-copy-capture-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

ext_foreign_toplevel_list_client_h = custom_target(
  'ext-foreign-toplevel-list-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml',
  output: 'ext-foreign-toplevel-list-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
ext_foreign_toplevel_list_client_c = custom_target(
  'ext-foreign-toplevel-list-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml',
  output: 'ext-foreign-toplevel-list-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

idle_inhibit_client_h = custom_target(
  'idle-inhibit-unstable-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/idle-inhibit/idle-inhibit-unstable-v1.xml',
  output: 'idle-inhibit-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
idle_inhibit_client_c = custom_target(
  'idle-inhibit-unstable-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/idle-inhibit/idle-inhibit-unstable-v1.xml',
  output: 'idle-inhibit-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
constraint_client_protocols = []
foreach protocol : ['pointer-constraints', 'relative-pointer']
  protocol_xml = wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable' / protocol / (protocol + '-unstable-v1.xml')
  constraint_client_protocols += custom_target(
    protocol + '-unstable-v1-client-protocol.h',
    input: protocol_xml,
    output: protocol + '-unstable-v1-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
  )
  constraint_client_protocols += custom_target(
    protocol + '-unstable-v1-protocol.c',
    input: protocol_xml,
    output: protocol + '-unstable-v1-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
  )
endforeach

keyboard_shortcuts_inhibit_client_h = custom_target(
  'keyboard-shortcuts-inhibit-unstable-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1.xml',
  output: 'keyboard-shortcuts-inhibit-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
keyboard_shortcuts_inhibit_client_c = custom_target(
  'keyboard-shortcuts-inhibit-unstable-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1.xml',
  output: 'keyboard-shortcuts-inhibit-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
ext_idle_notify_client_h = custom_target(
  'ext-idle-notify-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-idle-notify/ext-idle-notify-v1.xml',
  output: 'ext-idle-notify-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
ext_idle_notify_client_c = custom_target(
  'ext-idle-notify-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-idle-notify/ext-idle-notify-v1.xml',
  output: 'ext-idle-notify-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

ext_session_lock_client_h = custom_target(
  'ext-session-lock-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-session-lock/ext-session-lock-v1.xml',
  output: 'ext-session-lock-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
ext_session_lock_client_c = custom_target(
  'ext-session-lock-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-session-lock/ext-session-lock-v1.xml',
  output: 'ext-session-lock-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

security_context_client_h = custom_target(
  'security-context-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/security-context/security-context-v1.xml',
  output: 'security-context-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
security_context_client_c = custom_target(
  'security-context-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/security-context/security-context-v1.xml',
  output: 'security-context-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

output_power_client_h = custom_target(
  'wlr-output-power-management-unstable-v1-client-protocol.h',
  input: 'protocols/wlr-output-power-management-unstable-v1.xml',
  output: 'wlr-output-power-management-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
output_power_client_c = custom_target(
  'wlr-output-power-management-unstable-v1-client-protocol.c',
  input: 'protocols/wlr-output-power-management-unstable-v1.xml',
  output: 'wlr-output-power-management-unstable-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
output_mgmt_client_h = custom_target(
  'wlr-output-management-unstable-v1-client-protocol.h',
  input: 'protocols/wlr-output-management-unstable-v1.xml',
  output: 'wlr-output-management-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
output_mgmt_client_c = custom_target(
  'wlr-output-management-unstable-v1-protocol.c',
  input: 'protocols/wlr-output-management-unstable-v1.xml',
  output: 'wlr-output-management-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

virtual_pointer_client_h = custom_target(
  'wlr-virtual-pointer-unstable-v1-client-protocol.h',
  input: 'protocols/wlr-virtual-pointer-unstable-v1.xml',
  output: 'wlr-virtual-pointer-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
virtual_pointer_client_c = custom_target(
  'wlr-virtual-pointer-unstable-v1-protocol.c',
  input: 'protocols/wlr-virtual-pointer-unstable-v1.xml',
  output: 'wlr-virtual-pointer-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

virtual_keyboard_client_h = custom_target(
  'virtual-keyboard-unstable-v1-client-protocol.h',
  input: 'protocols/virtual-keyboard-unstable-v1.xml',
  output: 'virtual-keyboard-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
virtual_keyboard_client_c = custom_target(
  'virtual-keyboard-unstable-v1-protocol.c',
  input: 'protocols/virtual-keyboard-unstable-v1.xml',
  output: 'virtual-keyboard-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

input_method_client_h = custom_target(
  'input-method-unstable-v2-client-protocol.h',
  input: 'protocols/input-method-unstable-v2.xml',
  output: 'input-method-unstable-v2-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
input_method_client_c = custom_target(
  'input-method-unstable-v2-protocol.c',
  input: 'protocols/input-method-unstable-v2.xml',
  output: 'input-method-unstable-v2-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

ext_workspace_client_h = custom_target(
  'ext-workspace-v1-client-protocol.h',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-workspace/ext-workspace-v1.xml',
  output: 'ext-workspace-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
ext_workspace_client_c = custom_target(
  'ext-workspace-v1-protocol.c',
  input: wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir') / 'staging/ext-workspace/ext-workspace-v1.xml',
  output: 'ext-workspace-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

# Logic with no dependency on the compositor: string parsing and layout geometry. Built once and linked by both the
# compositor and the tests, so a test never recompiles a translation unit. Keep this list free of anything needing
# andromedafx, pango, or a running server.
pure_sources = files(
  'src/qos/actuation.cpp',
  'src/qos/cpu_topology.cpp',
  'src/qos/policy.cpp',
  'src/qos/holds.cpp',
  'src/qos/reclaim_plan.cpp',
  'src/shell_link/action_grants.cpp',
  'src/config/change.cpp',
  'src/config/resolve.cpp',
  'src/config/generated_file.cpp',
  'src/config/managed_settings.cpp',
  'src/config/settings_file.cpp',
  'src/config/window_rule_settings.cpp',
  'src/core/desktop_entry.cpp',
  'src/settings/keybind_parse.cpp',
  'src/settings/value_parse.cpp',
  'src/settings/section.cpp',
  'src/settings/effects.cpp',
  'src/input/lid_state.cpp',
  'src/input/orientation_watch.cpp',
  'src/seat/modifier_tap.cpp',
  'src/seat/caps_lock.cpp',
  'src/settings/key_assist.cpp',
  'src/chrome/hover_click.cpp',
  'src/input/large_text.cpp',
  'src/input/chromium_scroll.cpp',
  'src/assist/dictation.cpp',
  'src/input/text_typing.cpp',
  'src/input/screen_reader_rules.cpp',
  'src/agent/session_state.cpp',
  'src/view/change_map.cpp',
  'src/input/screen_reader.cpp',
  'src/surface/swipe_tracker.cpp',
  'src/input/key_pipeline.cpp',
  'src/seat/keyboard_layout.cpp',
  'src/seat/keyboard_leds.cpp',
  'src/seat/keyboard_state.cpp',
  'src/input/input_capture_geometry.cpp',
  'src/seat/surface_layouts.cpp',
  'src/seat/shortcuts_inhibit.cpp',
  'src/input/shortcut_keysym.cpp',
  'src/input/mac_edit_chord.cpp',
  'src/seat/global_shortcuts.cpp',
  'src/seat/global_shortcut_store.cpp',
  'src/util/private_state_file.cpp',
  'src/input/pointer_shake.cpp',
  'src/input/xcursor_matcher.cpp',
  'src/layout/create_layout.cpp',
  'src/layout/layout.cpp',
  'src/settings/ssd_frame_geometry.cpp',
  'src/layout/layout_motion.cpp',
  'src/layout/scrolling.cpp',
  'src/layout/dwindle.cpp',
  'protocols/dwindle_tree.cpp',
  'protocols/glass_material.cpp',
  'protocols/glass_role.cpp',
  'protocols/ipc_channel.cpp',
  'protocols/i18n_catalog.cpp',
  'src/i18n/strings.cpp',
  'src/layout/master.cpp',
  'src/layout/floating.cpp',
  'src/output/direction.cpp',
  'src/core/zoom_view.cpp',
  'src/output/display_store.cpp',
  'src/output/display_layouts.cpp',
  'src/core/auto_rotate.cpp',
  'src/output/lid_hold.cpp',
  'src/settings/identity.cpp',
  'src/output/enable_overrides.cpp',
  'src/output/format_sequence.cpp',
  'src/output/gamma_transition.cpp',
  'src/output/mode_selection.cpp',
  'src/output/cursor_plane_pace.cpp',
  'src/server/allocator_policy.cpp',
  'src/server/drm_policy.cpp',
  'src/server/xdg_session_state.cpp',
  'src/config/action_groups.cpp',
  'src/scene/effect_selection.cpp',
  'src/overview/arrange.cpp',
  'src/overview/interact.cpp',
  'src/overview/style.cpp',
  'src/scene/border_ring.cpp',
  'src/view/effects_rules.cpp',
  'src/view/floating.cpp',
  'src/view/client_maximize_gate.cpp',
  'src/view/float_defaults.cpp',
  'src/view/float_return.cpp',
  'src/view/opening_rules.cpp',
  'src/view/launch_origin.cpp',
  'src/view/game_identity.cpp',
  'src/settings/snap.cpp',
  'src/overview/snap_assist.cpp',
  'src/overview/snap_flyout.cpp',
  'src/view/drag_physics.cpp',
  'src/xwayland/xsettings.cpp',
  'src/shell_link/client_trust.cpp',
  'src/shell_link/clipboard_ask.cpp',
  'src/seat/settings_commits.cpp',
)

andromeda_pure_deps = [
  wlroots_dep,
  xkbcommon_dep,
  andromedafx_dep,
  tomlplusplus_dep,
  layer_shell_protocol_dep,
  nlohmann_json_dep,
]

andromeda_pure = static_library(
  'andromeda-pure',
  pure_sources,
  include_directories: include_directories('src'),
  dependencies: andromeda_pure_deps,
)

# What a test needs to use the pure layer: the library, the include root, and
# the dependencies its headers pull in (andromedafx for the border ring's corner radii).
andromeda_pure_dep = declare_dependency(
  link_with: andromeda_pure,
  include_directories: include_directories('src', '.'),
  dependencies: andromeda_pure_deps,
)

# The compositor itself. main.cpp is deliberately not here: everything lives in a library so a test can link any of it without re-listing or recompiling sources,
# and the executable is just an entry point.
core_sources = files(
  'src/core/animation.cpp',
  'src/core/animation_loop.cpp',
  'src/motion/desk_motion.cpp',
  'src/core/application_scope.cpp',
  'src/core/cpu_boost.cpp',
  'src/core/package_energy.cpp',
  'protocols/async_file_writer.cpp',
  'src/util/main_loop_worker.cpp',
  'src/core/scanout_keeper.cpp',
  'src/core/drm_clients.cpp',
  'src/qos/screen_activity_recorder.cpp',
  'src/core/loop_bus.cpp',
  'src/core/bus_caller.cpp',
  'src/core/systemd_units.cpp',
  'src/qos/actuator.cpp',
  'src/qos/reclaimer.cpp',
  'src/qos/controller.cpp',
  'src/qos/on_battery_watch.cpp',
  'src/server/hang_watch.cpp',
  'src/server/sleep_watch.cpp',
  'src/server/apps_bus.cpp',
  'src/scene/effect_registry.cpp',
  'src/scene/effect_slots.cpp',
  'src/core/fdlimit.cpp',
  'src/core/log_wlr.cpp',
  'protocols/log.cpp',
  'protocols/os_posix.cpp',
  'src/config/config.cpp',
  'src/config/loader.cpp',
  'src/config/parse.cpp',
  'src/config/fields.cpp',
  'src/config/fields_animation.cpp',
  'src/config/fields_drm.cpp',
  'src/config/fields_effects.cpp',
  'src/config/fields_general.cpp',
  'src/config/fields_input.cpp',
  'src/config/fields_keybinds.cpp',
  'src/config/fields_layout.cpp',
  'src/config/fields_output.cpp',
  'src/config/fields_rules.cpp',
  'src/config/plain_start.cpp',
  'src/config/store.cpp',
  'src/config/config_merge.cpp',
  'src/config/overrides.cpp',
  'src/config/config_watcher.cpp',
  'src/config/schema.cpp',
  'src/workspace/drop_target.cpp',
  'src/shell_link/color_manager.cpp',
  'src/surface/color_description.cpp',
  'src/server/backend_manager.cpp',
  'src/seat/desktop_settings_manager.cpp',
  'src/server/desktop_output_manager.cpp',
  'src/shell_link/area_scroller.cpp',
  'src/shell_link/clipboard_gate.cpp',
  'src/shell_link/desktop_shell.cpp',
  'src/seat/global_shortcut_service.cpp',
  'src/surface/background_effect.cpp',
  'src/surface/surface_motion.cpp',
  'src/surface/dsk_surface.cpp',
  'src/surface/document_peer_registration.cpp',
  'src/server/dsk_tracker.cpp',
  'src/core/greeter_mode.cpp',
  'src/core/agent_session.cpp',
  'src/agent/sessions.cpp',
  'src/surface/tracker_motion.cpp',
  'src/server/app_menu.cpp',
  'src/seat/focus_grab.cpp',
  'src/server/toplevel_thumbnail.cpp',
  'src/shell_link/still_capture.cpp',
  'src/shell_link/shared_buffer.cpp',
  'src/surface/fifo.cpp',
  'src/surface/commit_timing.cpp',
  'src/surface/client_protocols.cpp',
  'src/util/surface_client.cpp',
  'src/server/xdg_session.cpp',
  'src/server/allocator.cpp',
  'src/server/dmabuf_modifiers.cpp',
  'src/server/server.cpp',
  'src/server/server_events.cpp',
  'src/server/server_events_input.cpp',
  'src/server/server_events_outputs.cpp',
  'src/server/server_events_session.cpp',
  'src/server/server_events_toplevels.cpp',
  'src/server/server_keybinds.cpp',
  'src/server/server_outputs.cpp',
  'src/server/shm_residency_barrier.cpp',
  'src/server/syncobj_acquire_barrier.cpp',
  'src/server/syncobj_superseded_release.cpp',
  'src/server/syncobj_unmap_release.cpp',
  'src/server/actions.cpp',
  'src/output/mirror.cpp',
  'src/output/output_configurator.cpp',
  'src/output/color_profile.cpp',
  'src/output/zoom.cpp',
  'src/output/output.cpp',
  'src/output/screens.cpp',
  'src/output/stall_probe.cpp',
  'src/output/held_frame.cpp',
  'src/output/held_planes.cpp',
  'src/output/login_pointer.cpp',
  'src/output/screen_freeze.cpp',
  'src/output/hdr_metadata.cpp',
  'src/input/seat.cpp',
  'src/input/toplevel_drag.cpp',
  'src/seat/keybinds.cpp',
  'src/seat/keyboards.cpp',
  'src/seat/keyboard.cpp',
  'src/input/key_dispatch.cpp',
  'src/input/typed_run.cpp',
  'src/input/selection_copy.cpp',
  'src/input/agent_clipboard.cpp',
  'src/input/agent_focus.cpp',
  'src/input/assist_keyboard.cpp',
  'src/assist/assist_pointer.cpp',
  'src/assist/hover_clicker.cpp',
  'src/input/large_text_reader.cpp',
  'src/assist/magnifier.cpp',
  'src/chrome/hover_ring.cpp',
  'src/seat/system_keymap.cpp',
  'src/assist/text_input.cpp',
  'src/assist/keyboard_lift.cpp',
  'src/input/cursor.cpp',
  'src/input/finger_scroll.cpp',
  'src/input/large_pointer.cpp',
  'src/input/cursor_data_drag.cpp',
  'src/input/cursor_grab.cpp',
  'src/input/cursor_hot_corner.cpp',
  'src/input/cursor_tablet.cpp',
  'src/input/cursor_touch.cpp',
  'src/input/gestures.cpp',
  'src/input/cursor_constraint.cpp',
  'src/view/view.cpp',
  'src/view/close_snapshots.cpp',
  'src/view/commit_look.cpp',
  'src/view/agent_mark.cpp',
  'src/view/decoration.cpp',
  'src/view/effects.cpp',
  'src/view/presentation.cpp',
  'src/view/registry.cpp',
  'src/view/windows.cpp',
  'src/seat/focus.cpp',
  'src/xwayland/xwayland.cpp',
  'src/xwayland/shape.cpp',
  'src/input/eis.cpp',
  'src/input/input_capture.cpp',
  'src/input/input_capture_permissions.cpp',
  'src/layer/layer_shell_permissions.cpp',
  'src/input/eis_socket.cpp',
  'src/xwayland/window.cpp',
  'src/xwayland/unmanaged.cpp',
  'src/xwayland/outputs.cpp',
  'src/core/process.cpp',
  'src/core/process_syscall.cpp',
  'src/core/relay_env.cpp',
  'src/view/view_foreign.cpp',
  'src/view/view_role.cpp',
  'src/view/view_animation.cpp',
  'src/view/view_aside.cpp',
  'src/view/view_minimize.cpp',
  'src/view/view_attachment.cpp',
  'src/view/view_chrome.cpp',
  'src/view/view_floating.cpp',
  'src/view/view_snap.cpp',
  'src/output/frame_limit.cpp',
  'src/view/view_changes.cpp',
  'src/view/view_lifecycle.cpp',
  'src/view/view_rules.cpp',
  'src/view/view_state.cpp',
  'src/view/popup.cpp',
  'src/model/layer_host.cpp',
  'src/layer/layer_surface.cpp',
  'src/chrome/opening_look.cpp',
  'src/scene/role_inks.cpp',
  'src/scene/glass_mask.cpp',
  'src/scene/surface_blur.cpp',
  'src/scene/dsk_glass.cpp',
  'src/scene/surface_shape.cpp',
  'src/chrome/hint_rect.cpp',
  'src/chrome/launch_feedback.cpp',
  'src/scene/border_rect.cpp',
  'src/scene/surface_shadow.cpp',
  'src/chrome/config_banner.cpp',
  'src/chrome/shell_notice.cpp',
  'src/chrome/fps_overlay.cpp',
  'src/scene/scene_layers.cpp',
  'src/chrome/screen_corners.cpp',
  'src/chrome/quit_confirm.cpp',
  'src/scene/text_buffer.cpp',
  'src/chrome/tab_bar.cpp',
  'src/chrome/glass_panel.cpp',
  'src/scene/grow_motion.cpp',
  'src/scene/buffer_copy.cpp',
  'src/chrome/popup_motion.cpp',
  'src/scene/selection_lens.cpp',
  'src/chrome/ssd_frame.cpp',
  'src/scene/tab_bar_style.cpp',
  'src/scene/tab_label_cache.cpp',
  'src/lock/session_lock.cpp',
  'src/model/agent_port.cpp',
  'src/model/color_port.cpp',
  'src/model/lock_port.cpp',
  'src/model/magnifier_port.cpp',
  'src/model/model_ports.cpp',
  'src/model/overview_port.cpp',
  'src/model/pointer_port.cpp',
  'src/model/still_port.cpp',
  'src/model/xwayland_port.cpp',
  'src/model/xwayland_region.cpp',
  'src/overview/chrome.cpp',
  'src/overview/overview.cpp',
  'src/overview/overview_cards.cpp',
  'src/overview/overview_drag.cpp',
  'src/overview/overview_input.cpp',
  'src/chrome/app_icons.cpp',
  'src/overview/overview_mirrors.cpp',
  'src/overview/overview_deck.cpp',
  'src/overview/overview_grid.cpp',
  'src/workspace/workspace.cpp',
  'src/workspace/strip_scroll.cpp',
  'src/workspace/tab_presenter.cpp',
  'src/workspace/displaced_windows.cpp',
  'src/layer/screen_content.cpp',
  'src/workspace/scratchpad.cpp',
  'src/cli/ipc_client.cpp',
  'src/cli/update.cpp',
  'src/cli/debug.cpp',
  'src/server/event_pacer.cpp',
  'src/app/front_door.cpp',
  'src/server/ipc.cpp',
  'src/server/socket_recovery.cpp',
  'src/server/ipc_commands.cpp',
  'src/provider/provider.cpp',
  'src/provider/handlers.cpp',
  'src/provider/late_replies.cpp',
  'src/provider/agent_input.cpp',
  'src/provider/agent_marks.cpp',
)

andromeda_core_deps = [
  libeis_dep,
  andromedafx_dep,
  wlroots_dep,
  wayland_server_dep,
  wayland_client_dep,
  wayland_protocols_enums,
  xkbcommon_dep,
  libinput_dep,
  pixman_dep,
  tomlplusplus_dep,
  cairo_dep,
  pangocairo_dep,
  librsvg_dep,
  libdrm_dep,
  dependency('gbm'),
  libdisplay_info_dep,
  native_drm_policy_deps,
  libsystemd_dep,
  nlohmann_json_dep,
  layer_shell_protocol_dep,
  xcb_dep,
  xcb_icccm_dep,
  xcb_ewmh_dep,
  xcb_shape_dep,
]

andromeda_core = static_library(
  'andromeda-core',
  core_sources + [
    input_capture_server_h,
    input_capture_protocol_c,
    remote_input_server_h,
    remote_input_protocol_c,
    toplevel_thumbnail_server_h,
    toplevel_thumbnail_protocol_c,
    # The thumbnail protocol's code references these interfaces, and wlroots does not export its copies.
    ext_image_capture_source_client_c,
    ext_foreign_toplevel_list_client_c,
    toplevel_drag_server_h,
    toplevel_drag_c,
    xdg_session_server_h,
    xdg_session_c,
    xdg_shell_client_c,
    color_management_server_h,
    color_management_server_c,
    desktop_server_h,
    desktop_server_c,
    dsk_surface_server_h,
    dsk_surface_server_c,
    kde_appmenu_server_h,
    kde_appmenu_server_c,
    dsk_app_menu_server_h,
    dsk_app_menu_server_c,
    focus_grab_server_h,
    focus_grab_server_c,
    gtk_shell_server_h,
    gtk_shell_server_c,
    xdg_output_server_h,
    xdg_output_server_c,
    compositor_actions[0],
  ] + staging_server_sources,
  include_directories: include_directories('src'),
  link_with: andromeda_pure,
  dependencies: andromeda_core_deps,
)

# A test over compositor code links this and nothing else. It is far heavier than andromeda_pure_dep (andromedafx, pango, cairo), so prefer the pure layer wherever the
# code under test allows it.
andromeda_core_dep = declare_dependency(
  link_with: andromeda_core,
  include_directories: include_directories('src'),
  dependencies: andromeda_core_deps,
)

# build_info.cpp is the only unit compiled against the generated revision header
# and the version define, and it stays out of andromeda_core so a new commit
# rebuilds one small object and relinks the compositor instead of the library
# every test links.
andromeda = executable(
  'andromeda',
  ['src/app/main.cpp', 'src/core/build_info.cpp', 'src/server/liftoff_deadline.cpp', andromeda_git_revision_h, andromeda_version_h],
  cpp_args: jemalloc_cpp_args,
  dependencies: [andromeda_core_dep] + jemalloc_deps,
  install: true,
  install_rpath: wlroots_dep.type_name() == 'internal' ? get_option('prefix') / wlroots_private_libdir : '',
  # DT_RPATH, unlike DT_RUNPATH, also finds libwlroots' own private dependency (the wrap's libliftoff).
  link_args: wlroots_dep.type_name() == 'internal' ? ['-Wl,--disable-new-dtags'] : [],
)

# Unit tests and the harness clients check.sh drives.
if build_tests
  xcb_render_dep = dependency('xcb-render')
  subdir('tests')
  alias_target('unit-tests', unit_test_targets)
  alias_target('harness-clients', harness_client_targets)
endif

install_data(
  'data/andromeda.desktop',
  install_dir: get_option('datadir') / 'wayland-sessions',
)

andromeda_session_config = configuration_data()
andromeda_session_config.set(
  'ANDROMEDA_EXECUTABLE',
  get_option('prefix') / get_option('bindir') / 'andromeda',
)
andromeda_session_config.set('ANDROMEDA_SESSION_CONFIG', andromeda_data_dir / 'andromeda' / 'session-config')
install_data('data/session-config/kwalletrc', install_dir: get_option('datadir') / 'andromeda' / 'session-config')
start_andromeda = configure_file(
  input: 'data/start-andromeda.in',
  output: 'start-andromeda',
  configuration: andromeda_session_config,
  install: true,
  install_dir: get_option('bindir'),
  install_mode: 'rwxr-xr-x',
)
if build_tests
  test_session_config = configuration_data()
  test_session_config.set('ANDROMEDA_EXECUTABLE', '/bin/sh')
  test_session_config.set('ANDROMEDA_SESSION_CONFIG', '/session-config')
  test_start_andromeda = configure_file(
    input: 'data/start-andromeda.in',
    output: 'test-start-andromeda',
    configuration: test_session_config,
  )
  test(
    'session-launcher',
    find_program('bash'),
    args: [files('tests/session_launcher.sh'), start_andromeda, test_start_andromeda],
  )
endif
configure_file(
  input: 'data/andromeda.service.in',
  output: 'andromeda.service',
  configuration: andromeda_session_config,
  install_dir: get_option('prefix') / 'lib' / 'systemd' / 'user',
)

install_data(
  'data/andromeda.socket',
  'data/andromeda-session.target',
  'data/andromeda-shutdown.target',
  install_dir: get_option('prefix') / 'lib' / 'systemd' / 'user',
)

install_data(
  'examples/config.toml',
  install_dir: get_option('datadir') / 'andromeda',
)
install_subdir('translations', install_dir: get_option('datadir') / 'andromeda' / 'translations' / 'compositor', strip_directory: true)
# Bundled effect presets: each directory holds the preset's shader and an
# effect.toml that defines it without selecting it. Users include the TOML and
# select the name.
foreach effect : ['animation/reveal', 'animation/squash', 'animation/workspace_wipe', 'border/pulse', 'border/audio', 'window/scanlines', 'screen/vignette', 'cursor/glow', 'cursor/trail', 'cursor/trail-path']
  install_data(
    'examples/effects' / effect / 'shader.glsl',
    'examples/effects' / effect / 'effect.toml',
    install_dir: get_option('datadir') / 'andromeda' / 'effects' / effect,
  )
endforeach
