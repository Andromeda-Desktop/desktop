; Nodes only the JavaScript grammar has (TypeScript wraps parameters in required_parameter); composed after ecma and jsx.

(formal_parameters (identifier) @variable.parameter)
(formal_parameters (assignment_pattern left: (identifier) @variable.parameter))
(formal_parameters (rest_pattern (identifier) @variable.parameter))
(formal_parameters (object_pattern (shorthand_property_identifier_pattern) @variable.parameter))
(formal_parameters (object_pattern (object_assignment_pattern left: (shorthand_property_identifier_pattern) @variable.parameter)))
(formal_parameters (object_pattern (pair_pattern value: (identifier) @variable.parameter)))
(formal_parameters (array_pattern (identifier) @variable.parameter))

(field_definition
  property: [(property_identifier) (private_property_identifier)] @function.method
  value: [(function_expression) (arrow_function)])
