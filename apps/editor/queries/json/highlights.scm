; Started from tree-sitter-json-0.24.8 queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; General patterns first: the last pattern that matches a node paints it.
(string) @string

(number) @number

[
  (true)
  (false)
] @boolean

(null) @constant.builtin

(pair
  key: (string) @property)

(escape_sequence) @string.escape

(comment) @comment

["," ":"] @punctuation.delimiter
["[" "]" "{" "}"] @punctuation.bracket
