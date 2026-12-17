project('tree-sitter-go', 'c', version: '0.25.0', license: 'MIT')
grammar = static_library('tree-sitter-go', 'src/parser.c', pic: true)
grammar_dep = declare_dependency(link_with: grammar)
highlights = files('queries/highlights.scm')
