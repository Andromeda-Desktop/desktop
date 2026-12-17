; Started from tree-sitter-markdown-0.5.4 tree-sitter-markdown-inline/queries/injections.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
((html_tag) @injection.content
  (#set! injection.language "html"))

((latex_block) @injection.content
  (#set! injection.language "latex"))
