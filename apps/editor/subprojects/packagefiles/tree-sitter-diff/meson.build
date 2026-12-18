project('tree-sitter-diff', 'c', version: '0.2.0', license: 'MIT')
grammar = static_library('tree-sitter-diff', 'src/parser.c', pic: true)
grammar_dep = declare_dependency(link_with: grammar)
highlights = files('queries/highlights.scm')
