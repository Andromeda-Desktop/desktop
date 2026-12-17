; Started from tree-sitter-javascript-0.25.0 queries/highlights-jsx.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; Follows ecma, so these patterns outrank its (identifier) @variable. Intrinsic tags (div) and components (Foo, Foo.Bar)
; are both tags.

(jsx_opening_element
  name: (identifier) @tag)
(jsx_closing_element
  name: (identifier) @tag)
(jsx_self_closing_element
  name: (identifier) @tag)

(jsx_opening_element
  name: (member_expression
    object: (identifier) @tag
    property: (property_identifier) @tag))
(jsx_closing_element
  name: (member_expression
    object: (identifier) @tag
    property: (property_identifier) @tag))
(jsx_self_closing_element
  name: (member_expression
    object: (identifier) @tag
    property: (property_identifier) @tag))

(jsx_opening_element
  name: (member_expression
    object: (member_expression
      object: (identifier) @tag
      property: (property_identifier) @tag)
    property: (property_identifier) @tag))
(jsx_closing_element
  name: (member_expression
    object: (member_expression
      object: (identifier) @tag
      property: (property_identifier) @tag)
    property: (property_identifier) @tag))
(jsx_self_closing_element
  name: (member_expression
    object: (member_expression
      object: (identifier) @tag
      property: (property_identifier) @tag)
    property: (property_identifier) @tag))

(jsx_opening_element
  name: (jsx_namespace_name
    (identifier) @tag))
(jsx_closing_element
  name: (jsx_namespace_name
    (identifier) @tag))
(jsx_self_closing_element
  name: (jsx_namespace_name
    (identifier) @tag))

(jsx_attribute
  (property_identifier) @attribute)
(jsx_attribute
  (jsx_namespace_name
    (identifier) @attribute))
(jsx_namespace_name
  ":" @punctuation.delimiter)

(html_character_reference) @string.escape

(jsx_opening_element
  ["<" ">"] @punctuation.bracket)
(jsx_closing_element
  ["</" ">"] @punctuation.bracket)
(jsx_self_closing_element
  ["<" "/>"] @punctuation.bracket)
