project('andromeda-editor', ['c', 'cpp'], meson_version: '>=1.1',
  default_options: ['cpp_std=c++23', 'cpp_extensions=false', 'warning_level=0', 'b_ndebug=if-release'])
cpp = meson.get_compiler('cpp')
if cpp.get_define('_LIBCPP_VERSION', prefix: '#include <version>') != ''
  add_project_arguments('-fexperimental-library', language: 'cpp')
  add_project_link_arguments('-lc++experimental', language: 'cpp')
endif
warnings = ['-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow']
desk = subproject('libdesk-app', default_options: ['shared_app_lib=true']).get_variable('desk_app_shared_dep')
model = static_library('editor_model', 'src/storage.cpp', 'src/session.cpp', 'src/lines.cpp', 'src/search.cpp',
  'src/languages.cpp', dependencies: desk, cpp_args: warnings)
test('editor_storage', executable('storage_test', 'tests/storage_test.cpp', link_with: model,
  include_directories: include_directories('src'), dependencies: desk, cpp_args: warnings))
test('editor_languages', executable('languages_test', 'tests/languages_test.cpp', link_with: model,
  include_directories: include_directories('src'), cpp_args: warnings))

app_dir = get_option('prefix') / get_option('libdir') / 'andromeda'
tree_sitter = dependency('tree-sitter', version: '>=0.25')
grammar_deps = []
foreach lang : ['c', 'cpp', 'python', 'rust']
  grammar_deps += subproject('tree-sitter-' + lang).get_variable('grammar_dep')
endforeach
syntax_deps = [desk, tree_sitter, grammar_deps]
syntax = static_library('syntax', 'src/syntax.cpp', dependencies: syntax_deps, cpp_args: warnings)
test('editor_syntax', executable('syntax_test', 'tests/syntax_test.cpp', link_with: syntax,
  include_directories: include_directories('src'), dependencies: syntax_deps, cpp_args: warnings))
module = shared_library('andromeda-editor',
  'src/app_main.cpp', 'src/editor.cpp', 'src/editor_view.cpp',
  link_with: [model,syntax], dependencies: syntax_deps, cpp_args: warnings,
  install: true, install_dir: app_dir, install_rpath: app_dir)
executable('andromeda-editor', 'src/main.cpp', link_with: module,
  dependencies: desk.partial_dependency(includes: true),
  install: true, install_rpath: app_dir)
install_data('data/dev.andromeda.TextEditor.desktop', install_dir: get_option('datadir') / 'applications')
configure_file(input: 'data/dev.andromeda.TextEditor.service.in', output: 'dev.andromeda.TextEditor.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services')

client = executable('recovery_client', 'tests/recovery_client.cpp', link_with: model,
   include_directories: include_directories('src'), dependencies: desk, cpp_args: warnings)
test('editor_recovery', find_program('python3'), args: [files('tests/recovery_test.py'), client])
