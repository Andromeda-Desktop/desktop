project('tree-sitter-json', 'c', version: '0.24.8', license: 'MIT')
grammar = static_library('tree-sitter-json', 'src/parser.c', pic: true)
grammar_dep = declare_dependency(link_with: grammar)
highlights = files('queries/highlights.scm')
