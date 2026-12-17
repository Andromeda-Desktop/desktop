; Started from tree-sitter-diff-0.2.0 queries/highlights.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; General patterns first: the last pattern that matches a node paints it.
; The +/- markers stay inside their line's colour: nothing here captures them as punctuation.
(comment) @comment

[
  (addition)
  (new_file)
] @diff.plus

[
  (deletion)
  (old_file)
] @diff.minus

(change) @diff.delta

(location) @diff.delta

(commit) @constant

(command
  "diff" @function
  (argument) @variable.parameter)

(command (filename) @string)
(file_change (filename) @string)
(binary_change (filename) @string)

(special) @string.special

(mode) @number

[
  (binary_change)
  (similarity)
  (dissimilarity)
  (file_change)
] @label

(index
  "index" @keyword)

(similarity
  (score) @number
  "%" @number)

(dissimilarity
  (score) @number
  "%" @number)

(binary_patch
  [
    "GIT"
    "binary"
    "patch"
  ] @label)

(binary_hunk
  [
    "literal"
    "delta"
  ] @keyword
  (size) @number)

(binary_patch
  forward: (binary_hunk
    (payload) @diff.plus))

(binary_patch
  reverse: (binary_hunk
    (payload) @diff.minus))
