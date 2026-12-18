project('tree-sitter-markdown', 'c', version: '0.5.4', license: 'MIT')
block = static_library(
  'tree-sitter-markdown',
  'tree-sitter-markdown/src/parser.c',
  'tree-sitter-markdown/src/scanner.c',
  include_directories: include_directories('tree-sitter-markdown/src'),
  pic: true,
)
inline = static_library(
  'tree-sitter-markdown-inline',
  'tree-sitter-markdown-inline/src/parser.c',
  'tree-sitter-markdown-inline/src/scanner.c',
  include_directories: include_directories('tree-sitter-markdown-inline/src'),
  pic: true,
)
grammar_dep = declare_dependency(link_with: [block, inline])
highlights = files('tree-sitter-markdown/queries/highlights.scm')
highlights_inline = files('tree-sitter-markdown-inline/queries/highlights.scm')
