`capnp/list-bytes` reads or writes a whole primitive list as one buffer of raw little-endian values.
`capnp/text-view` and `capnp/data-view` borrow the segment bytes while the message is reachable.
`capnp/get-text` and `capnp/get-data` still return an owned string.
Primitive list readers are inline in the public header.
