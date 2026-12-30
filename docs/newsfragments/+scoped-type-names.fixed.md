A type name or an eval path that names a top-level struct or enum resolves to it when a nested type has the same short name, as in `capnp eval` and `capnp convert`.
Before, `S.x` printed the default of a nested `H.S`, and `capnp-eval convert text:json file.capnp S` encoded as `H.S` and dropped the fields `H.S` lacks.
