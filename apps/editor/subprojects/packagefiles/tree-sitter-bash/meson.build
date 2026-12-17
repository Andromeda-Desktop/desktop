project('tree-sitter-bash', 'c', version: '0.25.1', license: 'MIT')
grammar = static_library('tree-sitter-bash', 'src/parser.c', 'src/scanner.c', pic: true)
grammar_dep = declare_dependency(link_with: grammar)
highlights = files('queries/highlights.scm')
