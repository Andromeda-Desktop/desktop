project('andromeda-calculator', ['c', 'cpp'],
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
_calculator_app = shared_library('andromeda-calculator',
  sources: files('src/app_main.cpp', 'src/calculator_app.cpp', 'src/calculator_history.cpp'),
  dependencies: _desk_app_sp.get_variable('desk_app_shared_dep'),
  cpp_args: _warnings + ['-DANDROMEDA_TRANSLATIONS_DIR="' + meson.current_source_dir() / 'translations' + '"'],
  install: true,
  install_dir: _app_dir,
  install_rpath: _app_dir,
)
executable('andromeda-calculator', 'src/main.cpp',
  link_with: _calculator_app,
  dependencies: _desk_app_sp.get_variable('desk_app_shared_dep').partial_dependency(includes: true),
  install: true,
  install_rpath: _app_dir,
)

install_data('data/dev.andromeda.Calculator.desktop', install_dir: get_option('datadir') / 'applications')
install_subdir('translations', install_dir: get_option('datadir') / 'andromeda' / 'translations' / 'calculator', strip_directory: true)
configure_file(
  input: 'data/dev.andromeda.Calculator.service.in',
  output: 'dev.andromeda.Calculator.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
)
install_data('data/icons/dev.andromeda.Calculator.svg', install_dir: get_option('datadir') / 'icons/hicolor/scalable/apps')

if not get_option('tests').disabled() and get_option('buildtype') != 'release'
  _history_test = executable('calculator_history_test',
    sources: files('tests/history_test.cpp', 'src/calculator_history.cpp'),
    dependencies: _desk_app_sp.get_variable('desk_app_shared_dep'),
    include_directories: include_directories('src'),
    override_options: ['b_ndebug=false'])
  test('calculator_history', _history_test)
  test('calculator_expression_edit', executable('calculator_expression_edit_test',
    sources: files('tests/expression_edit_test.cpp'),
    include_directories: include_directories('src'),
    override_options: ['b_ndebug=false']))
endif
