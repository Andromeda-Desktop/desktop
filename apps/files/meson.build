project('andromeda-files', ['cpp'],
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'cpp_extensions=false',
    'warning_level=0',
    'b_ndebug=if-release',
  ],
)

# Files (docs/apps.md §3, .agent/DESIGN.md "Files app P2"): a andromeda-app-kit client.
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
# The terminal pane hosts the same TerminalView as Andromeda Terminal.
_desk_term_dep = subproject('andromeda-term').get_variable('desk_term_dep')
_desk_app_dep = _desk_app_sp.get_variable('desk_app_dep')
# Gallery video in place: the preview's subsurface player and sandboxed media helper (audio loads lazily).
_preview_media_dep = subproject('andromeda-preview').get_variable('preview_media_dep')
# Copy Text decodes pictures through glycin's sandboxed loaders.
_preview_client_dep = subproject('andromeda-preview').get_variable('preview_client_dep')
_gio_unix_dep = dependency('gio-unix-2.0') # GUnixMountMonitor, GDesktopAppInfo
add_project_arguments('-DANDROMEDA_TRANSLATIONS_DIR="' + meson.current_source_dir() / 'translations' + '"', language: 'cpp')
# The terminal pane's strings: Andromeda Terminal (a dependency of the package) installs that catalog.
add_project_arguments('-DANDROMEDA_TERMINAL_TRANSLATIONS_DIR="' + meson.current_source_dir() / '..' / 'terminal' / 'translations' + '"', language: 'cpp')
# Photo edits read HEIC, AVIF, JPEG XL and TIFF through it, loaded on first use (photo_codec.cpp).
_glycin_headers = dependency('glycin-2').partial_dependency(compile_args: true, includes: true)
_warnings = ['-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow']

_files_lib = static_library('files_core',
  sources: files('src/trash.cpp', 'src/archive_listing.cpp', 'src/permission_access.cpp', 'src/server_url.cpp',
    'src/tags.cpp', 'src/exif_date.cpp', 'src/media_facts.cpp', 'src/photo_rule.cpp', 'src/state_file.cpp', 'src/admin_session.cpp', 'src/pdf_save.cpp',
    'src/files_settings.cpp', 'src/phone_imports.cpp', 'src/photo_meta.cpp', 'src/photo_save.cpp', 'src/photo_copy.cpp'),
  dependencies: _desk_app_dep.partial_dependency(compile_args: true, includes: true, sources: true),
  cpp_args: _warnings,
)

_app_dir = get_option('prefix') / get_option('libdir') / 'andromeda'
# The app is a library (desk_app_main) so andromeda-appd can load it in a forked child; the executable only calls it.
_files_app = shared_library('andromeda-files',
  sources: files(
    'src/app_main.cpp',
    'src/files_app.cpp', 'src/offline_map.cpp', 'src/gallery_video.cpp',
    'src/batch_rename_sheet.cpp',
    'src/tag_manager_sheet.cpp',
    'src/terminal_pane.cpp',
    'src/select_pattern_sheet.cpp',
    'src/settings_window.cpp',
    'src/folder_compare.cpp',
    'src/smart_folders.cpp', 'src/photo_library.cpp', 'src/photos_page.cpp',
    'src/smart_folder_sheet.cpp',
    'src/compress_sheet.cpp',
    'src/extract_sheet.cpp',
    'src/get_info_sheet.cpp',
    'src/admin_process.cpp',
    'src/admin_view.cpp',
    'src/starred.cpp',
    'src/folder_sizes.cpp',
    'src/git_status.cpp',
    'src/file_manager1.cpp',
    'src/open_folders.cpp',
    'src/phone_page.cpp',
    'src/storage_page.cpp',
    'src/vaults.cpp',
    'src/vault_sheet.cpp',
    'src/drives.cpp', 'src/android_places.cpp',
    'src/network_page.cpp',
    'src/conflict_sheet.cpp',
    'src/connect_sheet.cpp',
    'src/details_pane.cpp',
    'src/job_pill.cpp',
    'src/files_window.cpp',
    'src/files_window_photo.cpp',
    'src/pane_stack.cpp',
    'src/photo_codec.cpp',
    'src/photo_finder.cpp', 'src/photo_raw.cpp', 'src/files_window_photos.cpp',
    'src/view_store.cpp',
    'src/service_menus.cpp',
    'src/files_window_picker.cpp',
    'src/files_window_picker_folder.cpp',
    'src/files_window_text.cpp',
    'src/copy_text_job.cpp',
    'src/picker_targets.cpp',
    'src/app_chooser_portal.cpp',
    'src/email_portal.cpp',
    'src/print_jobs.cpp',
    'src/print_portal.cpp',
    'src/print_sheet.cpp',
    'src/app_chooser_sheet.cpp',
    'src/open_with_menu.cpp',
    'src/picker_portal.cpp',
    'src/portal_sheets.cpp',
    'src/system_portals.cpp',
  ),
  link_with: _files_lib,
  dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep'), _gio_unix_dep, _desk_term_dep,
    _preview_media_dep, _glycin_headers, _preview_client_dep],
  cpp_args: _warnings,
  install: true,
  install_dir: _app_dir,
  install_rpath: _app_dir,
)
files_exe = executable('andromeda-files', 'src/main.cpp',
  link_with: _files_app,
  dependencies: _desk_app_sp.get_variable('desk_app_shared_dep').partial_dependency(includes: true),
  install: true,
  install_rpath: _app_dir,
)

if not get_option('tests').disabled()
  # The sources beside the tests are parts of the app that files_core does not hold.
  _test_groups = {
    'test-photos': [
      ['exif_date', 'media_facts', 'pdf_save', 'photo_copy', 'photo_library', 'photo_meta', 'photo_rule', 'photo_save'],
      files('src/offline_map.cpp', 'src/photo_library.cpp'),
    ],
    'test-files': [
      ['admin_session', 'archive_listing', 'copy_text_job', 'files_settings', 'folder_sizes', 'git_status',
        'permission_access', 'phone_imports', 'picker_match', 'picker_targets', 'print_settings', 'safe_regex',
        'server_url', 'service_menus', 'settings', 'state_file', 'trash', 'vaults', 'view_store'],
      files('src/copy_text_job.cpp', 'src/folder_sizes.cpp', 'src/git_status.cpp', 'src/picker_portal.cpp',
        'src/picker_targets.cpp', 'src/service_menus.cpp', 'src/starred.cpp', 'src/vaults.cpp', 'src/view_store.cpp'),
    ],
  }
  _test_args = {
    'files_settings': [meson.current_source_dir() / '../../protocol/settings-scopes.toml', files('data/settings-defaults.toml')[0]],
  }
  _group_test_exes = []
  foreach _program, _group : _test_groups
    _sources = _group[1]
    foreach _name : _group[0]
      _sources += files('tests' / (_name + '_test.cpp'))
    endforeach
    _exe = executable(_program, _sources,
      configure_file(input: _desk_app_sp.get_variable('desk_test_main'), output: _program + '.cpp',
        configuration: {'TEST_NAMES': '"' + '", "'.join(_group[0]) + '"'}),
      link_with: _files_lib, dependencies: [_desk_app_dep, _gio_unix_dep], include_directories: include_directories('src'),
      override_options: _desk_app_sp.get_variable('desk_group_test_options'),
      cpp_args: _warnings + _desk_app_sp.get_variable('desk_group_test_args'))
    _group_test_exes += _exe
    foreach _name : _group[0]
      test(_name, _exe, args: [_name] + _test_args.get(_name, []), timeout: _name == 'git_status' ? 60 : 30)
    endforeach
  endforeach
  test('test_symbol_clashes', find_program('python3'),
    args: [_desk_app_sp.get_variable('desk_test_symbol_clashes'), find_program('nm').full_path()] + _group_test_exes,
    timeout: 120)
  # The lists of parts of the app that files_core does not hold, through the app library itself.
  test('stores', executable('stores_test', 'tests/stores_test.cpp', link_with: _files_app,
    dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep'), _gio_unix_dep],
    include_directories: include_directories('src'), cpp_args: _warnings), timeout: 30)

  _dbus_run_session = find_program('dbus-run-session', required: false)
  if _dbus_run_session.found()
    _picker_portal_dbus_exe = executable('picker_portal_dbus_test', 'tests/picker_portal_dbus_test.cpp',
      'src/picker_portal.cpp', dependencies: [_desk_app_dep, _gio_unix_dep], include_directories: include_directories('src'),
      cpp_args: _warnings)
    test('picker_portal_dbus', _dbus_run_session, args: ['--', _picker_portal_dbus_exe.full_path()],
      depends: _picker_portal_dbus_exe)
    _open_folders_exe = executable('open_folders_test', 'tests/open_folders_test.cpp', 'src/open_folders.cpp',
      dependencies: [_desk_app_dep, _gio_unix_dep], include_directories: include_directories('src'), cpp_args: _warnings)
    test('open_folders', _dbus_run_session, args: ['--', _open_folders_exe.full_path()], depends: _open_folders_exe)
    _print_portal_dbus_exe = executable('print_portal_dbus_test', 'tests/print_portal_dbus_test.cpp',
      'src/print_portal.cpp', 'src/print_jobs.cpp', link_with: _files_lib,
      dependencies: _desk_app_dep, include_directories: include_directories('src'), cpp_args: _warnings)
    _drives_dbus_exe = executable('drives_dbus_test', 'tests/drives_dbus_test.cpp', 'src/drives.cpp', link_with: _files_lib,
      dependencies: [_desk_app_dep, _gio_unix_dep], include_directories: include_directories('src'), cpp_args: _warnings)
    test('drives_dbus', _dbus_run_session, args: ['--', _drives_dbus_exe.full_path()], depends: _drives_dbus_exe)
    test('print_portal_dbus', _dbus_run_session, args: ['--', _print_portal_dbus_exe.full_path()],
      depends: _print_portal_dbus_exe)
  endif
  # The rest link neither the toolkit nor files_core: a use of either is an undefined symbol.
  test('permission_change_feedback', executable('permission_change_feedback_test', 'tests/permission_change_feedback_test.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings))
  test('drop_job_handoff',executable('drop_job_handoff_test', 'tests/drop_job_handoff_test.cpp',
    include_directories: include_directories('src')))
  test('folder_compare', executable('folder_compare_test', 'tests/folder_compare_test.cpp', 'src/folder_compare.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings))
  test('unattended_jobs', executable('unattended_jobs_test', 'tests/unattended_jobs_test.cpp',
    dependencies: _desk_app_dep.partial_dependency(compile_args: true, includes: true, sources: true),
    include_directories: include_directories('src'), cpp_args: _warnings))
  test('job_history', executable('job_history_test', 'tests/job_history_test.cpp',
    dependencies: _desk_app_dep.partial_dependency(compile_args: true, includes: true, sources: true),
    include_directories: include_directories('src'), cpp_args: _warnings))
endif

install_data('data/dev.andromeda.Files.desktop', 'data/dev.andromeda.Photos.desktop',
  install_dir: get_option('datadir') / 'applications')
# DBusActivatable=true in the .desktop file: the bus starts the app by its id, then calls Activate or Open.
configure_file(
  input: 'data/dev.andromeda.Files.service.in',
  output: 'dev.andromeda.Files.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
)
install_data('data/andromeda-files.portal', install_dir: get_option('datadir') / 'xdg-desktop-portal' / 'portals')
configure_file(
  input: 'data/org.freedesktop.impl.portal.desktop.andromeda.Files.service.in',
  output: 'org.freedesktop.impl.portal.desktop.andromeda.Files.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
)
configure_file(
  input: 'data/org.freedesktop.FileManager1.service.in',
  # Own file name, as Dolphin does: nautilus owns org.freedesktop.FileManager1.service.
  output: 'dev.andromeda.Files.FileManager1.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
)
configure_file(
  input: 'data/andromeda-files-reconnect.service.in',
  output: 'andromeda-files-reconnect.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('prefix') / 'lib' / 'systemd' / 'user',
)
install_data('data/icons/dev.andromeda.Files.svg', 'data/icons/dev.andromeda.Photos.svg', install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps')
install_subdir('translations', install_dir: get_option('datadir') / 'andromeda' / 'translations' / 'files', strip_directory: true)
install_data('data/settings-defaults.toml', rename: 'files.toml',
  install_dir: get_option('datadir') / 'andromeda' / 'settings-defaults')
