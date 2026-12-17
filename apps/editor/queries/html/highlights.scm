; Started from tree-sitter-html-0.23.2 queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
(tag_name) @tag
(erroneous_end_tag_name) @tag
(attribute_name) @attribute
(attribute_value) @string
(quoted_attribute_value) @string
(entity) @string.escape
(comment) @comment

(doctype) @constant
"doctype" @keyword

"=" @operator

[
  "<"
  ">"
  "</"
  "/>"
  "<!"
] @punctuation.bracket
