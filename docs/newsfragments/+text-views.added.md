`capnp/text-view`, `capnp/data-view`, and `capnp/list-text-view` borrow segment bytes while the message is reachable.
The pointer methods `:text-view`, `:data-view`, and `:text-view-at` call them.
`capnp/text-view` of a 1,000,000-byte text took 225 ns of thread CPU, and `capnp/get-text` of that text took 1.07 ms on v0.3.3.
`capnp/data-view` of 1,000,000 bytes took 213 ns, and `capnp/get-data` took 1.07 ms on v0.3.3.
A view stays readable if the aliased buffer grows.
`capnp/get-text` and `capnp/get-data` still return an owned string.
They still read a message from `capnp/message-view-buffer` after that buffer grows.
