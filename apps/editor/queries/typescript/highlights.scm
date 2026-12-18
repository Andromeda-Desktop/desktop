; Started from tree-sitter-typescript-0.23.2 queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; Follows ecma (and jsx for TSX), so these patterns outrank its general ones.

; Types
;------

(type_identifier) @type
(predefined_type) @type.builtin
(this_type) @variable.builtin
"unique symbol" @type.builtin

(nested_type_identifier
  module: (identifier) @module)

(type_arguments
  "<" @punctuation.bracket
  ">" @punctuation.bracket)
(type_parameters
  "<" @punctuation.bracket
  ">" @punctuation.bracket)

(enum_declaration
  name: (identifier) @type)
(enum_body
  name: (property_identifier) @constant)
(enum_assignment
  name: (property_identifier) @constant)

(internal_module
  name: (identifier) @module)
(module
  name: (identifier) @module)

; Functions
;----------

(function_signature
  name: (identifier) @function)
(method_signature
  name: [(property_identifier) (private_property_identifier)] @function.method)
(abstract_method_signature
  name: [(property_identifier) (private_property_identifier)] @function.method)

(public_field_definition
  name: [(property_identifier) (private_property_identifier)] @function.method
  value: [(function_expression) (arrow_function)])

; Parameters
;-----------

(required_parameter
  pattern: (identifier) @variable.parameter)
(required_parameter
  name: (identifier) @variable.parameter)
(required_parameter
  pattern: (rest_pattern
    (identifier) @variable.parameter))
(required_parameter
  pattern: (array_pattern
    (identifier) @variable.parameter))
(required_parameter
  pattern: (object_pattern
    [
      (pair_pattern
        value: (identifier) @variable.parameter)
      (shorthand_property_identifier_pattern) @variable.parameter
      (object_assignment_pattern
        left: (shorthand_property_identifier_pattern) @variable.parameter)
    ]))
(optional_parameter
  pattern: (identifier) @variable.parameter)
(optional_parameter
  name: (identifier) @variable.parameter)

(index_signature
  name: (identifier) @variable.parameter)
(type_predicate
  name: (identifier) @variable.parameter)

; Keywords
;---------

[
  "abstract"
  "accessor"
  "assert"
  "asserts"
  "declare"
  "enum"
  "export"
  "global"
  "implements"
  "infer"
  "interface"
  "is"
  "keyof"
  "module"
  "namespace"
  "override"
  "private"
  "protected"
  "public"
  "readonly"
  "require"
  "satisfies"
  "type"
] @keyword

["?:" "+?:" "-?:"] @operator
