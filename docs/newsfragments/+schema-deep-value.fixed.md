`capnp-eval` now encodes and evaluates a schema whose field default, const value or annotation value nests past the reader limit of 64, as `capnp` 1.6.1 does with the schema it compiles.
It used to fail with `capnp-eval: capnp compile failed` and status 1.
A loaded default or const reads in full, and each text and JSON encoder still stops at its own depth limit.
`capnp_dyn_init` and `capnp_dyn_init_ex` still refuse such a request with `nestingLimit > 0`, as 1.6.1 `SchemaLoader` does over a request read with the default `ReaderOptions`.
