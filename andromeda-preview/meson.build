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

if host_machine.system() == 'darwin'
  add_languages('objc', 'objcpp', native: false)
  _foundation = dependency('appleframeworks', modules: ['Foundation'])
  _documents = static_library('preview_documents', 'src/macos/document_client.mm',
    include_directories: include_directories('src'),
    objcpp_args: ['-std=c++23', '-fobjc-arc', '-Wall', '-Wextra'],
    dependencies: [_foundation],
  )
  preview_client_dep = declare_dependency(
    link_with: _documents,
    include_directories: include_directories('src'),
    dependencies: [_foundation],
  )
  document_service = executable('andromeda-document-service', 'src/macos/document_service.m',
    objc_args: ['-fobjc-arc', '-Wall', '-Wextra'],
    dependencies: [_foundation, dependency('appleframeworks', modules: ['CoreGraphics', 'PDFKit', 'ImageIO'])],
  )
  subdir_done()
endif

# Quick Look window (docs/search.md §5). Decoding of untrusted PDF and text runs in helper/ (Rust, sandboxed).
# Same standard-library settings as libdesk-ui: they link one archive, so the flags must match.
cpp = meson.get_compiler('cpp')
if cpp.get_define('_LIBCPP_VERSION', prefix: '#include <version>') != ''
  add_project_arguments('-fexperimental-library', language: 'cpp')
  add_project_link_arguments('-lc++experimental', language: 'cpp')
endif

desk_app_dep = subproject('libdesk-app').get_variable('desk_app_dep')
# The static libraries other apps link take libdesk headers only: each app brings its own libdesk (shared or static).
_desk_headers = desk_app_dep.partial_dependency(compile_args: true, includes: true, sources: true)
glycin_dep = dependency('glycin-2')
gio_dep = dependency('gio-2.0')
document_only = get_option('document_only')
helper_name = document_only ? 'andromeda-document-helper' : 'andromeda-preview-helper'
helper_path = get_option('prefix') / get_option('libexecdir') / 'andromeda' / helper_name
client_args = document_only ? ['-DANDROMEDA_DOCUMENT_ONLY'] : []

_core = static_library('preview_core',
  'src/file_kind.cpp',
  'src/helper_client.cpp',
  'protocols/ipc_channel.cpp',
  include_directories: include_directories('.'),
  dependencies: [_desk_headers, gio_dep],
  cpp_args: client_args + ['-DANDROMEDA_PREVIEW_HELPER_PATH="' + helper_path + '"'],
)

_images = static_library('preview_images', 'src/image_loader.cpp', dependencies: [_desk_headers, glycin_dep])

# The Viewer (apps/viewer) links the helper client and the glycin loader as a subproject.
preview_client_dep = declare_dependency(
  link_with: [_core, _images],
  include_directories: include_directories('src'),
  dependencies: [glycin_dep, gio_dep],
)

# The Rust helper builds with cargo into this build dir (or CARGO_TARGET_DIR, which the Ubuntu check sets so every
# project shares one cached target) and installs next to the other Andromeda helpers.
cargo = find_program('cargo')
_cargo_profile = get_option('buildtype') == 'debug' ? 'debug' : 'release'
_helper_features = document_only ? '--no-default-features' : '--features=media'
helper_bin = custom_target(helper_name,
  output: helper_name,
  build_always_stale: true,
  console: true,
  command: [
    'sh', '-c', '"$1" build --quiet --locked $2 "$7" --manifest-path "$(realpath "$3")" --target-dir "${CARGO_TARGET_DIR:-$4}$8" && cp "${CARGO_TARGET_DIR:-$4}$8/$5/andromeda-preview-helper" "$6"',
    '_', cargo, _cargo_profile == 'release' ? '--release' : '--profile=dev',
    meson.current_source_dir() / 'helper' / 'Cargo.toml', meson.current_build_dir() / 'cargo-target', _cargo_profile,
    '@OUTPUT@', _helper_features, document_only ? '/document-only' : '',
  ],
  install: true,
  install_dir: get_option('libexecdir') / 'andromeda',
)

test('file_kind', executable('file_kind_test', 'tests/file_kind_test.cpp', link_with: _core,
  dependencies: [desk_app_dep, gio_dep]))
test('helper_client', executable('helper_client_test', 'tests/helper_client_test.cpp', link_with: _core, cpp_args: client_args,
  dependencies: [desk_app_dep, gio_dep]), env: ['ANDROMEDA_PREVIEW_HELPER=' + helper_bin.full_path()],
  depends: helper_bin)

if document_only
  subdir_done()
endif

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

test('frame_pool', executable('frame_pool_test', 'tests/frame_pool_test.cpp'))

# Media playback for other apps (Files' Gallery plays video in place): the subsurface player and the helper client;
# audio comes from the andromeda-preview-audio module, loaded on first use, so the app does not link GStreamer.
_audio_module_path = get_option('prefix') / get_option('libdir') / 'andromeda' / 'andromeda-preview-audio.so'
shared_module('andromeda-preview-audio',
  'src/audio_out.cpp', 'src/audio_module.cpp',
  name_prefix: '',
  dependencies: [desk_app_dep, dependency('gstreamer-1.0')],
  gnu_symbol_visibility: 'hidden',
  install: true,
  install_dir: get_option('libdir') / 'andromeda',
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
)
install_data('translations/en.json', install_dir: get_option('datadir') / 'andromeda' / 'translations' / 'preview')

configure_file(
  input: 'data/org.gnome.NautilusPreviewer.service.in',
  output: 'org.gnome.NautilusPreviewer.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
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
)

# PDF, video and font thumbnails for Thumbnailer1 (and any freedesktop thumbnailer host) from the sandboxed helper.
foreach kind : ['pdf', 'video', 'font']
  configure_file(
    input: 'data/andromeda-' + kind + '.thumbnailer.in',
    output: 'andromeda-' + kind + '.thumbnailer',
    configuration: {'helper': helper_path},
    install_dir: get_option('datadir') / 'thumbnailers',
  )
endforeach

configure_file(
  input: 'data/org.freedesktop.thumbnails.Thumbnailer1.service.in',
  output: 'org.freedesktop.thumbnails.Thumbnailer1.service',
  configuration: {'libexecdir': get_option('prefix') / get_option('libexecdir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
)
