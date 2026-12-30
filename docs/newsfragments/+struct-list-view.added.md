`capnp_view.h` adds a struct-list reader view: `capnp_struct_list_view_open` checks a list once, and the inline `capnp_struct_list_view_get_*` getters check only the index, the field offset, and that the message was not freed or parsed again.
Each getter returns the value `capnp_list_get_struct` and `capnp_get_*` return for that element, and the default past the end, outside the data section, or on a stale view.
Reading 1 field from each of 16384 structs of 1 data word through the view, parse to free, took 18.9 us of CPU time.
The inline `capnp_list_getp` and `capnp_get_u64` took 49.7 us, and 0.3.4 took 97.8 us.
A view of an earlier parse is refused also when the new buffer has the same address and size.
`capnp_struct_list_view_open` does not write to the message, so threads can open views on one message without a lock, and on a message in read-only memory.
