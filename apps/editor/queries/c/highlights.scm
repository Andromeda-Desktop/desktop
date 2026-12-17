; Started from tree-sitter-c-0.24.2 queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; General patterns first: the last pattern that matches a node paints it.

(identifier) @variable
(field_identifier) @property
(statement_identifier) @label
(type_identifier) @type
[(primitive_type) (sized_type_specifier)] @type.builtin

((identifier) @constant
  (#match? @constant "^[A-Z][A-Z\\d_]*$"))

(call_expression
  function: (identifier) @function)
(call_expression
  function: (field_expression
    field: (field_identifier) @function.method))
(function_declarator
  declarator: (identifier) @function)
(preproc_function_def
  name: (identifier) @function.macro)
(preproc_def
  name: (identifier) @constant)

[
  "break" "case" "const" "continue" "default" "do" "else" "enum" "extern" "for" "goto" "if" "inline" "register"
  "restrict" "return" "sizeof" "static" "struct" "switch" "typedef" "union" "volatile" "while"
] @keyword

[
  "#define" "#elif" "#elifdef" "#elifndef" "#else" "#endif" "#if" "#ifdef" "#ifndef" "#include"
  (preproc_directive)
] @keyword

[
  "--" "-" "-=" "->" "=" "!=" "*" "&" "&&" "+" "++" "+=" "<" "==" ">" "||" "!" "~" "|" "^" "%" "/" "<=" ">="
  "<<" ">>" "*=" "/=" "%=" "&=" "|=" "^=" "<<=" ">>="
] @operator

["." ";" ","] @punctuation.delimiter
["(" ")" "[" "]" "{" "}"] @punctuation.bracket

[(string_literal) (system_lib_string)] @string
(escape_sequence) @string.escape
(char_literal) @character
(number_literal) @number
[(true) (false)] @boolean
(null) @constant.builtin

(comment) @comment
