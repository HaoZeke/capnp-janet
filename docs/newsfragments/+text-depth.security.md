Text parentheses and brackets stop at 64 levels even when the reader nesting limit is higher.
64 empty parentheses decode, and depth 65 is a parse error.
A value token inside those delimiters counts as 1 more level.
A leaf inside 63 groups decodes, and a leaf inside 64 groups is a parse error.
