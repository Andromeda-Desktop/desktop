project('andromeda-time', ['c', 'cpp'],
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'cpp_extensions=false',
    'warning_level=0',
    'b_ndebug=if-release',
  ],
)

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

_desk_app_sp = subproject('andromeda-app-kit', default_options: ['shared_app_lib=true'])
_toml = dependency('tomlplusplus').partial_dependency(includes: true) # header-only: no library to link
_warnings = ['-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow']

_app_dir = get_option('prefix') / get_option('libdir') / 'andromeda'
_time_app = shared_library('andromeda-time',
  sources: files('src/alarm_data.cpp', 'src/alarm_form.cpp', 'src/app_main.cpp', 'src/quick_event.cpp', 'src/stopwatch.cpp',
    'src/time_alarms.cpp', 'src/time_data.cpp', 'src/time_event.cpp',
    'src/time_month.cpp', 'src/time_parts.cpp', 'src/time_ruler.cpp',
    'src/time_rules.cpp', 'src/time_sidebar.cpp', 'src/time_stopwatch.cpp', 'src/time_today.cpp', 'src/time_timers.cpp', 'src/time_week.cpp', 'src/time_window.cpp', 'src/time_words.cpp',
    'src/time_world.cpp', 'src/timer_data.cpp'),
  dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep'), _toml],
  cpp_args: _warnings + ['-DANDROMEDA_TRANSLATIONS_DIR="' + meson.current_source_dir() / 'translations' + '"'],
  install: true,
  install_dir: _app_dir,
  install_rpath: _app_dir,
)
executable('andromeda-time', 'src/main.cpp',
  link_with: _time_app,
  dependencies: _desk_app_sp.get_variable('desk_app_shared_dep').partial_dependency(includes: true),
  install: true,
  install_rpath: _app_dir,
)

install_data('data/dev.andromeda.Time.desktop', install_dir: get_option('datadir') / 'applications')
install_data('translations/en.json', install_dir: get_option('datadir') / 'andromeda' / 'translations' / 'time')
configure_file(
  input: 'data/dev.andromeda.Time.service.in',
  output: 'dev.andromeda.Time.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
)
install_data('data/icons/dev.andromeda.Time.svg', install_dir: get_option('datadir') / 'icons/hicolor/scalable/apps')

if not get_option('tests').disabled() and get_option('buildtype') != 'release'
  foreach name, sources : {
    'time_rules': ['src/time_rules.cpp'],
    'quick_event': ['src/quick_event.cpp'],
    'time_event': ['src/time_event.cpp', 'src/time_parts.cpp', 'src/time_words.cpp', 'src/time_rules.cpp',
      'src/time_data.cpp', 'src/quick_event.cpp'],
    'alarm_data': ['src/alarm_data.cpp', 'src/time_rules.cpp'],
    'stopwatch': ['src/stopwatch.cpp'],
    'timer_data': ['src/timer_data.cpp'],
    'time_words': ['src/time_words.cpp', 'src/time_rules.cpp', 'src/time_data.cpp'],
  }
    test(name, executable(name + '_test',
      sources: files('tests' / name + '_test.cpp', sources),
      dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep'), _toml],
      include_directories: include_directories('src'),
      cpp_args: _warnings + ['-DANDROMEDA_TRANSLATIONS_DIR="' + meson.current_source_dir() / 'translations' + '"'],
      override_options: ['b_ndebug=false']))
  endforeach
  _dbus_run_session = find_program('dbus-run-session', required: false)
  if _dbus_run_session.found()
    _city_file_exe = executable('city_file_test',
      sources: files('tests/city_file_test.cpp', 'src/time_data.cpp', 'src/time_rules.cpp'),
      dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep'), _toml],
      include_directories: include_directories('src'), cpp_args: _warnings)
    test('city_file', _dbus_run_session, args: ['--', _city_file_exe.full_path()], depends: _city_file_exe)
  endif
endif
