project('andromeda-app-store', ['c', 'cpp'],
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
_warnings = ['-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow']

_app_dir = get_option('prefix') / get_option('libdir') / 'andromeda'
_store_sources = files('src/app_main.cpp', 'src/desktop_file.cpp', 'src/file_window.cpp', 'src/store_data.cpp', 'src/store_list.cpp', 'src/store_origins.cpp', 'src/store_pages.cpp', 'src/store_parts.cpp',
  'src/store_reviews.cpp', 'src/store_sets.cpp', 'src/store_sidebar.cpp', 'src/store_updates.cpp', 'src/store_window.cpp', 'src/store_words.cpp', 'src/store_yours.cpp')
_store_app = shared_library('andromeda-app-store',
  sources: _store_sources,
  dependencies: _desk_app_sp.get_variable('desk_app_shared_dep'),
  cpp_args: _warnings + ['-DANDROMEDA_TRANSLATIONS_DIR="' + meson.current_source_dir() / 'translations' + '"'],
  install: true,
  install_dir: _app_dir,
  install_rpath: _app_dir,
)
executable('andromeda-app-store', 'src/main.cpp',
  link_with: _store_app,
  dependencies: _desk_app_sp.get_variable('desk_app_shared_dep').partial_dependency(includes: true),
  install: true,
  install_rpath: _app_dir,
)

install_data('data/dev.andromeda.AppStore.desktop', install_dir: get_option('datadir') / 'applications')
install_data('data/dev.andromeda.AppStore.xml', install_dir: get_option('datadir') / 'mime' / 'packages')
install_data('translations/en.json', install_dir: get_option('datadir') / 'andromeda' / 'translations' / 'store')
configure_file(
  input: 'data/dev.andromeda.AppStore.service.in',
  output: 'dev.andromeda.AppStore.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
)
install_data('data/icons/dev.andromeda.AppStore.svg', install_dir: get_option('datadir') / 'icons/hicolor/scalable/apps')

if not get_option('tests').disabled() and get_option('buildtype') != 'release'
  test('store_words', executable('store_words_test',
    sources: files('tests/store_words_test.cpp', 'src/store_words.cpp'),
    dependencies: _desk_app_sp.get_variable('desk_app_shared_dep'),
    include_directories: include_directories('src'),
    cpp_args: _warnings + ['-DANDROMEDA_TRANSLATIONS_DIR="' + meson.current_source_dir() / 'translations' + '"'],
    override_options: ['b_ndebug=false']))
  _dbus_run_session = find_program('dbus-run-session', required: false)
  if _dbus_run_session.found()
    _store_state_exe = executable('store_state_dbus_test',
      sources: files('tests/store_state_dbus_test.cpp', 'src/store_data.cpp', 'src/desktop_file.cpp', 'src/store_words.cpp'),
      dependencies: _desk_app_sp.get_variable('desk_app_shared_dep'),
      include_directories: include_directories('src'), cpp_args: _warnings)
    test('store_state_dbus', _dbus_run_session, args: ['--', _store_state_exe.full_path()], depends: _store_state_exe)
  endif
endif
