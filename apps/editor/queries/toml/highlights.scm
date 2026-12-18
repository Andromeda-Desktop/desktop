; Started from tree-sitter-toml-0.7.0 queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; General patterns first: the last pattern that matches a node paints it.

; Keys
;-----

[
  (bare_key)
  (quoted_key)
] @property

; Table headers (a dotted header nests to the left, so each depth needs its own pattern)
[
  (table . [(bare_key) (quoted_key)] @type)
  (table_array_element . [(bare_key) (quoted_key)] @type)
  (table . (dotted_key [(bare_key) (quoted_key)] @type))
  (table_array_element . (dotted_key [(bare_key) (quoted_key)] @type))
  (table . (dotted_key (dotted_key [(bare_key) (quoted_key)] @type)))
  (table_array_element . (dotted_key (dotted_key [(bare_key) (quoted_key)] @type)))
  (table . (dotted_key (dotted_key (dotted_key [(bare_key) (quoted_key)] @type))))
  (table_array_element . (dotted_key (dotted_key (dotted_key [(bare_key) (quoted_key)] @type))))
]

; Literals
;---------

(string) @string

(escape_sequence) @string.escape

(boolean) @boolean

[
  (integer)
  (float)
] @number

[
  (offset_date_time)
  (local_date_time)
  (local_date)
  (local_time)
] @string.special

(comment) @comment

; Punctuation
;------------

[
  "."
  ","
] @punctuation.delimiter

"=" @operator

[
  "["
  "]"
  "[["
  "]]"
  "{"
  "}"
] @punctuation.bracket
