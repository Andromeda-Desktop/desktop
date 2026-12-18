; Started from tree-sitter-rust-0.24.2 queries/injections.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
((macro_invocation
  (token_tree) @injection.content)
 (#set! injection.language "rust")
 (#set! injection.include-children))

((macro_rule
  (token_tree) @injection.content)
 (#set! injection.language "rust")
 (#set! injection.include-children))
