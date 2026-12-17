project('tree-sitter-toml', 'c', version: '0.7.0', license: 'MIT')
grammar = static_library('tree-sitter-toml', 'src/parser.c', 'src/scanner.c', pic: true)
grammar_dep = declare_dependency(link_with: grammar)
highlights = files('queries/highlights.scm')
