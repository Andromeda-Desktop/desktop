; Started from tree-sitter-bash-0.25.1 queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; General patterns first: the last pattern that matches a node paints it.

; Variables and expansions: an expansion resets the string it sits in, its parts paint over it

[
  (simple_expansion)
  (expansion)
  (command_substitution)
  (process_substitution)
  (arithmetic_expansion)
] @variable

(variable_name) @variable
((variable_name) @constant
  (#match? @constant "^[A-Z][A-Z0-9_]*$"))
((variable_name) @variable.builtin
  (#match? @variable.builtin "^[0-9]+$"))
(special_variable_name) @variable.builtin

; Commands

(command_name) @function
(command_name
  (word) @function.builtin
  (#any-of? @function.builtin
    "." ":" "alias" "bg" "bind" "break" "builtin" "caller" "cd" "command" "compgen" "complete" "continue" "dirs"
    "disown" "echo" "enable" "eval" "exec" "exit" "false" "fc" "fg" "getopts" "hash" "help" "history" "jobs" "kill"
    "let" "logout" "mapfile" "popd" "printf" "pushd" "pwd" "read" "readarray" "return" "set" "shift" "shopt"
    "source" "suspend" "test" "times" "trap" "true" "type" "ulimit" "umask" "unalias" "wait"))
(function_definition
  name: (word) @function)

((command
  argument: (word) @constant)
  (#match? @constant "^-"))

; Operators

[
  "!"
  "!="
  "&"
  "&&"
  "&>"
  "&>>"
  "<"
  "<&"
  "<&-"
  "<<"
  "<<-"
  "<<<"
  "<="
  "="
  "=="
  "=~"
  ">"
  ">&"
  ">&-"
  ">="
  ">>"
  ">|"
  "|"
  "|&"
  "||"
  ":-"
  ":+"
  ":="
  ":?"
  "##"
  "%%"
  "//"
  "/#"
  "/%"
  "^^"
  ",,"
  "+="
  "-="
  "*"
  "+"
  "-"
  "/"
  "%"
  "**"
  "++"
  "--"
  "^"
  "~"
] @operator
(test_operator) @operator

; Punctuation

["(" ")" "[" "]" "[[" "]]" "((" "))" "{" "}"] @punctuation.bracket
[";" ";;" ";&" ";;&" ":"] @punctuation.delimiter
["$" "${" "$(" "$((" "$[" "<(" ">(" "`" "$`"] @punctuation.special

; Keywords

[
  "case"
  "declare"
  "do"
  "done"
  "elif"
  "else"
  "esac"
  "export"
  "fi"
  "for"
  "function"
  "if"
  "in"
  "local"
  "readonly"
  "select"
  "then"
  "typeset"
  "unset"
  "unsetenv"
  "until"
  "while"
] @keyword

; Literals

[
  (string)
  (raw_string)
  (ansi_c_string)
  (heredoc_body)
  (heredoc_start)
  (heredoc_end)
] @string
(regex) @string.special
(extglob_pattern) @string.special
(number) @number
(file_descriptor) @number

(comment) @comment
