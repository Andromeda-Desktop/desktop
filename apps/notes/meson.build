project('andromeda-notes', ['c', 'cpp'],
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'cpp_extensions=false',
    'warning_level=0',
    'b_ndebug=if-release',
  ],
)

# Throwaway: builds the page alone. The app window's meson.build replaces this file.
_warnings = ['-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow']
_desk_app = subproject('libdesk-app', default_options: ['shared_app_lib=true']).get_variable('desk_app_shared_dep')

_page = static_library('notes_page', 'src/page.cpp', 'src/page_files.cpp', 'src/page_marks.cpp', 'src/page_panel.cpp',
  'src/page_time.cpp',
  dependencies: _desk_app, cpp_args: _warnings)
test('page_time', executable('page_time_test', 'tests/page_time_test.cpp', link_with: _page, dependencies: _desk_app,
  include_directories: include_directories('src'), cpp_args: _warnings), timeout: 120)

test('page_marks', executable('page_marks_test', 'tests/page_marks_test.cpp', link_with: _page, dependencies: _desk_app,
  include_directories: include_directories('src'), cpp_args: _warnings), timeout: 120)
test('page_share', executable('page_share_test', 'tests/page_share_test.cpp', link_with: _page, dependencies: _desk_app,
  include_directories: include_directories('src'), cpp_args: _warnings), timeout: 300)

# The notes storage tests of the shell, built here so that the shell need not be.
foreach name : ['notes_model', 'notes_store', 'notes_phrase', 'notes_capture']
  test(name, executable(name + '_test', '../../shell/tests' / name + '_test.cpp', dependencies: _desk_app,
    include_directories: include_directories('../../shell'), cpp_args: ['-Wall', '-Wextra', '-Wno-missing-field-initializers']),
    timeout: 300)
endforeach

executable('notes-page-dev', 'dev/page_window.cpp',link_with: _page, dependencies: _desk_app,
  include_directories: include_directories('src'),
  cpp_args: _warnings + ['-DANDROMEDA_TRANSLATIONS_DIR="' + meson.current_source_dir() / 'translations' + '"'])
