Schema load rejects a field or annotation type that points to a text or a list.
It also rejects a field default or list element type like that.
Superclass brands get the same list element check.
Cap'n Proto 1.6.1 fails these loads with its non-struct pointer error, and they used to load.
