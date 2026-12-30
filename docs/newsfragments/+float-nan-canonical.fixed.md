`capnp/get-f32`, `capnp/get-f64`, `capnp/list-get-f32`, `capnp/list-get-f64`, the matching methods and generated getters return Janet's NaN for every NaN read from a message.
Before, a NaN with a payload, such as a field holding -1.75 read with the default -2.25, reached Janet as a tagged value and could crash the interpreter.
The C library returns the same bits as before, and the wire bytes are unchanged.
