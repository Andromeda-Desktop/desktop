; The outline: @item a definition, @name the node whose first line the outline shows.
(function_definition declarator: (_) @name) @item

(translation_unit
  (declaration
    declarator: [(function_declarator) (pointer_declarator declarator: (function_declarator))] @name) @item)

(struct_specifier name: (_) @name body: (_)) @item
(union_specifier name: (_) @name body: (_)) @item
(enum_specifier name: (_) @name body: (_)) @item
(type_definition) @name @item
