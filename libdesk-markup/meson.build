project('desk-markup', ['c', 'cpp'],
  version: '0.1.0',
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'cpp_extensions=false',
    'warning_level=0',
    'b_ndebug=if-release',
  ],
)

# Marks on a picture (arrows, shapes, text, numbers, blur, crop) and what goes around it: the document that is edited,
# and drawing it with cairo at the picture's full resolution. No window and no andromeda-ui, so the shell and any app can
# link it.
cpp = meson.get_compiler('cpp')
if cpp.get_define('_LIBCPP_VERSION', prefix: '#include <version>') != ''
  add_project_arguments('-fexperimental-library', language: 'cpp')
  add_project_link_arguments('-lc++experimental', language: 'cpp')
endif

_deps = [dependency('cairo'), dependency('pango', version: '>=1.50'), dependency('pangocairo')]
desk_markup_lib = static_library('desk_markup',
  'src/markup/annotation_document.cpp',
  'src/markup/annotation_frame.cpp',
  'src/markup/annotation_raster.cpp',
  'src/markup/annotation_redact.cpp',
  include_directories: include_directories('src'),
  dependencies: _deps,
  cpp_args: ['-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow'],
  pic: true,
)
desk_markup_dep = declare_dependency(
  link_with: desk_markup_lib,
  include_directories: include_directories('src'),
  dependencies: _deps,
)

if not get_option('tests').disabled() and get_option('buildtype') != 'release'
  foreach name : ['annotation_document', 'annotation_frame', 'annotation_raster', 'annotation_redact']
    test(name, executable(name + '_test', 'tests' / name + '_test.cpp',
      dependencies: desk_markup_dep, build_by_default: false, override_options: ['b_ndebug=false']))
  endforeach
endif
