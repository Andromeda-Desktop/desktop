project('andromeda-app-kit', ['c', 'cpp'],
  version: '0.1.0',
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'cpp_extensions=false',
    'warning_level=0',
    'b_ndebug=if-release',
  ],
)

# The app frame for first-party apps (docs/apps.md §2): run loop, window frame, commands, state, single instance.
# Same standard-library settings as andromeda-ui: they link one archive, so the flags must match.
cpp = meson.get_compiler('cpp')
is_libcxx = cpp.get_define('_LIBCPP_VERSION', prefix: '#include <version>') != ''
if is_libcxx
  add_project_arguments('-fexperimental-library', language: 'cpp')
  add_project_link_arguments('-lc++experimental', language: 'cpp')
endif
if get_option('buildtype') != 'release'
  if is_libcxx
    add_project_arguments('-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE', language: 'cpp')
  else
    add_project_arguments('-D_GLIBCXX_ASSERTIONS', language: 'cpp')
  endif
endif
if get_option('buildtype') in ['release', 'plain']
  add_project_arguments('-ffunction-sections', '-fdata-sections', language: 'cpp')
endif

is_wayland = get_option('platform') == 'wayland'
_desk_ui_sp = subproject('andromeda-ui', default_options: ['platform=' + get_option('platform')])
_desk_ui_dep = _desk_ui_sp.get_variable('desk_ui_dep')
# The shared test starter, for the unit tests of the apps too.
desk_test_main = _desk_ui_sp.get_variable('desk_test_main')
desk_group_test_options = _desk_ui_sp.get_variable('desk_group_test_options')
desk_group_test_args = _desk_ui_sp.get_variable('desk_group_test_args')
desk_test_symbol_clashes = _desk_ui_sp.get_variable('desk_test_symbol_clashes')

_deps = [
  _desk_ui_dep,
  dependency('nlohmann_json'),
  dependency('xkbcommon'),
  dependency('gio-2.0'),
  dependency('threads'),
]
# The Linux session services (D-Bus, portals, AT-SPI, zygote) and the accessors for apps that still call Wayland.
if is_wayland
  _deps += [
    subproject('andromeda-services').get_variable('desk_system_dep'),
    dependency('sdbus-c++'),
    dependency('wayland-client'),
  ]
  _platform_sources = files(
    'src/app/app_notifier_dbus.cpp',
    'src/app/app_services_linux.cpp',
    'src/app/app_updater_none.cpp',
    'src/app/appearance.cpp',
    'src/app/session_monitor.cpp',
    'src/app/file_chooser.cpp',
    'src/app/print_dialog.cpp',
    'src/app/single_instance.cpp',
    'src/app/document_open_bus.cpp',
    'src/app/script_notice.cpp',
    'src/app/wayland_accessors.cpp',
    'src/files/file_ops_client.cpp',
    'src/share/link_share.cpp',
    'src/share/share_menu.cpp',
  )
else
  add_languages('objcpp', native: false)
  _platform_sources = files('src/app/app_notifier_macos.mm', 'src/app/app_notifier_macos_app.cpp', 'src/app/app_services_none.cpp', 'src/app/app_updater_macos.cpp', 'src/app/file_chooser_macos.mm', 'src/app/print_dialog_none.cpp',
    'src/app/open_with_macos.mm', 'src/app/show_in_finder_macos.mm')
  _deps += dependency('appleframeworks', modules: ['AppKit', 'UniformTypeIdentifiers', 'UserNotifications'])
endif

_inc = include_directories('src')
_warnings = ['-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow']

desk_app_lib = static_library('desk_app',
  sources: _platform_sources + files(
    'src/app/app_loop.cpp',
    'src/app/glib_source.cpp',
    'src/app/app_popover.cpp',
    'src/app/app_window.cpp',
    'src/app/sidebar_strip.cpp',
    'src/app/split_view.cpp',
    'src/app/window_toast.cpp',
    'src/app/pane_slide.cpp',
    'src/app/command_table.cpp',
    'src/app/command_palette.cpp',
    'src/app/palette_model.cpp',
    'src/app/app_clipboard.cpp',
    'src/app/desk_app.cpp',
    'src/app/state_store.cpp',
    'src/app/config_file.cpp',
    'src/app/prefs_inspector.cpp',
  ),
  dependencies: _deps,
  include_directories: _inc,
  cpp_args: _warnings,
  objcpp_args: _warnings + ['-fobjc-arc'],
)

desk_app_dep = declare_dependency(
  link_with: desk_app_lib,
  dependencies: _deps,
  include_directories: _inc,
)

if get_option('devel') and not meson.is_subproject()
  # An installed, static libdesk for apps outside this tree (Link's window): pkg-config --static andromeda-desk.
  _ui_sp_dev = subproject('andromeda-ui')
  _dev_whole = [desk_app_lib, _ui_sp_dev.get_variable('desk_ui_lib')]
  _dev_src = [meson.current_source_dir() / 'src', meson.current_source_dir() / 'subprojects/andromeda-ui/src']
  _dev_protocols = [meson.current_source_dir() / 'subprojects/andromeda-ui/protocols']
  if is_wayland
    _dev_whole += subproject('andromeda-services').get_variable('desk_system_lib')
    _dev_src += meson.current_source_dir() / 'subprojects/andromeda-services/src'
    _dev_protocols += meson.current_source_dir() / 'subprojects/andromeda-services/protocols'
    _dev_private = ['-ldl', '-pthread']
  else
    _dev_private = [] # meson adds the frameworks of the dependencies
  endif
  _dev_lib = static_library('andromeda-desk',
    link_whole: _dev_whole,
    install: true,
    install_tag: 'devel',
  )
  _inc_dir = get_option('includedir') / 'andromeda-desk'
  _assets_dir = get_option('datadir') / 'andromeda-desk' / 'assets'
  import('pkgconfig').generate(
    name: 'andromeda-desk',
    description: 'Andromeda libdesk app frame, UI toolkit and session services (static)',
    version: meson.project_version(),
    libraries: _dev_lib,
    libraries_private: _dev_private,
    subdirs: 'andromeda-desk',
    extra_cflags: _ui_sp_dev.get_variable('_tokens_runtime'),
    variables: {'assetsdir': '${prefix}' / _assets_dir},
  )
  meson.add_install_script('tools/install-headers.sh', _inc_dir, _dev_src, '--protocols', _dev_protocols,
    '--generated', _ui_sp_dev.get_variable('desk_ui_generated_include_root'), _ui_sp_dev.get_variable('_protocol_headers'),
    install_tag: 'devel',
  )
  test('sdk_generated_headers', find_program('bash'), args: [files('tests/install_headers.sh'), files('tools/install-headers.sh')] + cpp.cmd_array())
  install_subdir(_ui_sp_dev.get_variable('desk_ui_assets_dir'), install_dir: _assets_dir, strip_directory: true,
    exclude_files: ['andromeda-wallpaper.png'], exclude_directories: ['live'], install_tag: 'devel')
endif

if not is_wayland or (meson.is_subproject() and not get_option('shared_app_lib'))
  subdir_done()
endif

# Apps link libdesk as one shared library, so every app and andromeda-appd map the same code pages; shell, greeter,
# preview and portal keep the static libraries. Consumers get headers and external libraries, not the archives.
_ui_sp = subproject('andromeda-ui')
_system_sp = subproject('andromeda-services')
desk_shared_lib = shared_library('andromeda-desk',
  link_whole: [desk_app_lib, _system_sp.get_variable('desk_system_lib'), _ui_sp.get_variable('desk_ui_lib')],
  dependencies: _deps,
  link_args: '-Wl,-Bsymbolic-functions',
  install: true,
  install_dir: get_option('libdir') / 'andromeda',
  install_tag: 'libdesk',
)
desk_app_shared_dep = declare_dependency(
  link_with: desk_shared_lib,
  dependencies: [
    _desk_ui_dep.partial_dependency(compile_args: true, includes: true, sources: true),
    _system_sp.get_variable('desk_system_dep').partial_dependency(compile_args: true, includes: true),
    dependency('nlohmann_json'), dependency('xkbcommon'), dependency('gio-2.0'), dependency('threads'),
    dependency('sdbus-c++'), dependency('libsystemd'), dependency('wayland-client'),
  ] + _ui_sp.get_variable('_system_deps'),
  include_directories: _inc,
)

_apps_dir = get_option('prefix') / get_option('libdir') / 'andromeda'
executable('andromeda-appd', 'src/appd/appd_main.cpp',
  dependencies: desk_app_shared_dep,
  cpp_args: _warnings + ['-DANDROMEDA_APPS_DIR="' + _apps_dir + '"'],
  install: true,
  install_dir: get_option('libexecdir'),
  install_rpath: _apps_dir,
  install_tag: 'libdesk',
)
# The colour-scheme packages every app lists (andromeda-ui ui/themes): <datadir>/andromeda/themes.
install_subdir(_ui_sp.get_variable('desk_ui_themes_dir'), install_dir: get_option('datadir') / 'andromeda',
  install_tag: 'libdesk')
configure_file(
  input: 'data/andromeda-appd.service.in',
  output: 'andromeda-appd.service',
  configuration: {'appd': get_option('prefix') / get_option('libexecdir') / 'andromeda-appd'},
  install_dir: get_option('prefix') / 'lib' / 'systemd' / 'user',
  install_tag: 'libdesk',
)

if meson.is_subproject()
  subdir_done()
endif

executable('desk-app-sample', 'examples/sample_app.cpp',
  dependencies: desk_app_dep,
  cpp_args: _warnings,
)

_dbus_run_session = find_program('dbus-run-session')
if is_wayland
  test('document_open_bus', _dbus_run_session,
    args: ['--', executable('document_open_bus_test', 'tests/document_open_bus_test.cpp', dependencies: desk_app_dep,
      cpp_args: _warnings)],
    timeout: 30,
  )
endif

_test_groups = {
  'test-app': ['app_clipboard', 'app_lifecycle', 'app_update', 'command_palette', 'command_table', 'floating_sidebar',
    'glib_source', 'i18n_domains', 'notice_keys', 'palette_model', 'shown_timer', 'window_header'],
  'test-files': ['batch_rename', 'config_file', 'file_model', 'file_model_bench', 'file_watcher', 'settings_file',
    'state_store', 'thumbnail_pipeline', 'thumbnail_service', 'type_ahead'],
}
_group_test_exes = []
foreach _program, _names : _test_groups
  _test_sources = []
  foreach _name : _names
    _test_sources += files('tests' / (_name + '_test.cpp'))
  endforeach
  _exe = executable(_program, _test_sources,
    configure_file(input: desk_test_main, output: _program + '.cpp',
      configuration: {'TEST_NAMES': '"' + '", "'.join(_names) + '"'}),
    dependencies: desk_app_dep, override_options: desk_group_test_options,
    cpp_args: _warnings + desk_group_test_args)
  _group_test_exes += _exe
  foreach _name : _names
    test(_name, _exe, args: [_name])
  endforeach
endforeach
test('test_symbol_clashes', find_program('python3'),
  args: [desk_test_symbol_clashes, find_program('nm').full_path()] + _group_test_exes,
  timeout: 120)
# The zygote's g_thread_new interposer restarts Pango's worker in each child; the executable must export it.
test('app_zygote', executable('app_zygote_test', 'tests/app_zygote_test.cpp', dependencies: desk_app_dep,
  cpp_args: _warnings, link_args: '-Wl,--export-dynamic-symbol=g_thread_new'), timeout: 30)
_single_instance_test = executable('single_instance_test', 'tests/single_instance_test.cpp',
  dependencies: desk_app_dep, cpp_args: _warnings)
test('single_instance', _dbus_run_session,
  args: ['--', _single_instance_test],
  timeout: 30,
)
test('a11y_bus_restart', _dbus_run_session,
  args: ['--', executable('a11y_bus_restart_test', 'tests/a11y_bus_restart_test.cpp', dependencies: desk_app_dep,
    cpp_args: _warnings)],
  timeout: 30,
)
test('document_open_bus', find_program('bash'), args: [files('tests/document_open_bus.sh'), _single_instance_test],
  timeout: 30,
)
test('appearance_portal', _dbus_run_session,
  args: ['--config-file=' + meson.current_source_dir() / 'tests/isolated-bus.conf', '--', executable('appearance_portal_test', 'tests/appearance_portal_test.cpp', dependencies: desk_app_dep,
    cpp_args: _warnings)],
  timeout: 30,
)
test('file_chooser', _dbus_run_session,
  args: ['--config-file=' + meson.current_source_dir() / 'tests/isolated-bus.conf', '--',
    executable('file_chooser_test', 'tests/file_chooser_test.cpp', dependencies: desk_app_dep, cpp_args: _warnings)],
  timeout: 30,
)
test('file_chooser_concurrent', _dbus_run_session,
  args: ['--config-file=' + meson.current_source_dir() / 'tests/isolated-bus.conf', '--',
    executable('file_chooser_concurrent_test', 'tests/file_chooser_concurrent_test.cpp', dependencies: desk_app_dep, cpp_args: _warnings)],
  timeout: 30,
)
test('print_dialog', _dbus_run_session,
  args: ['--config-file=' + meson.current_source_dir() / 'tests/isolated-bus.conf', '--',
    executable('print_dialog_test', 'tests/print_dialog_test.cpp', dependencies: desk_app_dep, cpp_args: _warnings)],
  timeout: 30,
)
test('link_share', _dbus_run_session,
  args: ['--config-file=' + meson.current_source_dir() / 'tests/isolated-bus.conf', '--',
    executable('link_share_test', 'tests/link_share_test.cpp', dependencies: desk_app_dep, cpp_args: _warnings)],
  timeout: 30,
)
test('file_ops_client', _dbus_run_session,
  args: ['--', executable('file_ops_client_test', 'tests/file_ops_client_test.cpp', dependencies: desk_app_dep,
    cpp_args: _warnings)],
  timeout: 30,
)
