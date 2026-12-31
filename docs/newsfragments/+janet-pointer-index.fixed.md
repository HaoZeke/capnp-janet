`capnp/get-text`, `capnp/getp` and the text field of `capnp/build-message` reject a pointer index outside 0 to 65535 with "pointer index out of range", as `capnp/get-data` does.
Before, the index was cut to 16 bits, so 65536 read slot 0 and -1 read slot 65535.
`capnp/getp` reported a negative index as "negative index" before.
