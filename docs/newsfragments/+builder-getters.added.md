A builder can read a field back and edit it in place, like a Cap'n Proto C++ 1.6.1 builder.
The new calls are `capnp_builder_get_struct`, `capnp_builder_get_struct_list`, `capnp_builder_get_list`, `capnp_builder_get_text` and `capnp_builder_get_data`.
`capnp_builder_get_u8` to `capnp_builder_get_bool` read data fields in the used words of a segment, and `capnp_builder_list_elem` finds a list element.
`capnp_builder_get_struct` moves a smaller struct to the requested size.
`capnp_builder_get_struct_list` turns a primitive, pointer or smaller struct list into the larger struct list.
Both write the bytes C++ 1.6.1 writes.
`capnp_builder_set_root` copies a message read from bytes into a builder for editing.
`capnp_builder_reader` reads a builder without serializing it, and `capnp_builder_reader_at` reads the object a builder slot names.
When an allocation fails during a move, the call returns `CAPNP_ERR_ALLOC`.
The slot then keeps the old object and all of its pointers.
