`capnp_unpack` returns `CAPNP_ERR_ALLOC` when its output buffer would pass `SIZE_MAX`.
Before, on 32-bit targets, doubling a buffer of 2 GiB or more wrapped its size, and the unpacked words were written past the new buffer.
