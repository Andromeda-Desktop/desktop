project('tree-sitter-rust', 'c', version: '0.24.2', license: 'MIT')
grammar = static_library('tree-sitter-rust', 'src/parser.c', 'src/scanner.c', pic: true)
grammar_dep = declare_dependency(link_with: grammar)
highlights = files('queries/highlights.scm')
