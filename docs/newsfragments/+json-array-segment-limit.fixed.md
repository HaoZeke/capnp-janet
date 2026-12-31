JSON encode stops at a list or Data array of more than 178956970 values, as `capnp` 1.6.1 does.
1.6.1 builds the JSON value as a message first, and that array needs more than the 536870910 words of 1 segment.
`capnp-eval convert` prints `capnp/layout.c++:1234: failed: total size of struct list is larger than max segment size`.
A list of 536870911 zero-size structs used to run past a 60 second limit and write 536870911 values.
