(tag_name) @tag
(erroneous_end_tag_name) @tag.error
(doctype) @constant
(processing_instruction) @constant
(cdata) @string
(comment) @comment
(entity) @string.escape

(attribute_name) @attribute
(attribute_value) @string

(directive_name) @keyword
(directive_value) @function
(directive_modifier) @property
(dynamic_directive_inner_value) @variable

[
  "<"
  ">"
  "</"
  "/>"
  "{{"
  "}}"
] @punctuation.bracket
