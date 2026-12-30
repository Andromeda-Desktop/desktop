project(
  'xdg-desktop-portal-andromeda',
  ['c', 'cpp'],
  version: '0.1.0',
  meson_version: '>=1.3',
  default_options: [
    'cpp_std=c++23',
    'warning_level=2',
    'werror=false',
    'b_ndebug=if-release',
  ],
)


# --- dependencies -----------------------------------------------------------

sdbus_dep = dependency('sdbus-c++', version: '>=2.0')
pipewire_dep = dependency('libpipewire-0.3')
wayland_client_dep = dependency('wayland-client')
wayland_protocols_dep = dependency('wayland-protocols', version: '>=1.39')
libdrm_dep = dependency('libdrm')
gbm_dep = dependency('gbm')
cairo_dep = dependency('cairo')
tomlplusplus_dep = dependency('tomlplusplus')
nlohmann_json_dep = dependency('nlohmann_json')


# --- wayland protocol codegen ------------------------------------------------

wayland_scanner = find_program('wayland-scanner')
wp_dir = wayland_protocols_dep.get_variable(pkgconfig: 'pkgdatadir')

protocols = {
  'ext-image-capture-source-v1': wp_dir / 'staging/ext-image-capture-source/ext-image-capture-source-v1.xml',
  'ext-image-copy-capture-v1':   wp_dir / 'staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml',
  'ext-foreign-toplevel-list-v1': wp_dir / 'staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml',
  'linux-dmabuf-v1':              wp_dir / 'stable/linux-dmabuf/linux-dmabuf-v1.xml',
  'xdg-output-unstable-v1':       wp_dir / 'unstable/xdg-output/xdg-output-unstable-v1.xml',
  'ext-data-control-v1':          wp_dir / 'staging/ext-data-control/ext-data-control-v1.xml',
  'andromeda-remote-input-v1':    files('protocols/andromeda-remote-input-v1.xml'),
  'andromeda-toplevel-thumbnail-v1': files('protocols/andromeda-toplevel-thumbnail-v1.xml'),
}

protocol_sources = []
foreach name, xml : protocols
  protocol_sources += custom_target(
    name + '-client-protocol.h',
    input: xml,
    output: name + '-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
  )
  protocol_sources += custom_target(
    name + '-protocol.c',
    input: xml,
    output: name + '-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
  )
endforeach

# --- build-time config substitution -----------------------------------------

conf_data = configuration_data()
conf_data.set('libexecdir', get_option('prefix') / get_option('libexecdir'))
conf_data.set('bindir', get_option('prefix') / get_option('bindir'))

defaults_h = configure_file(
  input: 'src/config/defaults.h.in',
  output: 'defaults.h',
  configuration: conf_data,
)

# The release a crash report names; the packages set ANDROMEDA_VERSION. Only main.cpp includes it.
_release = run_command('sh', '-c', 'printf %s "${ANDROMEDA_VERSION:-dev}"', check: true).stdout()
release_h = configure_file(output: 'release_version.h', configuration: {'ANDROMEDA_RELEASE': '"' + _release + '"'})

# --- daemon ------------------------------------------------------------------

daemon_sources = files(
  'src/main.cpp',
  'src/config/config.cpp',
  'src/dbus/dbus.cpp',
  'src/dbus/screenshot.cpp',
  'src/dbus/screencast.cpp',
  'src/dbus/remote_desktop.cpp',
  'src/dbus/request.cpp',
  'src/dbus/session.cpp',
  'src/dbus/session_table.cpp',
  'src/dbus/share_grants.cpp',
  'src/wayland/wayland.cpp',
  'src/pipewire/pipewire.cpp',
  'src/pipewire/share_sound.cpp',
  'src/andromeda/ipc.cpp',
  'protocols/ipc_channel.cpp',
)

portal_daemon = executable(
  'xdg-desktop-portal-andromeda',
  daemon_sources + protocol_sources + [defaults_h, release_h],
  include_directories: [include_directories('src'), include_directories('.')],
  dependencies: [
    sdbus_dep,
    pipewire_dep,
    wayland_client_dep,
    libdrm_dep,
    gbm_dep,
    cairo_dep,
    tomlplusplus_dep,
    nlohmann_json_dep,
    dependency('libei-1.0', version: '>=1.3'),
    subproject('andromeda-services').get_variable('desk_system_dep'),
    dependency('xkbcommon'),
  ],
  install: true,
  install_dir: get_option('libexecdir'),
)

# --- tests -------------------------------------------------------------------

if not get_option('tests').disabled()
  capture_transform_test = executable(
    'capture-transform-test',
    'tests/capture_transform.cpp',
    include_directories: include_directories('src'),
  )
  test('capture-transform', capture_transform_test)

  test('sound-routes', executable(
    'sound-routes-test',
    'tests/sound_routes.cpp',
    include_directories: include_directories('src'),
  ))

  test('share-picker-live-state', executable(
    'live-state-test',
    'tests/live_state.cpp',
    include_directories: include_directories('src'),
  ))

  screencast_test_client = executable(
    'screencast-test-client',
    'tests/screencast_test_client.cpp',
    dependencies: [sdbus_dep, pipewire_dep],
  )

  fake_compositor_sources = ['tests/fake_compositor.cpp']
  foreach name : ['ext-foreign-toplevel-list-v1', 'ext-image-capture-source-v1', 'ext-image-copy-capture-v1']
    fake_compositor_sources += custom_target(
      name + '-server-protocol.h',
      input: protocols[name],
      output: name + '-server-protocol.h',
      command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
    )
    fake_compositor_sources += custom_target(
      'server-' + name + '-protocol.c',
      input: protocols[name],
      output: 'server-' + name + '-protocol.c',
      command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
    )
  endforeach
  fake_compositor = executable('fake-compositor', fake_compositor_sources, dependencies: dependency('wayland-server'))

  # Needs dbus-daemon and pipewire; skipped without them.
  test('share-lifetime', find_program('tests/share_lifetime.sh'),
    args: [portal_daemon, fake_compositor, screencast_test_client],
    timeout: 120,
  )

  test('display-gone-at-start', find_program('python3'),
    args: [meson.project_source_root() / '..' / 'tests' / 'display_gone_at_start_test.py', portal_daemon],
    timeout: 60,
  )

  buffer_params_test = executable(
    'pipewire-buffer-params-test',
    'tests/pipewire_buffer_params.cpp',
    include_directories: include_directories('src'),
    dependencies: [
      pipewire_dep,
      wayland_client_dep,
      libdrm_dep,
      gbm_dep,
      subproject('andromeda-services').get_variable('desk_system_dep'),
    ],
    # The test includes pipewire.cpp, so GCC treats its anonymous-namespace types as header types.
    cpp_args: ['-ffunction-sections', '-fdata-sections', '-Wno-subobject-linkage'],
    link_args: [
      '-Wl,--gc-sections',
      '-Wl,--wrap=gbm_device_get_format_modifier_plane_count',
      '-Wl,--wrap=gbm_bo_create_with_modifiers2',
      '-Wl,--wrap=gbm_bo_create_with_modifiers',
      '-Wl,--wrap=gbm_bo_create',
      '-Wl,--wrap=gbm_bo_get_modifier',
      '-Wl,--wrap=gbm_bo_get_plane_count',
      '-Wl,--wrap=gbm_bo_destroy',
      '-Wl,--wrap=gbm_device_destroy',
      '-Wl,--wrap=pw_stream_update_params',
    ],
  )
  test('pipewire-buffer-params', buffer_params_test)
endif

# --- picker ------------------------------------------------------------------

# The source sheet (src/share_picker): a andromeda-app-kit window over the asking app, started per Start request.
executable(
  'andromeda-share-picker',
  ['src/share_picker/main.cpp', 'src/share_picker/thumbnails.cpp', 'src/wayland/wayland.cpp']
    + protocol_sources,
  include_directories: include_directories('src'),
  dependencies: [
    subproject('andromeda-app-kit').get_variable('desk_app_dep'),
    wayland_client_dep,
    libdrm_dep,
    nlohmann_json_dep,
    dependency('gio-unix-2.0'),
    dependency('xkbcommon'),
  ],
  cpp_args: ['-DANDROMEDA_TRANSLATIONS_DIR="' + meson.current_source_dir() / 'translations' / 'share-picker' + '"'],
  install: true,
  install_dir: get_option('libexecdir'),
)
install_subdir('translations/share-picker',
  install_dir: get_option('datadir') / 'andromeda' / 'translations' / 'share-picker', strip_directory: true)

# --- data files --------------------------------------------------------------

install_data('data/andromeda.portal',
  install_dir: get_option('datadir') / 'xdg-desktop-portal' / 'portals')

install_data('data/andromeda-portals.conf',
  install_dir: get_option('datadir') / 'xdg-desktop-portal')

configure_file(
  input: 'data/org.freedesktop.impl.portal.desktop.andromeda.service.in',
  output: 'org.freedesktop.impl.portal.desktop.andromeda.service',
  configuration: conf_data,
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
)

configure_file(
  input: 'data/xdg-desktop-portal-andromeda.service.in',
  output: 'xdg-desktop-portal-andromeda.service',
  configuration: conf_data,
  install_dir: get_option('prefix') / 'lib' / 'systemd' / 'user',
)
