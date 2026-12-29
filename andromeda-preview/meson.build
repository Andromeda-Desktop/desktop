project('andromeda-preview', ['c', 'cpp'],
  version: '0.1.0',
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'cpp_extensions=false',
    'warning_level=0',
    'b_ndebug=if-release',
  ],
)

# Quick Look window (docs/search.md §5). Decoding of untrusted PDF and text runs in helper/ (Rust, sandboxed).
# Same standard-library settings as andromeda-ui: they link one archive, so the flags must match.
cpp = meson.get_compiler('cpp')
if cpp.get_define('_LIBCPP_VERSION', prefix: '#include <version>') != ''
  add_project_arguments('-fexperimental-library', language: 'cpp')
  add_project_link_arguments('-lc++experimental', language: 'cpp')
endif

desk_app_dep = subproject('andromeda-app-kit').get_variable('desk_app_dep')
# The static libraries other apps link take libdesk headers only: each app brings its own libdesk (shared or static).
_desk_headers = desk_app_dep.partial_dependency(compile_args: true, includes: true, sources: true)
glycin_dep = dependency('glycin-2')
gio_dep = dependency('gio-2.0')
wayland_client_dep = dependency('wayland-client')

wayland_scanner = find_program('wayland-scanner')
_dmabuf_xml = dependency('wayland-protocols').get_variable('pkgdatadir') / 'stable/linux-dmabuf/linux-dmabuf-v1.xml'
_dmabuf_h = custom_target('linux-dmabuf-v1-client-header',
  input: _dmabuf_xml,
  output: 'linux-dmabuf-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
_dmabuf_c = custom_target('linux-dmabuf-v1-client-source',
  input: _dmabuf_xml,
  output: 'linux-dmabuf-v1-client-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

helper_path = get_option('prefix') / get_option('libexecdir') / 'andromeda' / 'andromeda-preview-helper'

_core = static_library('preview_core',
  'src/file_kind.cpp',
  'src/helper_client.cpp',
  'src/office_file.cpp',
  'src/text_card.cpp',
  'src/text_card_view.cpp',
  'protocols/ipc_channel.cpp',
  include_directories: include_directories('.'),
  dependencies: [_desk_headers, gio_dep],
  cpp_args: ['-DANDROMEDA_PREVIEW_HELPER_PATH="' + helper_path + '"'],
)

_images = static_library('preview_images', 'src/image_loader.cpp', dependencies: [_desk_headers, glycin_dep])

# The Viewer (apps/viewer) links the helper client and the glycin loader as a subproject.
preview_client_dep = declare_dependency(
  link_with: [_core, _images],
  include_directories: include_directories('src'),
  dependencies: [glycin_dep, gio_dep],
)

# Media playback for other apps (Files' Gallery plays video in place): the subsurface player and the helper client;
# audio comes from the andromeda-preview-audio module, loaded on first use, so the app does not link GStreamer.
_audio_module_path = get_option('prefix') / get_option('libdir') / 'andromeda' / 'andromeda-preview-audio.so'
preview_audio_module = shared_module('andromeda-preview-audio',
  'src/audio_out.cpp', 'src/audio_module.cpp',
  name_prefix: '',
  dependencies: [desk_app_dep, dependency('gstreamer-1.0')],
  gnu_symbol_visibility: 'hidden',
  install: true,
  install_dir: get_option('libdir') / 'andromeda',
  install_tag: 'preview',
)
_media = static_library('preview_media',
  'src/video_view.cpp', 'src/audio_player.cpp', _dmabuf_c, _dmabuf_h,
  dependencies: [_desk_headers, wayland_client_dep],
  cpp_args: ['-DANDROMEDA_PREVIEW_AUDIO_PATH="' + _audio_module_path + '"'],
)
preview_media_dep = declare_dependency(
  link_with: [_core, _media],
  sources: [_dmabuf_h],
  include_directories: include_directories('src'),
  dependencies: [gio_dep, wayland_client_dep, dependency('dl', required: false)],
)

executable('andromeda-preview',
  'src/main.cpp',
  'src/preview_service.cpp',
  'src/preview_window.cpp',
  'src/video_view.cpp',
  'src/audio_out.cpp',
  _dmabuf_c, _dmabuf_h,
  link_with: [_core, _images],
  dependencies: [desk_app_dep, glycin_dep, gio_dep, wayland_client_dep, dependency('gstreamer-1.0')],
  cpp_args: ['-DANDROMEDA_TRANSLATIONS_DIR="' + meson.current_source_dir() / 'translations' + '"'],
  install: true,
  install_tag: 'preview',
)
install_subdir('translations', install_dir: get_option('datadir') / 'andromeda' / 'translations' / 'preview',
  strip_directory: true, install_tag: 'preview')

# Stand-ins for Preeti and the other Nepali fonts from before Unicode, for every program that asks for one that is not
# installed. fonts/make.py makes them.
_old_nepali = '30-andromeda-old-nepali.conf'
install_data(
  'fonts/AndromedaPreetiKeys-Regular.ttf', 'fonts/AndromedaPreetiKeys-Bold.ttf',
  'fonts/AndromedaHimaliKeys-Regular.ttf', 'fonts/AndromedaHimaliKeys-Bold.ttf',
  'fonts/AndromedaBishallKeys-Regular.ttf', 'fonts/AndromedaBishallKeys-Bold.ttf', 'fonts/OFL.txt',
  install_dir: get_option('datadir') / 'fonts' / 'andromeda',
  install_tag: 'preview',
)
install_data('fonts' / _old_nepali, install_dir: get_option('datadir') / 'fontconfig' / 'conf.avail', install_tag: 'preview')
install_symlink(_old_nepali,
  install_dir: get_option('sysconfdir') / 'fonts' / 'conf.d',
  pointing_to: get_option('prefix') / get_option('datadir') / 'fontconfig' / 'conf.avail' / _old_nepali,
  install_tag: 'preview',
)

configure_file(
  input: 'data/org.gnome.NautilusPreviewer.service.in',
  output: 'org.gnome.NautilusPreviewer.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
  install_tag: 'preview',
)

# The Rust helper builds with cargo into this build dir (or CARGO_TARGET_DIR, which the Ubuntu check sets so every
# project shares one cached target) and installs next to the other Andromeda helpers.
cargo = find_program('cargo')
_cargo_profile = get_option('buildtype') == 'debug' ? 'debug' : 'release'
helper_bin = custom_target('andromeda-preview-helper',
  output: 'andromeda-preview-helper',
  build_always_stale: true,
  console: true,
  command: [
    'sh', '-c', '"$1" build --quiet --locked $2 --manifest-path "$(realpath "$3")" --target-dir "${CARGO_TARGET_DIR:-$4}" && cp "${CARGO_TARGET_DIR:-$4}/$5/andromeda-preview-helper" "$6"',
    '_', cargo, _cargo_profile == 'release' ? '--release' : '--profile=dev',
    meson.current_source_dir() / 'helper' / 'Cargo.toml', meson.current_build_dir() / 'cargo-target', _cargo_profile,
    '@OUTPUT@',
  ],
  install: true,
  install_dir: get_option('libexecdir') / 'andromeda',
  install_tag: 'preview',
)

thumbnailer_bin = custom_target('andromeda-thumbnailer',
  output: 'andromeda-thumbnailer',
  build_always_stale: true,
  console: true,
  command: [
    'sh', '-c', '"$1" build --quiet --locked $2 --manifest-path "$(realpath "$3")" --target-dir "${CARGO_TARGET_DIR:-$4}" && cp "${CARGO_TARGET_DIR:-$4}/$5/andromeda-thumbnailer" "$6"',
    '_', cargo, _cargo_profile == 'release' ? '--release' : '--profile=dev',
    meson.current_source_dir() / 'thumbnailer' / 'Cargo.toml', meson.current_build_dir() / 'cargo-target', _cargo_profile,
    '@OUTPUT@',
  ],
  install: true,
  install_dir: get_option('libexecdir') / 'andromeda',
  install_tag: 'preview',
)

# PDF, video and font thumbnails for Thumbnailer1 (and any freedesktop thumbnailer host) from the sandboxed helper.
foreach kind : ['pdf', 'video', 'font']
  configure_file(
    input: 'data/andromeda-' + kind + '.thumbnailer.in',
    output: 'andromeda-' + kind + '.thumbnailer',
    configuration: {'helper': helper_path},
    install_dir: get_option('datadir') / 'thumbnailers',
    install_tag: 'preview',
  )
endforeach

configure_file(
  input: 'data/org.freedesktop.thumbnails.Thumbnailer1.service.in',
  output: 'org.freedesktop.thumbnails.Thumbnailer1.service',
  configuration: {'libexecdir': get_option('prefix') / get_option('libexecdir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
  install_tag: 'preview',
)

if not get_option('tests').disabled()
  test('file_kind', executable('file_kind_test', 'tests/file_kind_test.cpp', link_with: _core,
    dependencies: [desk_app_dep, gio_dep]))
  test('office_file', executable('office_file_test', 'tests/office_file_test.cpp', link_with: _core,
    dependencies: [desk_app_dep, gio_dep]))
  test('text_card', executable('text_card_test', 'tests/text_card_test.cpp', link_with: _core,
    dependencies: [desk_app_dep, gio_dep]), env: ['ANDROMEDA_PREVIEW_HELPER=' + helper_bin.full_path()],
    depends: helper_bin)
  test('frame_pool', executable('frame_pool_test', 'tests/frame_pool_test.cpp'))
  helper_test = executable('helper_client_test', 'tests/helper_client_test.cpp', link_with: _core,
    dependencies: [desk_app_dep, gio_dep])
  helper_env = ['ANDROMEDA_PREVIEW_HELPER=' + helper_bin.full_path()]
  test('helper_client', helper_test, env: helper_env, depends: helper_bin)
  gs = find_program('gs', required: false)
  if gs.found()
    test('locked_pdf', find_program('sh'),
      args: [files('tests/locked_pdf.sh')[0], gs.full_path(), helper_test],
      env: helper_env, depends: helper_bin)
  endif
  test('selection_step', executable('selection_step_test', 'tests/selection_step_test.cpp', dependencies: [desk_app_dep]))
  private_bus = find_program('dbus-run-session', required: false)
  if private_bus.found()
    preview_bus = executable('preview_bus_test', 'tests/preview_bus_test.cpp', 'src/preview_service.cpp',
      dependencies: [desk_app_dep])
    test('preview_bus', private_bus, args: ['--', preview_bus.full_path()])
  endif
endif
