Schema load reads each field, enumerant, method and node list as a struct list, like Cap'n Proto 1.6.1.
A list of texts, integers or struct pointers in those places used to load.
Some failed with an out-of-bounds pointer error instead.
Each now gets the 1.6.1 result.
JSON annotations, parameter lists and brand scopes use the same read.
