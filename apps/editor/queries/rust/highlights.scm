; Started from tree-sitter-rust-0.24.2 queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; General patterns first: the last pattern that matches a node paints it.

; Identifiers

(identifier) @variable
(type_identifier) @type
(primitive_type) @type.builtin
(field_identifier) @property
(shorthand_field_identifier) @property

; Operators

[
  "!="
  "%"
  "%="
  "&"
  "&&"
  "&="
  "*"
  "*="
  "+"
  "+="
  "-"
  "-="
  "->"
  ".."
  "..."
  "..="
  "/"
  "/="
  "<"
  "<<"
  "<<="
  "<="
  "="
  "=="
  "=>"
  ">"
  ">="
  ">>"
  ">>="
  "?"
  "@"
  "^"
  "^="
  "|"
  "|="
  "||"
  "!"
] @operator

; Punctuation

["(" ")" "[" "]" "{" "}"] @punctuation.bracket
(type_arguments ["<" ">"] @punctuation.bracket)
(type_parameters ["<" ">"] @punctuation.bracket)
(bracketed_type ["<" ">"] @punctuation.bracket)
(for_lifetimes ["<" ">"] @punctuation.bracket)
["::" ":" "." "," ";"] @punctuation.delimiter
"$" @punctuation.special
(attribute_item "#" @punctuation.special)
(inner_attribute_item ["#" "!"] @punctuation.special)

; Uppercase names are enum variants or tuple structs; all-caps names are constants
((identifier) @constructor
  (#match? @constructor "^[A-Z]"))
((identifier) @constant
  (#match? @constant "^[A-Z][A-Z\\d_]*$"))

; Paths: lowercase segments are modules, uppercase ones are types
(scoped_identifier
  path: (identifier) @module)
(scoped_identifier
  path: (scoped_identifier
    name: (identifier) @module))
(scoped_type_identifier
  path: (identifier) @module)
(scoped_type_identifier
  path: (scoped_identifier
    name: (identifier) @module))
((scoped_identifier
  path: (identifier) @type)
  (#match? @type "^[A-Z]"))
((scoped_identifier
  path: (scoped_identifier
    name: (identifier) @type))
  (#match? @type "^[A-Z]"))
((scoped_type_identifier
  path: (identifier) @type)
  (#match? @type "^[A-Z]"))
((scoped_type_identifier
  path: (scoped_identifier
    name: (identifier) @type))
  (#match? @type "^[A-Z]"))
(use_declaration
  argument: (identifier) @module)
(use_wildcard (identifier) @module)
(use_wildcard (scoped_identifier name: (identifier) @module))
(scoped_use_list
  path: (identifier) @module)
(scoped_use_list
  path: (scoped_identifier
    name: (identifier) @module))
(use_as_clause
  alias: (identifier) @module)
(mod_item
  name: (identifier) @module)
(extern_crate_declaration
  name: (identifier) @module)
((use_list (identifier) @type)
  (#match? @type "^[A-Z]"))
((scoped_use_list
  list: (use_list (identifier) @type))
  (#match? @type "^[A-Z]"))
((use_declaration
  argument: (scoped_identifier
    name: (identifier) @type))
  (#match? @type "^[A-Z]"))
((use_as_clause
  path: (scoped_identifier
    name: (identifier) @type))
  (#match? @type "^[A-Z]"))
((use_as_clause
  path: (identifier) @type)
  (#match? @type "^[A-Z]"))
((use_as_clause
  alias: (identifier) @type)
  (#match? @type "^[A-Z]"))

; Struct patterns name either enum variants or structs; both read as constructors
(struct_pattern
  type: (scoped_type_identifier
    name: (type_identifier) @constructor))
(enum_variant
  name: (identifier) @constructor)
(const_item
  name: (identifier) @constant)
(static_item
  name: (identifier) @constant)
(const_parameter
  name: (identifier) @constant)

; Functions

(call_expression
  function: (identifier) @function)
(call_expression
  function: (field_expression
    field: (field_identifier) @function.method))
(call_expression
  function: (scoped_identifier
    "::"
    name: (identifier) @function))
((call_expression
  function: (identifier) @constructor)
  (#match? @constructor "^[A-Z]"))
((call_expression
  function: (scoped_identifier
    "::"
    name: (identifier) @constructor))
  (#match? @constructor "^[A-Z]"))

(generic_function
  function: (identifier) @function)
(generic_function
  function: (scoped_identifier
    name: (identifier) @function))
(generic_function
  function: (field_expression
    field: (field_identifier) @function.method))

(macro_invocation
  macro: (identifier) @function.macro
  "!" @function.macro)
(macro_invocation
  macro: (scoped_identifier
    name: (identifier) @function.macro)
  "!" @function.macro)
(macro_definition
  name: (identifier) @function.macro)
(metavariable) @variable
(fragment_specifier) @type.builtin

(function_item
  name: (identifier) @function)
(function_signature_item
  name: (identifier) @function)
(impl_item
  body: (declaration_list
    (function_item
      name: (identifier) @function.method)))
(trait_item
  body: (declaration_list
    (function_item
      name: (identifier) @function.method)))
(trait_item
  body: (declaration_list
    (function_signature_item
      name: (identifier) @function.method)))

; Parameters

(parameter
  pattern: (identifier) @variable.parameter)
(parameter
  pattern: (mut_pattern
    (identifier) @variable.parameter))
(parameter
  pattern: (ref_pattern
    (identifier) @variable.parameter))
(closure_parameters
  (identifier) @variable.parameter)
(closure_parameters
  (parameter
    pattern: (identifier) @variable.parameter))

; Lifetimes and labels

(lifetime
  "'" @label
  (identifier) @label)
(label
  "'" @label
  (identifier) @label)

; Comments

(line_comment) @comment
(block_comment) @comment

; Keywords

[
  "as"
  "async"
  "await"
  "break"
  "const"
  "continue"
  "default"
  "dyn"
  "else"
  "enum"
  "extern"
  "fn"
  "for"
  "gen"
  "if"
  "impl"
  "in"
  "let"
  "loop"
  "macro_rules!"
  "match"
  "mod"
  "move"
  "pub"
  "raw"
  "ref"
  "return"
  "static"
  "struct"
  "trait"
  "try"
  "type"
  "union"
  "unsafe"
  "use"
  "where"
  "while"
  "yield"
] @keyword
(crate) @keyword
(super) @keyword
(mutable_specifier) @keyword
(self) @variable.builtin
(use_list (self) @keyword)
(scoped_use_list (self) @keyword)
(scoped_identifier (self) @keyword)
(use_wildcard (self) @keyword)
(visibility_modifier (self) @keyword)

; Literals

(char_literal) @character
(string_literal) @string
(raw_string_literal) @string
(escape_sequence) @string.escape
(boolean_literal) @boolean
(integer_literal) @number
(float_literal) @number
(negative_literal) @number

; Attributes

(attribute
  (identifier) @attribute)
(attribute
  (scoped_identifier
    name: (identifier) @attribute))
((attribute
  (identifier) @_name
  arguments: (token_tree (identifier) @type))
  (#eq? @_name "derive"))
(shebang) @comment
