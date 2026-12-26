`capnp/list-bytes` reads or writes a primitive list as 1 buffer of raw little-endian values.
A `:bool` write takes an element count, because 1 byte holds 8 elements.
`capnp/text-view` and `capnp/data-view` borrow the segment bytes while the message is reachable.
A view stays readable if the aliased buffer grows.
`capnp/get-text` and `capnp/get-data` still return an owned string.
A later `capnp/get-text` or `capnp/get-data` still reads the message after the buffer grows.
Primitive list readers are inline in the public header.
