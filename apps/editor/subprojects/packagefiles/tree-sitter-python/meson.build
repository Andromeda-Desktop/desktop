project('tree-sitter-python', 'c', version: '0.25.0', license: 'MIT')
grammar = static_library('tree-sitter-python', 'src/parser.c', 'src/scanner.c', pic: true)
grammar_dep = declare_dependency(link_with: grammar)
highlights = files('queries/highlights.scm')
