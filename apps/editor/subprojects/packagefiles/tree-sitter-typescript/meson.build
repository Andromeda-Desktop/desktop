project('tree-sitter-typescript', 'c', version: '0.23.2', license: 'MIT')
typescript = static_library(
  'tree-sitter-typescript',
  'typescript/src/parser.c',
  'typescript/src/scanner.c',
  include_directories: include_directories('typescript/src'),
  pic: true,
)
tsx = static_library(
  'tree-sitter-tsx',
  'tsx/src/parser.c',
  'tsx/src/scanner.c',
  include_directories: include_directories('tsx/src'),
  pic: true,
)
grammar_dep = declare_dependency(link_with: [typescript, tsx])
highlights = files('queries/highlights.scm')
