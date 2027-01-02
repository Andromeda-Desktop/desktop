project('andromeda-services', ['cpp'],
  version: '0.1.0',
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'cpp_extensions=false',
    'warning_level=0',
    'b_ndebug=if-release',
  ],
)

# D-Bus clients shared by the shell, the greeter and andromeda-app-kit apps (docs/architecture-v2.md §12b).
# Same standard-library settings as andromeda-ui and the shell: they link one archive, so the flags must match.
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

# core/log, core/poll_source and util/* live in andromeda-ui for now.
_desk_ui_sp = subproject('andromeda-ui')
_desk_ui_dep = _desk_ui_sp.get_variable('desk_ui_dep')

_deps = [
  _desk_ui_dep,
  dependency('sdbus-c++'),
  dependency('libsystemd'),
  dependency('gio-2.0'),
  dependency('gio-unix-2.0'), # GDesktopAppInfo: the types an app declares, its generic name
]

# Loaded on first use (core/lazy_library.h): compile flags only, plus LAZY_SONAME_<macro> with the soname of the
# library this build links against (the list as in andromeda-ui/meson.build).
_lazy_deps = []
_lazy_args = []
_lazy_sonames = []
foreach _l : [[dependency('cups'), 'cups', 'CUPS'], [dependency('libxcrypt'), 'crypt', 'LIBCRYPT']]
  _lazy_deps += _l[0].partial_dependency(compile_args: true, includes: true)
  _lazy_path = run_command(cpp.cmd_array(), '-print-file-name=lib' + _l[1] + '.so', check: true).stdout().strip()
  _lazy_soname = run_command(find_program('readelf'), '-d', _lazy_path, check: true, env: {'LC_ALL': 'C'}).stdout()
  _lazy_soname = _lazy_soname.split('Library soname: [')[1].split(']')[0]
  _lazy_args += '-DLAZY_SONAME_@0@="@1@"'.format(_l[2], _lazy_soname)
  _lazy_sonames += _lazy_soname
endforeach
configure_file(output: 'lazy-sonames.txt', command: ['printf', '%s\\n'] + _lazy_sonames, capture: true)

_sources = files(
  'src/calculator/calculation_worker.cpp',
  'src/dbus/andromeda/app_access.cpp',
  'src/markup/markup_wire.cpp',
  'src/notes/attach.cpp',
  'src/notes/capture.cpp',
  'src/notes/folder.cpp',
  'src/notes/index.cpp',
  'src/notes/links.cpp',
  'src/notes/merge.cpp',
  'src/notes/note.cpp',
  'src/notes/phrase.cpp',
  'src/notes/store.cpp',
  'src/dbus/andromeda/session_activity_watch.cpp',
  'src/dbus/andromeda/system_health_service.cpp',
  'src/dbus/andromeda/session_outdated.cpp',
  'src/dbus/andromeda/software_update_service.cpp',
  'src/dbus/andromeda/store_reach.cpp',
  'src/dbus/andromeda/store_service.cpp',
  'src/dbus/andromeda/proxy_notices.cpp',
  'src/dbus/andromeda/proxy_service.cpp',
  'src/dbus/mpris/mpris_service.cpp',
  'src/dbus/picture_text/dbus_picture_text_client.cpp',
  'src/dbus/picture_text/picture_text.cpp',
  'src/dbus/picture_text/picture_text_settings.cpp',
  'src/dbus/speech/dbus_speech_client.cpp',
  'src/dbus/shell1/shell_text_client.cpp',
  'src/dbus/link/link_lock_client.cpp',
  'src/dbus/link/link_phone_state.cpp',
  'src/dbus/link/phone_apps.cpp',
  'src/dbus/network/iwd_diagnostics.cpp',
  'src/dbus/network/network_lock_client.cpp',
  'src/dbus/network/agent_registration.cpp',
  'src/dbus/network/iwd_secret_agent.cpp',
  'src/dbus/network/iwd_service.cpp',
  'src/dbus/network/enterprise_cert_store.cpp',
  'src/dbus/network/network_backend.cpp',
  'src/dbus/network/network_display.cpp',
  'src/dbus/network/network_manager_service.cpp',
  'src/dbus/network/network_secret_agent.cpp',
  'src/dbus/network/wpa_supplicant_service.cpp',
  'src/dbus/network/nm_hotspot.cpp',
  'src/dbus/network/nm_profile.cpp',
  'src/dbus/network/nm_vpn_activation.cpp',
  'src/dbus/network/nm_vpn_secrets.cpp',
  'src/dbus/network/nm_vpn_settings.cpp',
  'src/dbus/network/nm_vpn_setup.cpp',
  'src/dbus/network/vpn_keeper.cpp',
  'src/dbus/network/openvpn_config.cpp',
  'src/dbus/network/openvpn_import.cpp',
  'src/dbus/network/vpn_notes.cpp',
  'src/dbus/network/vpn_read.cpp',
  'src/dbus/network/wireguard_config.cpp',
  'src/dbus/network/network_qr.cpp',
  'src/dbus/network/hotspot_clients.cpp',
  'src/dbus/bluetooth/bluetooth_agent.cpp',
  'src/dbus/bluetooth/bluetooth_service.cpp',
  'src/dbus/bluetooth/bluetooth_uuid_names.cpp',
  'src/system/app_graphics.cpp',
  'src/system/default_apps.cpp',
  'src/system/index_client.cpp',
  'src/system/index_files.cpp',
  'src/system/index_search.cpp',
  'src/system/launch_context.cpp',
  'src/system/open_terminal_here.cpp',
  'src/system/rfkill_helper.cpp',
  'src/dbus/notice_target.cpp',
  'src/dbus/service_notice.cpp',
  'src/core/process/process.cpp',
  'src/core/process/app_zygote.cpp',
  'src/core/process/app_zygote_server.cpp',
  'src/dbus/logind/logind_service.cpp',
  'src/dbus/logind/power_config_service.cpp',
  'src/dbus/power/power_profiles_service.cpp',
  'src/dbus/name_owner_watch.cpp',
  'src/dbus/bus_thread.cpp',
  'src/dbus/caller.cpp',
  'src/dbus/session_bus.cpp',
  'src/dbus/system_bus.cpp',
  'src/dbus/system_interactive_call.cpp',
  'src/dbus/accounts/account_files.cpp',
  'src/dbus/accounts/accounts_service.cpp',
  'src/dbus/idle/screensaver_service.cpp',
  'src/dbus/locale/locale_service.cpp',
  'src/dbus/systemd/systemd_unit_name.cpp',
  'src/dbus/systemd/systemd_units_service.cpp',
  'src/dbus/timedate/timedate_service.cpp',
  'src/dbus/modem/modem_manager_service.cpp',
  'src/dbus/polkit/polkit_agent.cpp',
  'src/dbus/polkit/polkit_session_support.cpp',
  'src/dbus/tray/fcitx_status.cpp',
  'src/dbus/tray/tray_service.cpp',
  'src/dbus/upower/upower_charge_limit_support.cpp',
  'src/dbus/portal/global_shortcuts_portal.cpp',
  'src/dbus/portal/global_shortcuts_session_state.cpp',
  'src/dbus/portal/background_portal.cpp',
  'src/dbus/portal/inhibit_portal.cpp',
  'src/dbus/portal/settings_portal.cpp',
  'src/dbus/appmenu/app_menu_registrar.cpp',
  'src/dbus/preview/quick_look_client.cpp',
  'src/dbus/sensor/ambient_light_service.cpp',
  'src/dbus/sensor/presence_service.cpp',
  'src/dbus/udisks/udisks_service.cpp',
  'src/dbus/upower/upower_service.cpp',
  'src/printing/cups_printers.cpp',
  'src/printing/print_settings.cpp',
  'protocols/ipc_channel.cpp',
)

_inc = include_directories('src', '.')

desk_system_lib = static_library('desk_system',
  sources: _sources,
  dependencies: _deps + _lazy_deps,
  include_directories: _inc,
  # Event-driven service clients: -Os halves their code at no measured cost. Target arguments follow the build's -O
  # level, so it wins; debug builds stay unoptimised.
  cpp_args: ['-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow']
    + _lazy_args + (get_option('optimization') in ['0', 'g'] ? [] : ['-Os']),
)

desk_system_dep = declare_dependency(
  link_with: desk_system_lib,
  dependencies: _deps,
  include_directories: _inc,
)

if not get_option('tests').disabled()
  test('picture_text', executable('picture_text_test', 'tests/picture_text_test.cpp', 'src/dbus/picture_text/picture_text.cpp',
    dependencies: dependency('glib-2.0'), include_directories: _inc))
  test('index_files', executable('index_files_test', 'tests/index_files_test.cpp', link_with: desk_system_lib,
    dependencies: _deps, include_directories: _inc))
  test('requested', executable('requested_test', 'tests/requested_test.cpp', link_with: desk_system_lib,
    dependencies: _deps, include_directories: _inc))
  test('index_search', executable('index_search_test', 'tests/index_search_test.cpp', link_with: desk_system_lib,
    dependencies: _deps, include_directories: _inc))
  _notes_tests = ['notes_capture', 'notes_model', 'notes_phrase', 'notes_store']
  _notes_test_sources = []
  foreach _name : _notes_tests
    _notes_test_sources += files('tests' / (_name + '_test.cpp'))
  endforeach
  _notes_test_exe = executable('test-notes', _notes_test_sources,
    configure_file(input: _desk_ui_sp.get_variable('desk_test_main'), output: 'test-notes.cpp',
      configuration: {'TEST_NAMES': '"' + '", "'.join(_notes_tests) + '"'}),
    link_with: desk_system_lib, dependencies: _deps, include_directories: _inc,
    override_options: _desk_ui_sp.get_variable('desk_group_test_options'),
    cpp_args: _desk_ui_sp.get_variable('desk_group_test_args'))
  foreach _name : _notes_tests
    test(_name, _notes_test_exe, args: [_name], timeout: 300)
  endforeach
  test('test_symbol_clashes', find_program('python3'),
    args: [_desk_ui_sp.get_variable('desk_test_symbol_clashes'), find_program('nm').full_path(), _notes_test_exe], timeout: 120)
  _dbus_run_session = find_program('dbus-run-session', required: false)
  if _dbus_run_session.found()
    test('picture_text_client', _dbus_run_session, args: ['--',
      executable('picture_text_client_test', 'tests/picture_text_client_test.cpp', link_with: desk_system_lib,
        dependencies: _deps, include_directories: _inc)])
    test('shell_text_client', _dbus_run_session, args: ['--',
      executable('shell_text_client_test', 'tests/shell_text_client_test.cpp', link_with: desk_system_lib,
        dependencies: _deps, include_directories: _inc)])
    test('secret_agents', _dbus_run_session, args: ['--',
      executable('secret_agents_test', 'tests/secret_agents_test.cpp', link_with: desk_system_lib,
        dependencies: _deps, include_directories: _inc)])
    test('network_manager', _dbus_run_session, args: ['--',
      executable('network_manager_test', 'tests/network_manager_test.cpp', link_with: desk_system_lib,
        dependencies: _deps, include_directories: _inc)])
    # The bus has no service directories, so no real proxy service is started.
    test('proxy_service', _dbus_run_session, args: [
      '--config-file=' + meson.current_source_dir() / '..' / 'tests' / 'e2e' / 'private-bus.conf',
      '--',
      executable('proxy_service_test', 'tests/proxy_service_test.cpp', link_with: desk_system_lib,
        dependencies: _deps, include_directories: _inc)])
  endif
endif

if not get_option('calculator').disabled()
  _qalculate_dep = dependency('libqalculate', required: get_option('calculator'))
  if _qalculate_dep.found()
    noctalia_calc_module = shared_module('noctalia-calc',
      sources: files('src/calculator/calc_engine.cpp'),
      dependencies: [_qalculate_dep, dependency('libxml-2.0')],
      include_directories: include_directories('src'),
      name_prefix: '',
      gnu_symbol_visibility: 'hidden',
      install: true,
      install_dir: get_option('libdir') / 'noctalia',
    )
  endif
endif
