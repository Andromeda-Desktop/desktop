; Started from tree-sitter-python-0.25.0 queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; General patterns first: the last pattern that matches a node paints it.

; Identifiers

(identifier) @variable

((identifier) @constructor
  (#match? @constructor "^[A-Z]"))

((identifier) @constant
  (#match? @constant "^[A-Z][A-Z_0-9]*$"))

; Types

(type (identifier) @type)
(generic_type (identifier) @type)
(type (binary_operator left: (identifier) @type))
(type (binary_operator right: (identifier) @type))
(class_definition
  name: (identifier) @type)
(class_definition
  superclasses: (argument_list (identifier) @type))
(class_pattern (dotted_name (identifier) @type))

; Built-in classes and exceptions, anywhere a plain name stands for them

((identifier) @type.builtin
  (#any-of? @type.builtin
    "bool" "bytearray" "bytes" "complex" "dict" "float" "frozenset" "int" "list" "memoryview" "object" "range"
    "set" "slice" "str" "tuple" "type"
    "BaseException" "Exception" "ArithmeticError" "AssertionError" "AttributeError" "EOFError" "ImportError"
    "IndexError" "KeyError" "KeyboardInterrupt" "LookupError" "MemoryError" "NameError" "NotImplementedError"
    "OSError" "OverflowError" "RuntimeError" "StopIteration" "SyntaxError" "SystemExit" "TypeError"
    "ValueError" "ZeroDivisionError" "FileNotFoundError" "PermissionError" "TimeoutError" "UnicodeError"))

; Attribute names, and dotted type names which read as types

(attribute
  attribute: (identifier) @property)
(type (attribute attribute: (identifier) @type))
(class_definition
  superclasses: (argument_list (attribute attribute: (identifier) @type)))

; Modules

(import_statement
  name: (dotted_name (identifier) @module))
(import_statement
  name: (aliased_import
    name: (dotted_name (identifier) @module)
    alias: (identifier) @module))
(import_from_statement
  module_name: (dotted_name (identifier) @module))
(import_from_statement
  module_name: (relative_import (dotted_name (identifier) @module)))
(future_import_statement
  name: (dotted_name (identifier) @module))
(aliased_import
  alias: (identifier) @module)

; Parameters

(parameters
  (identifier) @variable.parameter)
(lambda_parameters
  (identifier) @variable.parameter)
(default_parameter
  name: (identifier) @variable.parameter)
(typed_parameter
  (identifier) @variable.parameter)
(typed_default_parameter
  name: (identifier) @variable.parameter)
(list_splat_pattern
  (identifier) @variable.parameter)
(dictionary_splat_pattern
  (identifier) @variable.parameter)
(keyword_argument
  name: (identifier) @variable.parameter)

((identifier) @variable.builtin
  (#match? @variable.builtin "^(self|cls)$"))

; Functions

(function_definition
  name: (identifier) @function)

(call
  function: (identifier) @function)
(call
  function: (attribute
    attribute: (identifier) @function.method))

((call
  function: (identifier) @constructor)
  (#match? @constructor "^[A-Z]"))

((call
  function: (identifier) @function.builtin)
  (#any-of? @function.builtin
    "abs" "aiter" "all" "anext" "any" "ascii" "bin" "bool" "breakpoint" "bytearray" "bytes" "callable" "chr"
    "classmethod" "compile" "complex" "delattr" "dict" "dir" "divmod" "enumerate" "eval" "exec" "filter" "float"
    "format" "frozenset" "getattr" "globals" "hasattr" "hash" "help" "hex" "id" "input" "int" "isinstance"
    "issubclass" "iter" "len" "list" "locals" "map" "max" "memoryview" "min" "next" "object" "oct" "open" "ord"
    "pow" "print" "property" "range" "repr" "reversed" "round" "set" "setattr" "slice" "sorted" "staticmethod"
    "str" "sum" "super" "tuple" "type" "vars" "zip" "__import__"))

; Decorators

(decorator
  (identifier) @attribute)
(decorator
  (attribute
    attribute: (identifier) @attribute))
(decorator
  (call
    function: (identifier) @attribute))
(decorator
  (call
    function: (attribute
      attribute: (identifier) @attribute)))

; Literals

[
  (none)
  (ellipsis)
] @constant.builtin

[
  (true)
  (false)
] @boolean

[
  (integer)
  (float)
] @number

(comment) @comment

(string) @string
(escape_sequence) @string.escape
(escape_interpolation) @string.escape
(format_specifier) @string.special
(type_conversion) @string.special

; Operators

[
  "-"
  "-="
  "!="
  "*"
  "**"
  "**="
  "*="
  "/"
  "//"
  "//="
  "/="
  "&"
  "&="
  "%"
  "%="
  "^"
  "^="
  "+"
  "->"
  "+="
  "<"
  "<<"
  "<<="
  "<="
  "<>"
  "="
  ":="
  "=="
  ">"
  ">="
  ">>"
  ">>="
  "|"
  "|="
  "~"
  "@"
  "@="
] @operator

(wildcard_import) @operator
(import_prefix) @punctuation.delimiter

["(" ")" "[" "]" "{" "}"] @punctuation.bracket
["," "." ":" ";"] @punctuation.delimiter

; Keywords

[
  "and"
  "as"
  "assert"
  "async"
  "await"
  "break"
  "case"
  "class"
  "continue"
  "def"
  "del"
  "elif"
  "else"
  "except"
  "exec"
  "finally"
  "for"
  "from"
  "global"
  "if"
  "import"
  "in"
  "is"
  "is not"
  "lambda"
  "match"
  "nonlocal"
  "not"
  "not in"
  "or"
  "pass"
  "print"
  "raise"
  "return"
  "try"
  "type"
  "while"
  "with"
  "yield"
] @keyword
(decorator
  "@" @attribute)
(interpolation
  "{" @punctuation.special
  "}" @punctuation.special)
