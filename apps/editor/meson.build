project('andromeda-editor', ['c', 'cpp'], meson_version: '>=1.1',
  default_options: ['cpp_std=c++23', 'cpp_extensions=false', 'warning_level=0', 'b_ndebug=if-release'])
cpp = meson.get_compiler('cpp')
if cpp.get_define('_LIBCPP_VERSION', prefix: '#include <version>') != ''
  add_project_arguments('-fexperimental-library', language: 'cpp')
  add_project_link_arguments('-lc++experimental', language: 'cpp')
endif
warnings = ['-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow']
desk = subproject('andromeda-app-kit', default_options: ['shared_app_lib=true']).get_variable('desk_app_shared_dep')
toml = dependency('tomlplusplus').partial_dependency(includes: true) # header-only: no library to link
model = static_library('editor_model', 'src/storage.cpp', 'src/session.cpp', 'src/lines.cpp', 'src/search.cpp',
  'src/languages.cpp', 'src/settings.cpp', 'src/editorconfig.cpp', 'src/indentation.cpp',
  'src/typing.cpp', 'src/autosave.cpp', 'src/save_transform.cpp', 'src/shortcuts.cpp',
  dependencies: [desk, toml], cpp_args: warnings)
if not get_option('tests').disabled()
  test('editor_autosave', executable('autosave_test', 'tests/autosave_test.cpp', link_with: model,
    include_directories: include_directories('src'), dependencies: [desk, toml], cpp_args: warnings))
  test('editor_save_transform', executable('save_transform_test', 'tests/save_transform_test.cpp', link_with: model,
    include_directories: include_directories('src'), dependencies: [desk, toml], cpp_args: warnings))
  test('editor_settings', executable('settings_test', 'tests/settings_test.cpp', link_with: model,
    include_directories: include_directories('src'), dependencies: [desk, toml], cpp_args: warnings),
    args: [meson.current_source_dir() / '../../protocol/settings-scopes.toml', files('data/settings-defaults.toml')[0]])
  test('editor_indentation', executable('indentation_test', 'tests/indentation_test.cpp', link_with: model,
    include_directories: include_directories('src'), dependencies: [desk, toml], cpp_args: warnings))
  test('editor_typing', executable('typing_test', 'tests/typing_test.cpp', link_with: model,
    include_directories: include_directories('src'), dependencies: desk, cpp_args: warnings))
  test('editor_lines', executable('lines_test', 'tests/lines_test.cpp', link_with: model,
    include_directories: include_directories('src'), dependencies: desk, cpp_args: warnings))
  test('editor_storage', executable('storage_test', 'tests/storage_test.cpp', link_with: model,
    include_directories: include_directories('src'), dependencies: desk, cpp_args: warnings))
  test('editor_languages', executable('languages_test', 'tests/languages_test.cpp', link_with: model,
    include_directories: include_directories('src'), cpp_args: warnings))
endif

app_dir = get_option('prefix') / get_option('libdir') / 'andromeda'
tree_sitter = dependency('tree-sitter', version: '>=0.25')
grammar_deps = []
grammar = {}
foreach lang : ['c', 'cpp', 'python', 'rust', 'json', 'toml', 'yaml', 'bash', 'javascript', 'typescript', 'html',
                'css', 'markdown', 'go', 'lua', 'make', 'diff', 'ini']
  grammar += {lang: subproject('tree-sitter-' + lang)}
  grammar_deps += grammar[lang].get_variable('grammar_dep')
endforeach
fs = import('fs')
# The editor's own queries (queries/<id>/), base language first; the last matching pattern on a node wins.
query_args = []
query_files = []
foreach entry : [
    ['C', ['c']], ['C++', ['c', 'cpp']], ['Python', ['python']], ['Rust', ['rust']], ['JSON', ['json']],
    ['TOML', ['toml']], ['YAML', ['yaml']], ['Shell', ['bash']], ['JavaScript', ['ecma', 'jsx', 'javascript']],
    ['TypeScript', ['ecma', 'typescript']], ['TSX', ['ecma', 'jsx', 'typescript']], ['HTML', ['html']],
    ['CSS', ['css']], ['Markdown', ['markdown']], ['Markdown inline', ['markdown_inline']], ['Go', ['go']],
    ['Lua', ['lua']], ['Makefile', ['make']], ['Diff', ['diff']], ['INI', ['ini']]]
  query_args += ['--lang', entry[0]]
  foreach kind : ['highlights', 'injections', 'outline']
    query_args += '--' + kind
    foreach id : entry[1]
      if fs.exists('queries' / id / kind + '.scm')
        query_args += files('queries' / id / kind + '.scm')
        query_files += files('queries' / id / kind + '.scm')
      endif
    endforeach
  endforeach
endforeach
highlight_queries = custom_target('highlight_queries', output: 'highlight_queries.h', depend_files: query_files,
  command: [find_program('python3'), files('tools/gen-queries.py'), '@OUTPUT@', query_args])
syntax_deps = [desk, tree_sitter, grammar_deps]
syntax = static_library('syntax', 'src/syntax.cpp', highlight_queries, link_with: model, dependencies: syntax_deps,
  cpp_args: warnings)
if not get_option('tests').disabled()
  test('editor_syntax', executable('syntax_test', 'tests/syntax_test.cpp', link_with: syntax,
    include_directories: include_directories('src'), dependencies: syntax_deps, cpp_args: warnings))
  test('editor_highlight', executable('highlight_test', 'tests/highlight_test.cpp', link_with: syntax,
    include_directories: include_directories('src'), dependencies: syntax_deps, cpp_args: warnings),
    args: meson.current_source_dir() / 'tests' / 'highlight')
  test('editor_outline', executable('outline_test', 'tests/outline_test.cpp', link_with: syntax,
    include_directories: include_directories('src'), dependencies: syntax_deps, cpp_args: warnings),
    args: meson.current_source_dir() / 'tests' / 'outline')
endif
translations = ['-DANDROMEDA_TRANSLATIONS_DIR="' + meson.current_source_dir() / 'translations' + '"']
module = shared_library('andromeda-editor',
  'src/app_main.cpp', 'src/editor.cpp', 'src/editor_view.cpp', 'src/prefs_window.cpp', 'src/text_style.cpp',
  link_with: [model,syntax], dependencies: syntax_deps, cpp_args: warnings + translations,
  install: true, install_dir: app_dir, install_rpath: app_dir)
executable('andromeda-editor', 'src/main.cpp', link_with: module,
  dependencies: desk.partial_dependency(includes: true),
  install: true, install_rpath: app_dir)
install_data('data/dev.andromeda.TextEditor.desktop', install_dir: get_option('datadir') / 'applications')
install_data('data/icons/dev.andromeda.TextEditor.svg', install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps')
install_subdir('translations', install_dir: get_option('datadir') / 'andromeda' / 'translations' / 'editor', strip_directory: true)
install_data('data/settings-defaults.toml', rename: 'editor.toml',
  install_dir: get_option('datadir') / 'andromeda' / 'settings-defaults')
configure_file(input: 'data/dev.andromeda.TextEditor.service.in', output: 'dev.andromeda.TextEditor.service',
  configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install_dir: get_option('datadir') / 'dbus-1' / 'services')

if not get_option('tests').disabled()
  client = executable('recovery_client', 'tests/recovery_client.cpp', link_with: syntax,
     include_directories: include_directories('src'), dependencies: syntax_deps, cpp_args: warnings + translations)
  test('editor_recovery', find_program('python3'), args: [files('tests/recovery_test.py'), client], timeout: 120)
endif
