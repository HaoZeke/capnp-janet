`capnp-eval convert` from `flat-packed` input that unpacks to 2^29 words or more now prints `capnp/arena.c++:70: failed: segment is too large; size = <words>`, as `capnp` 1.6.1 does.
It fails before it allocates the segment.
Before, it exited 1 with nothing on stderr.
`flat` and `canonical` input of that size gets the same message.
