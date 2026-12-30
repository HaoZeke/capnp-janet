`capnp_get_u8` to `capnp_get_bool`, `capnp_list_get_struct`, `capnp_list_getp` and `capnp_builder_set_u8` to `capnp_builder_set_bool` are inline in the public headers for the common case, as the primitive list readers already were.
Every other case calls the exported symbol, which keeps its body, so results, error codes, written bytes and the poisoned-message flag are unchanged.
Only a call uses the inline body, and the name without a call is the exported function.
Reading 1 field from each of 16384 structs of 1 data word through `capnp_list_getp` and `capnp_get_u64`, parse to free, took 49.7 us of CPU time.
0.3.4 took 97.8 us and Cap'n Proto C++ 1.4.0 took 62.6 us.
Building and serializing that list took 73.9 us against 95.3 us in 0.3.4.
Cap'n Proto C++ 1.4.0 took 94.1 us in the same process, and 53.1 us against 74.4 us for this release when the process loads no input files.
Code compiled against the older headers keeps calling the exported symbols.
