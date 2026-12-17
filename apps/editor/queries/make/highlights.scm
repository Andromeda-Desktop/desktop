; Started from tree-sitter-make-1.1.1 queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; General patterns first: the last pattern that matches a node paints it.

; Values

(variable_assignment
  value: (text) @string)
(define_directive
  value: (raw_text) @string)
(string) @string
(escape) @string.escape
(comment) @comment

; Variables: names read as constants, implicit-rule variables and automatic variables as built-ins

(variable_assignment
  name: (word) @constant)
(define_directive
  name: (word) @constant)
(shell_assignment
  name: (word) @constant)
(undefine_directive
  variable: (word) @constant)
(export_directive
  variables: (list (word) @constant))
(unexport_directive
  variables: (list (word) @constant))
(variable_reference
  (word) @constant)
(substitution_reference
  text: (word) @constant)
(ifdef_directive
  variable: (word) @constant)
(ifndef_directive
  variable: (word) @constant)

(variable_assignment
  name: (word) @constant.builtin
  (#match? @constant.builtin "^(AR|AS|CC|CXX|CPP|FC|M2C|PC|CO|GET|LEX|YACC|LINT|MAKEINFO|TEX|TEXI2DVI|WEAVE|CWEAVE|TANGLE|CTANGLE|RM|ARFLAGS|ASFLAGS|CFLAGS|CXXFLAGS|COFLAGS|CPPFLAGS|FFLAGS|GFLAGS|LDFLAGS|LDLIBS|LFLAGS|YFLAGS|PFLAGS|RFLAGS|LINTFLAGS|PRE_INSTALL|POST_INSTALL|NORMAL_INSTALL|PRE_UNINSTALL|POST_UNINSTALL|NORMAL_UNINSTALL|MAKE|MAKEFLAGS|MAKEFILE_LIST|MAKE_RESTARTS|MAKE_TERMOUT|MAKE_TERMERR|SHELL|MAKECMDGOALS|CURDIR|\\.DEFAULT_GOAL|\\.EXTRA_PREREQS)$"))
(variable_reference
  (word) @constant.builtin
  (#match? @constant.builtin "^(AR|AS|CC|CXX|CPP|FC|M2C|PC|CO|GET|LEX|YACC|LINT|MAKEINFO|TEX|TEXI2DVI|WEAVE|CWEAVE|TANGLE|CTANGLE|RM|ARFLAGS|ASFLAGS|CFLAGS|CXXFLAGS|COFLAGS|CPPFLAGS|FFLAGS|GFLAGS|LDFLAGS|LDLIBS|LFLAGS|YFLAGS|PFLAGS|RFLAGS|LINTFLAGS|PRE_INSTALL|POST_INSTALL|NORMAL_INSTALL|PRE_UNINSTALL|POST_UNINSTALL|NORMAL_UNINSTALL|MAKE|MAKEFLAGS|MAKEFILE_LIST|MAKE_RESTARTS|MAKE_TERMOUT|MAKE_TERMERR|SHELL|MAKECMDGOALS|CURDIR|\\.DEFAULT_GOAL|\\.EXTRA_PREREQS|\\.VARIABLES|\\.FEATURES|\\.INCLUDE_DIRS|\\.LOADED)$"))

[
  "VPATH"
  ".RECIPEPREFIX"
] @constant.builtin

; Targets

(targets
  (word) @function)
(targets
  (word) @function.builtin
  (#match? @function.builtin "^\\.(PHONY|SUFFIXES|DEFAULT|PRECIOUS|INTERMEDIATE|SECONDARY|SECONDEXPANSION|DELETE_ON_ERROR|IGNORE|LOW_RESOLUTION_TIME|SILENT|EXPORT_ALL_VARIABLES|NOTPARALLEL|ONESHELL|POSIX)$"))

; Wildcard and pattern words
((word) @string.special
  (#match? @string.special "[%*?]"))

; Operators and punctuation

[
  "="
  ":="
  "::="
  "?="
  "+="
  "!="
  "@"
  "-"
  "+"
] @operator

[
  ":"
  "&:"
  "::"
  "|"
  ";"
  ","
  "\""
  "'"
] @punctuation.delimiter

[
  "("
  ")"
  "{"
  "}"
] @punctuation.bracket

[
  "$"
  "$$"
] @punctuation.special

(automatic_variable
  _ @variable.builtin)

; Keywords and functions

[
  "define"
  "else"
  "endef"
  "endif"
  "export"
  "ifdef"
  "ifeq"
  "ifndef"
  "ifneq"
  "include"
  "-include"
  "sinclude"
  "override"
  "private"
  "undefine"
  "unexport"
  "vpath"
] @keyword

(function_call
  function: _ @function.builtin)
(shell_function
  function: "shell" @function.builtin)
