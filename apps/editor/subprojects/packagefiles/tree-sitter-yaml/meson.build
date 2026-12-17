project('tree-sitter-yaml', 'c', version: '0.7.2', license: 'MIT')
grammar = static_library('tree-sitter-yaml', 'src/parser.c', 'src/scanner.c', pic: true)
grammar_dep = declare_dependency(link_with: grammar)
highlights = files('queries/highlights.scm')
