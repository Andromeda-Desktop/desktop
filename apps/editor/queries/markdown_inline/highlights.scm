; Started from tree-sitter-markdown-0.5.4 tree-sitter-markdown-inline/queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; General patterns first: the last pattern that matches a node paints it. Delimiters stay uncaptured so a span inside a
; heading or quote keeps that colour. Emphasis, strong and strikethrough are styles that keep the colour under them.
(code_span) @markup.raw

(emphasis) @markup.italic

(strong_emphasis) @markup.strong

(strikethrough) @markup.strikethrough

(link_title) @string

[
  (link_label)
  (link_text)
  (image_description)
] @markup.link

[
  (link_destination)
  (uri_autolink)
  (email_autolink)
] @markup.link.url

[
  (backslash_escape)
  (hard_line_break)
  (entity_reference)
  (numeric_character_reference)
] @string.escape
