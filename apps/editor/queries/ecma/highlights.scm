; Started from tree-sitter-javascript-0.25.0 queries/highlights.scm queries/highlights-params.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; Shared by JavaScript, TypeScript and TSX (only nodes all three grammars have). The last pattern that matches a node
; paints it and jsx/typescript queries follow this file, so general patterns stay here and specific ones come later.

; Variables and properties
;-------------------------

(identifier) @variable
[(shorthand_property_identifier) (shorthand_property_identifier_pattern)] @variable
(property_identifier) @property
(private_property_identifier) @property
(statement_identifier) @label

((identifier) @constructor
  (#match? @constructor "^[A-Z]"))

([
    (identifier)
    (shorthand_property_identifier)
    (shorthand_property_identifier_pattern)
  ] @constant
  (#match? @constant "^[A-Z_][A-Z\\d_]+$"))

((identifier) @variable.builtin
  (#match? @variable.builtin "^(arguments|module|console|window|document|globalThis)$"))

((identifier) @function.builtin
  (#eq? @function.builtin "require"))

; Classes
;--------

(class_declaration
  name: (_) @type)
(class
  name: (_) @type)

; Function and method definitions
;--------------------------------

(function_expression
  name: (identifier) @function)
(function_declaration
  name: (identifier) @function)
(generator_function
  name: (identifier) @function)
(generator_function_declaration
  name: (identifier) @function)

(method_definition
  name: [(property_identifier) (private_property_identifier)] @function.method)
((method_definition
  name: (property_identifier) @constructor)
  (#eq? @constructor "constructor"))

(pair
  key: (property_identifier) @function.method
  value: [(function_expression) (arrow_function)])

(assignment_expression
  left: (member_expression
    property: (property_identifier) @function.method)
  right: [(function_expression) (arrow_function)])

(variable_declarator
  name: (identifier) @function
  value: [(function_expression) (arrow_function)])

(assignment_expression
  left: (identifier) @function
  right: [(function_expression) (arrow_function)])

; Function and method calls
;--------------------------

(call_expression
  function: (identifier) @function)
(call_expression
  function: (member_expression
    property: [(property_identifier) (private_property_identifier)] @function.method))

(new_expression
  constructor: (identifier) @constructor)
(new_expression
  constructor: (member_expression
    property: (property_identifier) @constructor))

(import) @keyword

; Parameters (parenthesised parameter lists differ between the JavaScript and TypeScript grammars)
;-----------

(arrow_function
  parameter: (identifier) @variable.parameter)

; Literals
;---------

(this) @variable.builtin
(super) @variable.builtin

[
  (true)
  (false)
] @boolean

[
  (null)
  (undefined)
] @constant.builtin

[
  (comment)
  (html_comment)
  (hash_bang_line)
] @comment

[
  (string)
  (template_string)
] @string

(escape_sequence) @string.escape

(regex) @string.special
(number) @number

; Tokens
;-------

[
  ";"
  (optional_chain)
  "."
  ","
  ":"
] @punctuation.delimiter

[
  "-"
  "--"
  "-="
  "+"
  "++"
  "+="
  "*"
  "*="
  "**"
  "**="
  "/"
  "/="
  "%"
  "%="
  "<"
  "<="
  "<<"
  "<<="
  "="
  "=="
  "==="
  "!"
  "!="
  "!=="
  "=>"
  ">"
  ">="
  ">>"
  ">>="
  ">>>"
  ">>>="
  "~"
  "^"
  "&"
  "|"
  "^="
  "&="
  "|="
  "&&"
  "||"
  "??"
  "&&="
  "||="
  "??="
  "..."
  "?"
] @operator

; The delimiting slashes of a regex are tokens of the regex, not division.
(regex
  "/" @string.special)

[
  "("
  ")"
  "["
  "]"
  "{"
  "}"
] @punctuation.bracket

(template_substitution
  "${" @punctuation.special
  "}" @punctuation.special)

[
  "as"
  "async"
  "await"
  "break"
  "case"
  "catch"
  "class"
  "const"
  "continue"
  "debugger"
  "default"
  "delete"
  "do"
  "else"
  "export"
  "extends"
  "finally"
  "for"
  "from"
  "function"
  "get"
  "if"
  "import"
  "in"
  "instanceof"
  "let"
  "meta"
  "new"
  "of"
  "return"
  "set"
  "static"
  "switch"
  "target"
  "throw"
  "try"
  "typeof"
  "using"
  "var"
  "void"
  "while"
  "with"
  "yield"
] @keyword

; Imports and decorators
;-----------------------

(namespace_import
  (identifier) @module)
(namespace_export
  (identifier) @module)

(decorator
  "@" @attribute)
(decorator
  (identifier) @attribute)
(decorator
  (member_expression
    property: (property_identifier) @attribute))
(decorator
  (call_expression
    function: (identifier) @attribute))
(decorator
  (call_expression
    function: (member_expression
      property: (property_identifier) @attribute)))
