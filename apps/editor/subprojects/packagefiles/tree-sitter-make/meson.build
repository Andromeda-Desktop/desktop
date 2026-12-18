project('tree-sitter-make', 'c', version: '1.1.1', license: 'MIT')
grammar = static_library('tree-sitter-make', 'src/parser.c', pic: true)
grammar_dep = declare_dependency(link_with: grammar)
highlights = files('queries/highlights.scm')
