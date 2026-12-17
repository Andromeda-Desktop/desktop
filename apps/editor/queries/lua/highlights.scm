; Started from tree-sitter-lua-0.5.0 queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; General patterns first: the last pattern that matches a node paints it.

; Variables

(identifier) @variable

((identifier) @constant
  (#match? @constant "^[A-Z][A-Z_0-9]+$"))

((identifier) @variable.builtin
  (#eq? @variable.builtin "self"))

((identifier) @module
  (#any-of? @module
    "_G" "coroutine" "debug" "io" "math" "os" "package" "string" "table" "utf8"))

((identifier) @constant.builtin
  (#eq? @constant.builtin "_VERSION"))

(vararg_expression) @variable.builtin

; Tables

(field
  name: (identifier) @property)

(dot_index_expression
  field: (identifier) @property)

; Parameters

(parameters
  name: (identifier) @variable.parameter)

; Functions

(function_declaration
  name: [
    (identifier) @function
    (dot_index_expression
      field: (identifier) @function)
  ])

(function_declaration
  name: (method_index_expression
    method: (identifier) @function.method))

(assignment_statement
  (variable_list
    .
    name: [
      (identifier) @function
      (dot_index_expression
        field: (identifier) @function)
    ])
  (expression_list
    .
    value: (function_definition)))

(table_constructor
  (field
    name: (identifier) @function
    value: (function_definition)))

(function_call
  name: [
    (identifier) @function
    (dot_index_expression
      field: (identifier) @function)
    (method_index_expression
      method: (identifier) @function.method)
  ])

(function_call
  name: (identifier) @function.builtin
  (#any-of? @function.builtin
    "assert" "collectgarbage" "dofile" "error" "getfenv" "getmetatable" "ipairs" "load" "loadfile" "loadstring"
    "module" "next" "pairs" "pcall" "print" "rawequal" "rawget" "rawlen" "rawset" "require" "select" "setfenv"
    "setmetatable" "tonumber" "tostring" "type" "unpack" "warn" "xpcall"))

; Labels and attributes

(label_statement
  (identifier) @label)
(goto_statement
  (identifier) @label)
(attribute
  (identifier) @attribute)

; Operators

[
  "+" "-" "*" "/" "//" "%" "^" "#" "&" "~" "|" "<<" ">>" ".." "==" "~=" "<" "<=" ">" ">=" "="
] @operator

; Punctuation

[";" ":" "::" "," "."] @punctuation.delimiter
["(" ")" "[" "]" "{" "}"] @punctuation.bracket

; Keywords

[
  "and"
  "do"
  "else"
  "elseif"
  "end"
  "for"
  "function"
  "global"
  "goto"
  "if"
  "in"
  "local"
  "not"
  "or"
  "repeat"
  "return"
  "then"
  "until"
  "while"
] @keyword

(break_statement) @keyword

; Literals

(nil) @constant.builtin

[
  (false)
  (true)
] @boolean

(number) @number

(string) @string

(escape_sequence) @string.escape

; Comments

(comment) @comment

(hash_bang_line) @comment
