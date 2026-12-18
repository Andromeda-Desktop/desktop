; Started from tree-sitter-markdown-0.5.4 tree-sitter-markdown/queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; General patterns first: the last pattern that matches a node paints it. Inline content (emphasis, code spans, links)
; comes from the markdown_inline layer injected over each `inline` node.
(atx_heading
  (inline) @markup.heading)

(setext_heading
  (paragraph) @markup.heading)

[
  (atx_h1_marker)
  (atx_h2_marker)
  (atx_h3_marker)
  (atx_h4_marker)
  (atx_h5_marker)
  (atx_h6_marker)
  (setext_h1_underline)
  (setext_h2_underline)
] @markup.heading

(indented_code_block) @markup.raw

(fenced_code_block_delimiter) @markup.raw

(info_string) @label

[
  (list_marker_plus)
  (list_marker_minus)
  (list_marker_star)
  (list_marker_dot)
  (list_marker_parenthesis)
  (task_list_marker_checked)
  (task_list_marker_unchecked)
] @markup.list

[
  (block_quote_marker)
  (block_continuation)
] @markup.quote

(thematic_break) @punctuation.special

(link_reference_definition
  (link_label) @markup.link
  (link_destination) @markup.link.url
  (link_title)? @string)

(pipe_table_header
  (pipe_table_cell) @markup.heading)

(pipe_table_delimiter_row) @punctuation.special

(pipe_table_header "|" @punctuation.delimiter)
(pipe_table_row "|" @punctuation.delimiter)

[
  (backslash_escape)
  (entity_reference)
  (numeric_character_reference)
] @string.escape
