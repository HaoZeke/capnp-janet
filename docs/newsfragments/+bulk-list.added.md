`capnp/list-bytes` reads or writes a primitive list as 1 buffer of raw little-endian values.
A `:bool` write takes an element count, because 1 byte stores 8 elements.
Reading 1,000,000 u64 values with it took 0.84 ms of thread CPU, and a `capnp/list-get-u64` loop on v0.3.3 took 88.69 ms.
`capnp_builder_set_list_bytes` is the C write.
Writing 1,000,000 u64 values with it took 1.12 ms, and `capnp_builder_set_list_u64` took 1.86 ms on v0.3.3 and on this release.
