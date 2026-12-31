A JSON number outside an integer or enum field's range now decodes to the same value on every CPU.
`capnp_dyn` and `capnp-eval` give the result `capnp` 1.6.1 gives on x86-64, where C++ leaves the conversion undefined.
On s390x, `{"i64": 9223372036854775808}` used to decode as 9223372036854775807 and `{"color": -1}` as 0.
