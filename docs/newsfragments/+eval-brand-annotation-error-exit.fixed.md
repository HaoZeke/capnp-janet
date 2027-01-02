`capnp-eval` now also exits 1 when the error is in a type that a generic brand of a reached node binds.
With JSON input or output, an error in the type of an annotation on a reached node, field or enumerant exits 1 too, as `capnp` 1.6.1 does.
