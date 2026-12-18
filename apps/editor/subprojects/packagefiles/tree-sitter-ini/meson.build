project('tree-sitter-ini', 'c', version: '1.4.0', license: 'Apache-2.0')
grammar = static_library('tree-sitter-ini', 'src/parser.c', pic: true)
grammar_dep = declare_dependency(link_with: grammar)
highlights = files('queries/highlights.scm')
