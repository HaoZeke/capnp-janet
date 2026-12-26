`capnp/list-bytes` reads or writes a whole primitive list as one buffer of raw little-endian values.
A `:bool` write takes an element count, because 1 byte holds 8 elements.
`capnp/text-view` and `capnp/data-view` borrow the segment bytes while the message is reachable.
A view of an aliased buffer stores an offset into that buffer, so growth of the buffer keeps the view readable.
`capnp/get-text` and `capnp/get-data` still return an owned string.
A message view retargets its segment pointers when the aliased buffer moves, so those copies stay readable.
Primitive list readers are inline in the public header.
