(class_specifier name: (_) @name body: (_)) @item
(namespace_definition name: (_) @name) @item
(concept_definition name: (_) @name) @item
(alias_declaration name: (_) @name) @item

; Method declarations in a class body and prototypes in a namespace; not function-pointer members.
(field_declaration
  declarator: [
    (function_declarator declarator: [(field_identifier) (operator_name) (destructor_name)])
    (pointer_declarator declarator: (function_declarator declarator: (field_identifier)))
    (reference_declarator (function_declarator declarator: (field_identifier)))
  ] @name) @item
(field_declaration_list
  (declaration declarator: (function_declarator) @name) @item)
(declaration_list
  (declaration
    declarator: [(function_declarator) (pointer_declarator declarator: (function_declarator))
                 (reference_declarator (function_declarator))] @name) @item)
(declaration_list
  (template_declaration
    (declaration declarator: (function_declarator) @name)) @item)
(translation_unit
  (template_declaration
    (declaration declarator: (function_declarator) @name)) @item)
(translation_unit
  (declaration declarator: (reference_declarator (function_declarator)) @name) @item)
