; Started from tree-sitter-cpp-0.23.4 queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; Composed over queries/c: these patterns come later and so win.

; Namespaces and types

(namespace_identifier) @module
((namespace_identifier) @type
  (#match? @type "^[A-Z]"))
(auto) @type
(placeholder_type_specifier) @type
(decltype "decltype" @keyword)
(concept_definition
  name: (identifier) @type)
(type_parameter_declaration (type_identifier) @type)

; Parameters

(parameter_declaration
  declarator: (identifier) @variable.parameter)
(parameter_declaration
  declarator: (_ declarator: (identifier) @variable.parameter))
(parameter_declaration
  declarator: (reference_declarator (identifier) @variable.parameter))
(optional_parameter_declaration
  declarator: (identifier) @variable.parameter)
(optional_parameter_declaration
  declarator: (_ declarator: (identifier) @variable.parameter))
(variadic_parameter_declaration
  declarator: (variadic_declarator (identifier) @variable.parameter))
(variadic_parameter_declaration
  declarator: (reference_declarator
    (variadic_declarator (identifier) @variable.parameter)))

; Functions

(call_expression
  function: (qualified_identifier
    name: (identifier) @function))
(call_expression
  function: (qualified_identifier
    name: (qualified_identifier
      name: (identifier) @function)))
(call_expression
  function: (qualified_identifier
    name: (qualified_identifier
      name: (qualified_identifier
        name: (identifier) @function))))
(call_expression
  function: (qualified_identifier
    name: (template_function
      name: (identifier) @function)))
(call_expression
  function: (template_function
    name: (identifier) @function))
(call_expression
  function: (field_expression
    field: (template_method
      name: (field_identifier) @function.method)))
(template_function
  name: (identifier) @function)
(template_method
  name: (field_identifier) @function.method)

(function_declarator
  declarator: (qualified_identifier
    name: (identifier) @function))
(function_declarator
  declarator: (qualified_identifier
    name: (qualified_identifier
      name: (identifier) @function)))
(function_declarator
  declarator: (field_identifier) @function.method)
(function_declarator
  declarator: (destructor_name (identifier) @function))
(function_declarator
  declarator: (operator_name) @function)
(function_declarator
  declarator: (qualified_identifier
    name: (destructor_name (identifier) @function)))
(function_declarator
  declarator: (qualified_identifier
    name: (operator_name) @function))
(call_expression
  function: (field_expression
    field: (field_identifier) @function.method))
(operator_cast) @function
(user_defined_literal
  (literal_suffix) @function)

; Constants

(this) @variable.builtin
(null "nullptr" @constant.builtin)

; Keywords

[
  "alignas"
  "alignof"
  "catch"
  "class"
  "co_await"
  "co_return"
  "co_yield"
  "concept"
  "consteval"
  "constexpr"
  "constinit"
  "decltype"
  "delete"
  "explicit"
  "final"
  "friend"
  "mutable"
  "namespace"
  "new"
  "noexcept"
  "operator"
  "override"
  "private"
  "protected"
  "public"
  "requires"
  "static_assert"
  "template"
  "thread_local"
  "throw"
  "try"
  "typename"
  "using"
  "virtual"
  "__asm__"
  "__attribute__"
  "__declspec"
  "__extension__"
  "__inline"
  "__inline__"
  "__restrict__"
  "__volatile__"
  "asm"
  "noreturn"
  "offsetof"
  "defined"
] @keyword

(access_specifier) @keyword
(virtual_specifier) @keyword

; Word operators and the C++ punctuation the C patterns do not know

[
  "and" "and_eq" "bitand" "bitor" "compl" "not" "not_eq" "or" "or_eq" "xor" "xor_eq"
] @operator

[
  "<=>" "->*" ".*" "..." "?" "&&" "||"
] @operator

["::" ":"] @punctuation.delimiter
(template_argument_list ["<" ">"] @punctuation.bracket)
(template_parameter_list ["<" ">"] @punctuation.bracket)
["[[" "]]"] @punctuation.bracket
(attribute_declaration) @attribute
(attribute
  name: (identifier) @attribute)

; Literals

(raw_string_literal) @string
(raw_string_delimiter) @string
