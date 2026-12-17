; Started from tree-sitter-javascript-0.25.0 queries/injections.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).
; A tagged template literal is parsed in the language its tag names: html`...`, css`...`, sql`...` (skipped when no
; grammar is known).

(call_expression
  function: [
    (identifier) @injection.language
    (member_expression
      property: (property_identifier) @injection.language)
  ]
  arguments: (template_string (string_fragment) @injection.content)
  (#set! injection.combined)
  (#set! injection.include-children))

; styled-components, emotion and goober: keyframes`...`, createGlobalStyle`...`, styled.div`...`,
; styled(Button)`...`, styled.div.attrs(...)`...` (css`...` is the tag rule above)
(call_expression
  function: [
    (identifier) @_tag
    (member_expression
      object: (identifier) @_tag)
    (call_expression
      function: (identifier) @_tag)
    (call_expression
      function: (member_expression
        object: (identifier) @_tag))
    (call_expression
      function: (member_expression
        object: (member_expression
          object: (identifier) @_tag)))
  ]
  arguments: (template_string (string_fragment) @injection.content)
  (#any-of? @_tag "styled" "keyframes" "createGlobalStyle" "injectGlobal")
  (#set! injection.language "css")
  (#set! injection.combined)
  (#set! injection.include-children))
