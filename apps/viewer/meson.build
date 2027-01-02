project('andromeda-viewer', ['c', 'cpp'],
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'cpp_extensions=false',
    'warning_level=0',
    'b_ndebug=if-release',
  ],
)

# Viewer (docs/apps.md §4, .agent/DESIGN-viewer.md): a andromeda-app-kit client. PDFs decode in andromeda-preview's
# sandboxed helper; images through glycin, as in Quick Look.
cpp = meson.get_compiler('cpp')
if cpp.get_define('_LIBCPP_VERSION', prefix: '#include <version>') != ''
  add_project_arguments('-fexperimental-library', language: 'cpp')
  add_project_link_arguments('-lc++experimental', language: 'cpp')
endif

_warnings = ['-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow']

_model = static_library('viewer_model', 'src/compare_list.cpp', 'src/document_model.cpp', 'src/form_fields.cpp', 'src/hide_list.cpp', 'src/marks.cpp', 'src/office_places.cpp', 'src/page_order.cpp', 'src/reading_list.cpp', 'src/remarks.cpp', 'src/save_file.cpp', 'src/seals.cpp', 'src/tab_set.cpp', cpp_args: _warnings)

if not get_option('tests').disabled()
  test('document_model', executable('document_model_test', 'tests/document_model_test.cpp', link_with: _model,
    include_directories: include_directories('src'), cpp_args: _warnings))
  test('tab_set', executable('tab_set_test', 'tests/tab_set_test.cpp', link_with: _model,
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('save_file', executable('save_file_test', 'tests/save_file_test.cpp', link_with: _model,
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('reading_list', executable('reading_list_test', 'tests/reading_list_test.cpp', link_with: _model,
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('marks', executable('marks_test', 'tests/marks_test.cpp', link_with: _model,
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('remarks', executable('remarks_test', 'tests/remarks_test.cpp', link_with: _model,
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('chapters', executable('chapters_test', 'tests/chapters_test.cpp', 'src/chapters.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('spoken_text', executable('spoken_text_test', 'tests/spoken_text_test.cpp', 'src/spoken_text.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('flowing_text', executable('flowing_text_test', 'tests/flowing_text_test.cpp', 'src/flowing_text.cpp', 'src/spoken_text.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('links', executable('links_test', 'tests/links_test.cpp', 'src/links.cpp',
    include_directories: include_directories('src'), dependencies: dependency('glib-2.0'), cpp_args: _warnings))

  test('page_sheet', executable('page_sheet_test', 'tests/page_sheet_test.cpp', 'src/page_sheet.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('upload_retry', executable('upload_retry_test', 'tests/upload_retry_test.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('page_order', executable('page_order_test', 'tests/page_order_test.cpp', link_with: _model,
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('hide_list', executable('hide_list_test', 'tests/hide_list_test.cpp', link_with: _model,
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('compare_list', executable('compare_list_test', 'tests/compare_list_test.cpp', link_with: _model,
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('form_fields', executable('form_fields_test', 'tests/form_fields_test.cpp', link_with: _model,
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('office_places', executable('office_places_test', 'tests/office_places_test.cpp', link_with: _model,
    include_directories: include_directories('src'), cpp_args: _warnings))
endif

_gnutls = dependency('gnutls', version: '>=3.7')

_desk_app_sp = subproject('andromeda-app-kit', default_options: ['shared_app_lib=true'])
_preview_sp = subproject('andromeda-preview')
_preview_dep = _preview_sp.get_variable('preview_client_dep')

if not get_option('tests').disabled()
  test('changes_again', executable('changes_again_test', 'tests/changes_again_test.cpp', 'src/annotations.cpp', 'src/opened_file.cpp', 'src/unsaved_changes.cpp',
    include_directories: include_directories('src'), link_with: _model,
    dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep'), _preview_dep, dependency('cairo-pdf'), dependency('pangocairo')],
    cpp_args: _warnings), env: ['ANDROMEDA_PREVIEW_HELPER=' + _preview_sp.get_variable('helper_bin').full_path()],
    depends: _preview_sp.get_variable('helper_bin'))

  test('unsaved_changes', executable('unsaved_changes_test', 'tests/unsaved_changes_test.cpp', 'src/unsaved_changes.cpp', 'src/annotations.cpp',
    'src/opened_file.cpp', include_directories: include_directories('src'), link_with: _model,
    dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep'), _preview_dep, dependency('pangocairo')], cpp_args: _warnings))

  test('page_words', executable('page_words_test', 'tests/page_words_test.cpp', 'src/page_words.cpp', 'src/annotations.cpp',
    include_directories: include_directories('src'),
    dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep'), dependency('pangocairo'), dependency('glib-2.0')],
    cpp_args: _warnings))

  test('signature', executable('signature_test', 'tests/signature_test.cpp', 'src/annotations.cpp',
    include_directories: include_directories('src'),
    dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep'), dependency('pangocairo'), dependency('glib-2.0')],
    cpp_args: _warnings))

  test('page_text', executable('page_text_test', 'tests/page_text_test.cpp', 'src/page_text.cpp',
    include_directories: include_directories('src'),
    dependencies: _desk_app_sp.get_variable('desk_app_shared_dep').partial_dependency(compile_args: true, includes: true),
    cpp_args: _warnings))

  # With the Nepali calendar of andromeda-ui.
  test('page_lines', executable('page_lines_test', 'tests/page_lines_test.cpp', 'src/page_lines.cpp',
    include_directories: include_directories('src'), dependencies: _desk_app_sp.get_variable('desk_app_shared_dep'),
    cpp_args: _warnings))

  test('scan_words', executable('scan_words_test', 'tests/scan_words_test.cpp', 'src/scan_words.cpp',
    include_directories: include_directories('src'),
    dependencies: _desk_app_sp.get_variable('desk_app_shared_dep').partial_dependency(compile_args: true, includes: true),
    cpp_args: _warnings))

  test('seals', executable('seals_test', 'tests/seals_test.cpp', 'src/seal_keys.cpp', link_with: _model,
    include_directories: include_directories('src'),
    dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep'), _gnutls, dependency('glib-2.0')], cpp_args: _warnings))
endif

# What a new document starts from.
_new_dir = get_option('prefix') / get_option('datadir') / 'andromeda' / 'viewer' / 'new'
_new_names = ['document', 'letter', 'application', 'report', 'minutes', 'cv']
_new_files = []
foreach name : _new_names
  _new_files += name + '.docx'
endforeach
_new = custom_target('new-documents', input: 'data/new/make.py', output: _new_files,
  command: [find_program('python3'), '@INPUT@', '@OUTDIR@'] + _new_names, install: true, install_dir: _new_dir)

_app_dir = get_option('prefix') / get_option('libdir') / 'andromeda'
# The app is a library (desk_app_main) so andromeda-appd can load it in a forked child; the executable only calls it.
_viewer_app = shared_library('andromeda-viewer',
  'src/aloud.cpp',
  'src/annotations.cpp',
  'src/app_main.cpp',
  'src/chapters.cpp',
  'src/chapters_view.cpp',
  'src/form_maker.cpp',
  'src/hide_view.cpp',
  'src/keep_reading.cpp',
  'src/links.cpp',
  'src/new_document.cpp',
  'src/new_file.cpp',
  'src/start_page.cpp',
  'src/many_copies.cpp',
  'src/new_scans.cpp',
  'src/notes_view.cpp',
  'src/page_edit.cpp',
  'src/word_edit.cpp',
  'src/word_tools.cpp',
  'src/word_colors.cpp',
  'src/tool_finder.cpp',
  'src/page_extras.cpp',
  'src/page_lines.cpp',
  'src/page_grid.cpp',
  'src/page_pictures.cpp',
  'src/page_sheet.cpp',
  'src/page_split.cpp',
  'src/page_text.cpp',
  'src/page_words.cpp',
  'src/flow_view.cpp',
  'src/flowing_text.cpp',
  'src/opened_file.cpp',
  'src/viewer_window_follow.cpp',
  'src/pages_view.cpp',
  'src/copy_sheet.cpp',
  'src/save_copy.cpp',
  'src/scan_pages.cpp',
  'src/scan_words.cpp',
  'src/seal_keys.cpp',
  'src/seal_view.cpp',
  'src/viewer_app.cpp',
  'src/viewer_tabs.cpp',
  'src/viewer_tabs_strip.cpp',
  'src/spoken_text.cpp',
  'src/viewer_window.cpp',
  'src/viewer_window_aloud.cpp',
  'src/viewer_window_bar.cpp',
  'src/viewer_window_thumbs.cpp',
  'src/viewer_window_chosen.cpp',
  'src/viewer_window_save.cpp',
  'src/viewer_window_chapters.cpp',
  'src/viewer_window_links.cpp',
  'src/viewer_window_marks.cpp',
  'src/viewer_window_office.cpp',
  'src/viewer_window_edit.cpp',
  'src/viewer_window_flow.cpp',
  'src/viewer_window_form.cpp',
  'src/viewer_window_hide.cpp',
  'src/viewer_window_pages.cpp',
  'src/viewer_window_pictures.cpp',
  'src/viewer_window_repair.cpp',
  'src/viewer_window_unsaved.cpp',
  'src/viewer_window_word.cpp',
  'src/viewer_window_toolbar.cpp',
  'src/viewer_window_writing.cpp',
  'src/viewer_window_frame.cpp',
  'src/unsaved_changes.cpp',
  'src/comparison.cpp', 'src/viewer_window_compare.cpp', 'src/viewer_window_places.cpp', 'src/viewer_window_seal.cpp',
  'src/viewer_window_sign.cpp',
  'src/viewer_window_text.cpp',
  link_with: _model,
  dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep'), _preview_dep, _gnutls, dependency('pangocairo'), dependency('wayland-client')],
  cpp_args: _warnings + ['-DANDROMEDA_TRANSLATIONS_DIR="' + meson.current_source_dir() / 'translations' + '"',
    '-DANDROMEDA_NEW_INSTALLED="' + _new_dir + '"', '-DANDROMEDA_NEW_BUILT="' + meson.current_build_dir() + '"'],
  install: true,
  install_dir: _app_dir,
  install_rpath: _app_dir,
)
executable('andromeda-viewer', 'src/main.cpp',
  link_with: _viewer_app,
  dependencies: _desk_app_sp.get_variable('desk_app_shared_dep').partial_dependency(includes: true),
  install: true,
  install_rpath: _app_dir,
)

install_data('data/dev.andromeda.Viewer.desktop', 'data/dev.andromeda.Office.desktop', install_dir: get_option('datadir') / 'applications')
install_subdir('translations', install_dir: get_option('datadir') / 'andromeda' / 'translations' / 'viewer', strip_directory: true)
# DBusActivatable=true in the .desktop file: the bus starts the app by its id, then calls Activate or Open.
configure_file(
  input: 'data/dev.andromeda.Viewer.service.in',
  output: 'dev.andromeda.Viewer.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
)
install_data('data/icons/dev.andromeda.Viewer.svg', 'data/icons/dev.andromeda.Office.svg', install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps')
