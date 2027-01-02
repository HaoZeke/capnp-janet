An enum node with millions of zero-size enumerants no longer allocates a value table of that size.
The loader now sizes the table after the first 2 enumerants pass their checks.
2 zero-size enumerants share the empty name, so 1.6.1 and this library reject the node at the second.
