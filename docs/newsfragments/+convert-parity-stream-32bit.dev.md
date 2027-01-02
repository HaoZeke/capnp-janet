The `convert_parity` test passes on 32-bit builds.
Its stream case with an unread 2^29-word segment needs a 4 GiB allocation, so a 32-bit `capnp-eval` now compares with `capnp` under a 1 GiB address space, where both end the run with no output.
