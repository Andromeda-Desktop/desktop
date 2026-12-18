; Started from tree-sitter-css-0.25.0 queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; General patterns first: the last pattern that matches a node paints it.

[
  (comment)
  (js_comment)
] @comment

; Selectors
;----------

(tag_name) @tag
(nesting_selector) @tag
(universal_selector) @tag

(class_name) @type
(id_name) @type
(namespace_name) @module

(pseudo_element_selector
  (tag_name) @attribute)
(pseudo_class_selector
  (class_name) @attribute)
(attribute_name) @attribute
(attribute_selector
  (plain_value) @string)

; Properties and values
;----------------------

(property_name) @property
(feature_name) @property

((property_name) @variable
  (#match? @variable "^--"))
((plain_value) @variable
  (#match? @variable "^--"))

(function_name) @function

(unit) @number

; The grammar reads the "px/1.5" of "16px/1.5" as one plain value.
((plain_value) @number
  (#match? @number "^([a-zA-Z%]*/)?[-+]?\\.?[0-9]"))

(string_value) @string
(escape_sequence) @string.escape
(color_value) @constant
(integer_value) @number
(float_value) @number

; At-rules
;---------

[
  "@charset"
  "@import"
  "@keyframes"
  "@media"
  "@namespace"
  "@scope"
  "@supports"
  (at_keyword)
  (to)
  (from)
  (important)
  "and"
  "not"
  "of"
  "only"
  "or"
  "selector"
] @keyword

(keyframes_name) @label

; Tokens
;-------

[
  "~"
  ">"
  "+"
  "-"
  "*"
  "/"
  "="
  "^="
  "|="
  "~="
  "$="
  "*="
] @operator

; The universal selector is a token of its own and not the multiplication operator.
(universal_selector) @tag

[
  "#"
  ","
  "."
  ":"
  "::"
  ";"
] @punctuation.delimiter

[
  "{"
  "}"
  "("
  ")"
  "["
  "]"
] @punctuation.bracket
