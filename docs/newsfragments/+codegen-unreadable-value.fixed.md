`capnpc-janet` fails and writes no module when a value is nested past the request nesting limit, as `capnpc-c++` 1.6.1 does.
This covers constants, field defaults and annotation values.
Before, the module held an `(error ...)` form that failed on import.
A field default past the limit was dropped without a message.
The plugin now counts nesting as `capnpc-c++` does, so a value fails at the same depth in both.
