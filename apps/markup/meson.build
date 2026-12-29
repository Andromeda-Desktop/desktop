project('andromeda-markup', ['c', 'cpp'],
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
_desk_markup_dep = subproject('libdesk-markup').get_variable('desk_markup_dep')
_warnings = ['-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow']

_app_dir = get_option('prefix') / get_option('libdir') / 'andromeda'
_markup_app = shared_library('andromeda-markup',
  sources: files(
    'src/app_main.cpp',
    'src/canvas.cpp',
    'src/canvas_view.cpp',
    'src/earlier.cpp',
    'src/look.cpp',
    'src/markup_app.cpp',
    'src/markup_window.cpp',
    'src/painter.cpp',
  ),
  dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep'), _desk_markup_dep],
  cpp_args: _warnings + ['-DANDROMEDA_TRANSLATIONS_DIR="' + meson.current_source_dir() / 'translations' + '"'],
  install: true,
  install_dir: _app_dir,
  install_rpath: _app_dir,
)
executable('andromeda-markup', 'src/main.cpp',
  link_with: _markup_app,
  dependencies: _desk_app_sp.get_variable('desk_app_shared_dep').partial_dependency(includes: true),
  install: true,
  install_rpath: _app_dir,
)

install_data('data/dev.andromeda.Markup.desktop', install_dir: get_option('datadir') / 'applications')
install_subdir('translations', install_dir: get_option('datadir') / 'andromeda' / 'translations' / 'markup', strip_directory: true)
configure_file(
  input: 'data/dev.andromeda.Markup.service.in',
  output: 'dev.andromeda.Markup.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
)
install_data('data/icons/dev.andromeda.Markup.svg', install_dir: get_option('datadir') / 'icons/hicolor/scalable/apps')

if not get_option('tests').disabled() and get_option('buildtype') != 'release'
  test('markup_view', executable('markup_view_test',
    sources: files('tests/view_test.cpp', 'src/canvas_view.cpp', 'src/earlier.cpp', 'src/look.cpp'),
    include_directories: include_directories('src'),
    dependencies: _desk_markup_dep,
    override_options: ['b_ndebug=false']))
endif
