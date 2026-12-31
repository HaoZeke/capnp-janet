`capnp-eval` now exits 1 when the requested name loads a node with an error in an imported file.
It prints the compiler error first, as `capnp` 1.6.1 does.
This covers a const with a type mismatch and a struct field with an unknown type.
