project('andromeda-notes', ['c', 'cpp'],
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'cpp_extensions=false',
    'warning_level=0',
    'b_ndebug=if-release',
  ],
)

# Notes (rulebook §9.17): a andromeda-app-kit client over the notes storage of andromeda-services.
cpp = meson.get_compiler('cpp')
if cpp.get_define('_LIBCPP_VERSION', prefix: '#include <version>') != ''
  add_project_arguments('-fexperimental-library', language: 'cpp')
  add_project_link_arguments('-lc++experimental', language: 'cpp')
endif

_warnings = ['-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow']

_desk_app_sp = subproject('andromeda-app-kit', default_options: ['shared_app_lib=true'])
_desk_app = _desk_app_sp.get_variable('desk_app_shared_dep')

_model = static_library('notes_model', 'src/open_note.cpp', 'src/places.cpp', 'src/library.cpp', 'src/unsaved.cpp',
  'src/page_marks.cpp', 'src/page_time.cpp', 'src/key_points.cpp',
  dependencies: _desk_app, cpp_args: _warnings)
_page = static_library('notes_page', 'src/page.cpp', 'src/page_files.cpp', 'src/page_panel.cpp', 'src/line_ink.cpp',
  link_with: _model, dependencies: _desk_app, cpp_args: _warnings)

if not get_option('tests').disabled()
  test('open_note', executable('open_note_test', 'tests/open_note_test.cpp', link_with: _model, dependencies: _desk_app,
    include_directories: include_directories('src'), cpp_args: _warnings), timeout: 120)
  test('library', executable('library_test', 'tests/library_test.cpp', link_with: _model, dependencies: _desk_app,
    include_directories: include_directories('src'), cpp_args: _warnings), timeout: 120)
  test('page_marks', executable('page_marks_test', 'tests/page_marks_test.cpp', link_with: _model, dependencies: _desk_app,
    include_directories: include_directories('src'), cpp_args: _warnings), timeout: 120)
  test('key_points', executable('key_points_test', 'tests/key_points_test.cpp', link_with: _model, dependencies: _desk_app,
    include_directories: include_directories('src'), cpp_args: _warnings), timeout: 120)
  benchmark('notes', executable('bench_notes', 'tests/bench_notes.cpp', link_with: _model, dependencies: _desk_app,
    include_directories: include_directories('src'), cpp_args: _warnings, build_by_default: false), timeout: 600)
  test('page_time', executable('page_time_test', 'tests/page_time_test.cpp', link_with: _page, dependencies: _desk_app,
    include_directories: include_directories('src'), cpp_args: _warnings), timeout: 120)
  test('page_share', executable('page_share_test', 'tests/page_share_test.cpp', link_with: _page, dependencies: _desk_app,
    include_directories: include_directories('src'), cpp_args: _warnings), timeout: 300)

  # The notes storage tests of the shell, built here so that the shell need not be. In the whole desktop's build the
  # shell runs them.
  if not meson.is_subproject()
    foreach name : ['notes_model', 'notes_store', 'notes_phrase', 'notes_capture']
      test(name, executable(name + '_test', '../../shell/tests' / name + '_test.cpp', dependencies: _desk_app,
        include_directories: include_directories('../../shell'), cpp_args: ['-Wall', '-Wextra', '-Wno-missing-field-initializers'],
        override_options: ['b_ndebug=false']), timeout: 300)
    endforeach
  endif
endif

_app_dir = get_option('prefix') / get_option('libdir') / 'andromeda'
# The app is a library (desk_app_main) so andromeda-appd can load it in a forked child; the executable only calls it.
_notes_app = shared_library('andromeda-notes',
  'src/app_main.cpp',
  'src/note_hub.cpp',
  'src/note_list.cpp',
  'src/notes_actions.cpp',
  'src/notes_app.cpp',
  'src/notes_window.cpp',
  'src/pin_window.cpp',
  'src/points_view.cpp',
  'src/sidebar.cpp',
  link_with: [_page, _model],
  dependencies: _desk_app,
  cpp_args: _warnings + ['-DANDROMEDA_TRANSLATIONS_DIR="' + meson.current_source_dir() / 'translations' + '"'],
  install: true,
  install_dir: _app_dir,
  install_rpath: _app_dir,
)
executable('andromeda-notes', 'src/main.cpp',
  link_with: _notes_app,
  dependencies: _desk_app.partial_dependency(includes: true),
  install: true,
  install_rpath: _app_dir,
)

install_data('data/dev.andromeda.Notes.desktop', install_dir: get_option('datadir') / 'applications')
install_data('translations/en.json', install_dir: get_option('datadir') / 'andromeda' / 'translations' / 'notes')
# DBusActivatable=true in the .desktop file: the bus starts the app by its id, then calls Activate or Open.
configure_file(
  input: 'data/dev.andromeda.Notes.service.in',
  output: 'dev.andromeda.Notes.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
)
install_data('data/icons/dev.andromeda.Notes.svg', install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps')
