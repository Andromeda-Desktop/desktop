project('andromeda-player', ['c', 'cpp'],
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'cpp_extensions=false',
    'warning_level=0',
    'b_ndebug=if-release',
  ],
)

# Player (docs/apps.md §5, .agent/TASK-player.md): a andromeda-app-kit client; libmpv is loaded with dlopen.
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

is_macos = host_machine.system() == 'darwin'
_platform = is_macos ? 'macos' : 'wayland'
_desk_app_sp = subproject('andromeda-app-kit', default_options: ['platform=' + _platform, 'shared_app_lib=true'])
_warnings = ['-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow']

# Headers only: libmpv is opened at run time.
_mpv_headers = dependency('mpv').partial_dependency(compile_args: true, includes: true)
_common_sources = files('src/app_main.cpp', 'src/cover_art.cpp', 'src/crop_frame.cpp', 'src/cut_list.cpp', 'src/cut_panel.cpp', 'src/cut_pictures.cpp', 'src/folder_queue.cpp', 'src/folder_watch.cpp', 'src/found_media.cpp', 'src/home_page.cpp', 'src/library_pane.cpp', 'src/library_search.cpp', 'src/library_sidebar.cpp', 'src/lyrics.cpp', 'src/lyrics_source.cpp', 'src/lyrics_view.cpp', 'src/media_tiles.cpp', 'src/mini_player.cpp', 'src/music_library.cpp', 'src/mpv_lib.cpp', 'src/mpv_player.cpp', 'src/player_app.cpp', 'src/player_session.cpp', 'src/player_settings.cpp', 'src/now_playing_page.cpp', 'src/play_queue.cpp', 'src/player_cut.cpp', 'src/player_home.cpp', 'src/player_lyrics.cpp', 'src/player_mini.cpp', 'src/player_music.cpp', 'src/playing_bar.cpp', 'src/playlist_file.cpp', 'src/queue_pane.cpp', 'src/software_vulkan.cpp', 'src/subtitle_timing.cpp', 'src/track_names.cpp', 'src/track_panel.cpp', 'src/up_next_panel.cpp', 'src/video_library.cpp', 'src/watch_history.cpp')
# Language names come from the system's locale data: ICU here, CoreFoundation on macOS.
_curl = dependency('libcurl') # the words of songs, from lrclib.net when the person says so
_language_names = is_macos ? dependency('appleframeworks', modules: ['CoreFoundation']) : dependency('icu-uc')
_ffmpeg = [dependency('libavformat'), dependency('libavutil')]
if is_macos
  _common_sources += files('src/video_cut_none.cpp')
else
  cpp.check_header('vulkan/vulkan_core.h', required: true) # libvulkan is opened at run time
  # Cutting videos. The encoders are found at run time.
  _common_sources += files('src/nal_units.cpp', 'src/video_cut.cpp')
  _ffmpeg += [dependency('libavcodec'), dependency('libavfilter'), dependency('libswresample')]
endif
_app_args = _warnings + ['-DANDROMEDA_TRANSLATIONS_DIR="' + meson.current_source_dir() / 'translations' + '"']

if not get_option('tests').disabled()
  test('video_frame_schedule', executable('video_frame_schedule_test', 'tests/video_frame_schedule_test.cpp',
    dependencies: _desk_app_sp.get_variable('desk_app_dep').partial_dependency(includes: true), cpp_args: _warnings))

  test('track_names', executable('track_names_test', 'tests/track_names_test.cpp', 'src/track_names.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings,
    dependencies: [_desk_app_sp.get_variable('desk_app_dep').partial_dependency(includes: true), _language_names]))

  test('by_ear', executable('by_ear_test', 'tests/by_ear_test.cpp', include_directories: include_directories('src'), cpp_args: _warnings))

  test('library_search', executable('library_search_test', 'tests/library_search_test.cpp', 'src/library_search.cpp',
    include_directories: include_directories('src'), dependencies: dependency('glib-2.0'), cpp_args: _warnings))

  test('playlist_file', executable('playlist_file_test', 'tests/playlist_file_test.cpp', 'src/playlist_file.cpp',
    include_directories: include_directories('src'), dependencies: dependency('glib-2.0'), cpp_args: _warnings))

  test('play_queue', executable('play_queue_test', 'tests/play_queue_test.cpp', 'src/play_queue.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings, dependencies: dependency('nlohmann_json')))

  test('lyrics', executable('lyrics_test', 'tests/lyrics_test.cpp', 'src/lyrics.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('cut_list', executable('cut_list_test', 'tests/cut_list_test.cpp', 'src/cut_list.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('folder_queue', executable('folder_queue_test', 'tests/folder_queue_test.cpp', 'src/folder_queue.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings, dependencies: dependency('glib-2.0')))

  test('watch_history', executable('watch_history_test', 'tests/watch_history_test.cpp', 'src/watch_history.cpp', 'src/folder_queue.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings, dependencies: [dependency('glib-2.0'), dependency('nlohmann_json')]))

  test('resume_place', executable('resume_place_test', 'tests/resume_place_test.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('player_settings', executable('player_settings_test', 'tests/player_settings_test.cpp', 'src/player_settings.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings,
    dependencies: _desk_app_sp.get_variable('desk_app_dep')),
    args: [meson.current_source_dir() / '../../protocol/settings-scopes.toml', files('data/settings-defaults.toml')[0]])
endif
install_data('data/settings-defaults.toml', rename: 'player.toml',
  install_dir: get_option('datadir') / 'andromeda' / 'settings-defaults')

if not get_option('tests').disabled()
  test('guarded_map_order', executable('guarded_map_order_test', 'tests/guarded_map_order_test.cpp',
    include_directories: include_directories('src')))

  test('transport_progress', executable('transport_progress_test', 'tests/transport_progress_test.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings))

  test('video_scaling', executable('video_scaling_test', 'tests/video_scaling_test.cpp',
    include_directories: include_directories('src'), cpp_args: _warnings))
endif

if is_macos
  add_languages('objcpp', native: false)
  executable('andromeda-player',
    _common_sources + files('src/main.cpp', 'src/media_session_macos.mm', 'src/video_surface_macos.cpp'),
    dependencies: [_desk_app_sp.get_variable('desk_app_dep'), _mpv_headers, _ffmpeg,
      dependency('egl'), dependency('appleframeworks', modules: ['Foundation', 'MediaPlayer']), _curl, _language_names],
    cpp_args: _app_args,
    objcpp_args: ['-std=c++23', '-fobjc-arc'] + _warnings,
    link_args: ['-Wl,-rpath,@executable_path/../Frameworks'],
    install: true,
  )
  install_subdir('translations', install_dir: get_option('datadir') / 'andromeda' / 'translations' / 'player', strip_directory: true)
else
  _scanner = find_program('wayland-scanner')
  _inhibit_xml = dependency('wayland-protocols').get_variable('pkgdatadir') / 'unstable/idle-inhibit/idle-inhibit-unstable-v1.xml'
  _inhibit = [
    custom_target('idle-inhibit-client-header', input: _inhibit_xml,
      output: 'idle-inhibit-unstable-v1-client-protocol.h', command: [_scanner, 'client-header', '@INPUT@', '@OUTPUT@']),
    custom_target('idle-inhibit-client-source', input: _inhibit_xml,
      output: 'idle-inhibit-unstable-v1-client-protocol.c', command: [_scanner, 'private-code', '@INPUT@', '@OUTPUT@']),
  ]
  _content_xml = dependency('wayland-protocols').get_variable('pkgdatadir') / 'staging/content-type/content-type-v1.xml'
  _content_type = [
    custom_target('content-type-client-header', input: _content_xml,
      output: 'content-type-v1-client-protocol.h', command: [_scanner, 'client-header', '@INPUT@', '@OUTPUT@']),
    custom_target('content-type-client-source', input: _content_xml,
      output: 'content-type-v1-client-protocol.c', command: [_scanner, 'private-code', '@INPUT@', '@OUTPUT@']),
  ]
  _app_dir = get_option('prefix') / get_option('libdir') / 'andromeda'
  # The app is a library (desk_app_main) so andromeda-appd can load it in a forked child; the executable only calls it.
  _player_app = shared_library('andromeda-player',
    _inhibit,
    _content_type,
    sources: _common_sources + files('src/mpris_server.cpp', 'src/video_surface.cpp'),
    dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep'), _mpv_headers, _ffmpeg, dependency('wayland-egl'), dependency('egl'), dependency('dl'), _curl, _language_names],
    cpp_args: _app_args,
    install: true,
    install_dir: _app_dir,
    install_rpath: _app_dir,
  )
  executable('andromeda-player', 'src/main.cpp',
    link_with: _player_app,
    dependencies: _desk_app_sp.get_variable('desk_app_shared_dep').partial_dependency(includes: true),
    install: true,
    install_rpath: _app_dir,
  )

  install_data('data/dev.andromeda.Player.desktop', install_dir: get_option('datadir') / 'applications')
  install_subdir('translations', install_dir: get_option('datadir') / 'andromeda' / 'translations' / 'player', strip_directory: true)
  # DBusActivatable=true in the .desktop file: the bus starts the app by its id, then calls Activate or Open.
  configure_file(
    input: 'data/dev.andromeda.Player.service.in',
    output: 'dev.andromeda.Player.service',
    configuration: {'bindir': get_option('prefix') / get_option('bindir')},
    install_dir: get_option('datadir') / 'dbus-1' / 'services',
  )
  install_data('data/icons/dev.andromeda.Player.svg', install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps')

  if not get_option('tests').disabled()
    test('music_library', executable('music_library_test', 'tests/music_library_test.cpp',
      include_directories: include_directories('src'), link_with: _player_app,
      dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep')], cpp_args: _warnings))
    test('found_media', executable('found_media_test', 'tests/found_media_test.cpp',
      include_directories: include_directories('src'), link_with: _player_app,
      dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep')], cpp_args: _warnings))
    test('video_library', executable('video_library_test', 'tests/video_library_test.cpp',
      include_directories: include_directories('src'), link_with: _player_app,
      dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep')], cpp_args: _warnings))
    if find_program('ffmpeg', required: false).found()
      _track_test = executable('track_selection_test', 'tests/track_selection_test.cpp',
        include_directories: include_directories('src'), link_with: _player_app,
        dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep')], cpp_args: _warnings)
      _lyrics_test = executable('lyrics_source_test', 'tests/lyrics_source_test.cpp',
        include_directories: include_directories('src'), link_with: _player_app,
        dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep')], cpp_args: _warnings)
      _cut_test = executable('video_cut_test', 'tests/video_cut_test.cpp',
        include_directories: include_directories('src'), link_with: _player_app,
        dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep')], cpp_args: _warnings)
      test('video_cut', find_program('tests/video_cut.sh'), args: [_cut_test], timeout: 120)
      test('lyrics_source', find_program('tests/lyrics_source.sh'), args: [_lyrics_test])
      test('track_selection', find_program('tests/track_selection.sh'), args: [_track_test])
      executable('player_window_fixture', 'tests/player_window_fixture.cpp',
        include_directories: include_directories('src'), link_with: _player_app, build_by_default: false,
        dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep'), _mpv_headers], cpp_args: _warnings)
      _session_test = executable('player_session_test', 'tests/player_session_test.cpp',
        include_directories: include_directories('src'), link_with: _player_app,
        dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep')], cpp_args: _warnings)
      test('player_session', find_program('tests/track_selection.sh'), args: [_session_test])
      _queue_test = executable('queue_test', 'tests/queue_test.cpp',
        include_directories: include_directories('src'), link_with: _player_app,
        dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep')], cpp_args: _warnings)
      test('queue', find_program('tests/track_selection.sh'), args: [_queue_test], timeout: 60)
      _seekable_test = executable('seekable_test', 'tests/seekable_test.cpp',
        include_directories: include_directories('src'), link_with: _player_app,
        dependencies: [_desk_app_sp.get_variable('desk_app_shared_dep')], cpp_args: _warnings)
      test('seekable', find_program('tests/seekable.sh'), args: [_seekable_test])
    endif
  endif
endif
