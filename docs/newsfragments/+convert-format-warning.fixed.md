`capnp-eval convert` and `decode` print the `*** WARNING ***` block of `capnp` 1.6.1 when the input looks like another format or another type.
One case is binary input whose root pointer looks implausible but which reads as flat.
Another is flat input with 1 root struct section larger than in the root type and the other smaller.
The block names the guessed format, as in 1.6.1.
`--quiet` suppresses it.
