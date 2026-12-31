`capnp-eval` no longer crashes on a message with a cycle.
It lifts the nesting limit as `capnp` does, and `capnp` 1.6.1 ends with signal 11 on such a message.
`capnp-eval` now prints the nesting error block and exits 1.
A message without a cycle decodes as `capnp` 1.6.1 decodes it, independent of `ulimit -s`, and the tests check 4000 and 50000 levels.
