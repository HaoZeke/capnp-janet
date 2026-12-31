`capnp-eval`, `capnpc-janet` and `dump-request` stop with exit status 1 when the standard input buffer cannot double within `size_t`.
Before, the size wrapped on 32-bit targets whose allocator grants a 2 GiB block, and glibc and musl refuse such a block, so the result is the same on those systems.
`capnpc-janet` and `dump-request` read standard input in blocks that double in size, as `capnp-eval` does, instead of 4096 bytes per call.
A new `read_guard` test reaches the limit with a preloaded allocator that grants large blocks without memory.
