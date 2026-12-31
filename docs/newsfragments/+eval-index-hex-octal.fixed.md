`capnp-eval eval` reads a list index written in `0x` hex or with a leading 0 in octal, as the `capnp` 1.6.1 lexer does.
`nums[0x1]` gives element 1, `nums[010]` reads index 8, and `nums[08]` fails.
