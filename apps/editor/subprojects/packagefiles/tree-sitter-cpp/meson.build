project('tree-sitter-cpp', 'c', version: '0.23.4', license: 'MIT')
grammar = static_library('tree-sitter-cpp', 'src/parser.c', 'src/scanner.c', pic: true)
grammar_dep = declare_dependency(link_with: grammar)
highlights = files('queries/highlights.scm')
