; Started from tree-sitter-html-0.23.2 queries/injections.scm (MIT; licence in usr/share/licenses/andromeda-editor-git).

; <script> is JavaScript (classic or module) unless its type says otherwise.
((script_element
  (start_tag) @_start
  (raw_text) @injection.content)
  (#not-match? @_start "type\\s*=\\s*[\"']?(application/(ld\\+)?json|importmap|text/(x-)?(template|handlebars|html|ejs))")
  (#set! injection.language "javascript"))

((script_element
  (start_tag) @_start
  (raw_text) @injection.content)
  (#match? @_start "type\\s*=\\s*[\"']?(application/(ld\\+)?json|importmap)")
  (#set! injection.language "json"))

((script_element
  (start_tag) @_start
  (raw_text) @injection.content)
  (#match? @_start "type\\s*=\\s*[\"']?text/(x-)?(template|handlebars|html|ejs)")
  (#set! injection.language "html"))

((style_element
  (raw_text) @injection.content)
  (#set! injection.language "css"))

; Inline event handlers: onclick="save()"
((attribute
  (attribute_name) @_name
  (quoted_attribute_value
    (attribute_value) @injection.content))
  (#match? @_name "^on[a-z]+$")
  (#set! injection.language "javascript"))
