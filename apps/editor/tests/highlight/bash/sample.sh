#!/bin/bash
# <- @comment
# deploy script
# <- @comment
set -euo pipefail
# <- @function.builtin
#   ^^^^ @constant
NAME="world"
# <- @constant
#   ^ @operator
#    ^^^^^^^ @string
count=3
# <- @variable !@constant
#     ^ @number
greet() {
# <- @function
#    ^ @punctuation.bracket
#       ^ @punctuation.bracket
  local who=$1
# ^^^^^ @keyword
#       ^^^ @variable
#           ^ @punctuation.special
#            ^ @variable.builtin
  echo "hello ${who:-$NAME} at $(date +%s)" >&2
# ^^^^ @function.builtin
#      ^^^^^^^ @string
#             ^^ @punctuation.special
#               ^^^ @variable
#                  ^^ @operator
#                     ^^^^ @constant
#                              ^^ @punctuation.special
#                                ^^^^ @function !@function.builtin
#                                     ^^^ @variable
#                                           ^^ @operator
#                                             ^ @number
}
# <- @punctuation.bracket
function build {
# <- @keyword
#        ^^^^^ @function
  if [[ -f "$1" && $count -gt 2 ]]; then
# ^^ @keyword
#    ^^ @punctuation.bracket
#       ^^ @operator
#               ^^ @operator
#                         ^^^ @operator
#                               ^^ @punctuation.bracket
#                                   ^^^^ @keyword
    for f in *.c; do
#   ^^^ @keyword
#       ^ @variable
#         ^^ @keyword
#                 ^^ @keyword
      gcc -O2 -o "${f%.c}" "$f" || exit 1
#     ^^^ @function
#         ^^^ @constant
#                     ^^ @string.special
#                               ^^ @operator
#                                  ^^^^ @function.builtin
    done
#   ^^^^ @keyword
  elif [ -z "$1" ]; then
# ^^^^ @keyword
#        ^^ @operator
    printf '%s\n' 'raw'
#   ^^^^^^ @function.builtin
#          ^^^^^^ @string
#                 ^^^^^ @string
  else
# ^^^^ @keyword
    cat <<EOF2
#   ^^^ @function
#       ^^ @operator
#         ^^^^ @string
Name: $NAME
# <- @string
#     ^^^^^ @variable
#      ^^^^ @constant
EOF2
# <- @string
  fi
# ^^ @keyword
  case "$1" in
# ^^^^ @keyword
#           ^^ @keyword
    a|b) echo ab ;;
#    ^ @operator
#                ^^ @punctuation.delimiter
    *) echo other ;;
  esac
# ^^^^ @keyword
  while read -r line; do echo "$line"; done < <(ls)
# ^^^^^ @keyword
#       ^^^^ @function.builtin
#                                             ^^ @punctuation.special
#                                               ^^ @function
#                                           ^ @operator
  echo $((count + 1)) $? $@ $'tab\t'
#      ^^^ @punctuation.special
#         ^^^^^ @variable
#               ^ @operator
#                 ^ @number
#                      ^ @variable.builtin
#                         ^ @variable.builtin
#                           ^^^^^^^^ @string
  arr=(a b c)
# ^^^ @variable
  echo ${arr[0]} "${arr[@]}"
#        ^^^ @variable
  export PATH="$HOME/bin:$PATH"
# ^^^^^^ @keyword
#        ^^^^ @constant
#               ^^^^ @constant
  unset arr
# ^^^^^ @keyword
  declare -A map=([k]=v)
# ^^^^^^^ @keyword
  select opt in a b; do break; done
# ^^^^^^ @keyword
  until true; do sleep 1; done
# ^^^^^ @keyword
#                ^^^^^ @function
#       ^^^^ @function.builtin
  ! grep -q x file && echo no || echo yes
# ^ @operator
#   ^^^^ @function
  cmd1 | cmd2 2> /dev/null &
#      ^ @operator
#             ^ @number
#              ^ @operator
#                          ^ @operator
}
