project('tree-sitter-html', 'c', version: '0.23.2', license: 'MIT')
grammar = static_library('tree-sitter-html', 'src/parser.c', 'src/scanner.c', pic: true)
grammar_dep = declare_dependency(link_with: grammar)
highlights = files('queries/highlights.scm')
