`capnpc-janet` writes a `Float32` constant as the exact value of the 32-bit float.
`const k :Float32 = 0.1` now gives 0.10000000149011612, the value `capnp eval` 1.6.1 prints and `capnp/get-f32` reads.
Before, the plugin wrote 9 digits, and Janet read 0.100000001 as a different double.
