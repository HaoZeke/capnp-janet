Primitive list readers such as `capnp_list_get_u64` are inline in the public header.
Reading 1,000,000 u64 values with `capnp_list_get_u64` took 0.71 ms of thread CPU, and 2.58 ms on v0.3.3.
A Janet `capnp/list-get-u64` loop over those values took 90.17 ms, and 88.69 ms on v0.3.3, so it is not faster.
A static CMake archive and the Janet bundle define `capnp_list_get_u64` and the other list readers as functions.
