JSON encode fails on a list or Data array of 178956970 or more values, as `capnp` 1.6.1 does.
1.6.1 builds the JSON value as a message first, with 3 words per array value in 1 segment.
For more than 178956970 values, `capnp-eval convert` prints `capnp/layout.c++:1234: failed: total size of struct list is larger than max segment size`.
For exactly 178956970 values, the values and the list tag fill a segment and leave no word for the landing pad, and `capnp-eval convert` prints `capnp/layout.c++:505: failed: requested object size exceeds maximum segment size`.
A list of 536870911 zero-size structs used to run past a 60 second limit and write 536870911 values.
