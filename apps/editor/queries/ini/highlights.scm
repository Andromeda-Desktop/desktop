; Started from tree-sitter-ini-1.4.0 queries/highlights.scm (Apache-2.0; licence in usr/share/licenses/andromeda-editor-git).
; General patterns first: the last pattern that matches a node paints it.
; The grammar's setting_value starts at the space after `=`, so the regexes allow it.
(setting_value) @string

((setting_value) @number
  (#match? @number "^\\s*[-+]?(0[xX][0-9a-fA-F]+|[0-9]+(\\.[0-9]+)?([eE][-+]?[0-9]+)?)\\s*$"))

((setting_value) @boolean
  (#match? @boolean "^\\s*([Tt]rue|[Ff]alse|TRUE|FALSE|[Yy]es|[Nn]o|YES|NO|[Oo]n|[Oo]ff|ON|OFF)\\s*$"))

(section_name
  (text) @type)

(setting
  (setting_name) @property)

(comment) @comment

[
  "["
  "]"
] @punctuation.bracket

"=" @operator
