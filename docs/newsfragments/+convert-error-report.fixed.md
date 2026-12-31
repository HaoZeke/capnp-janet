`capnp-eval encode`, `decode` and `convert` print the `*** ERROR CONVERTING PREVIOUS MESSAGE ***` block after a message with a recoverable error, as `capnp` 1.6.1 does.
The block gives the kj description and code location, such as `6-9: Integer value out of range.` at `(capnp text input):1` for `(u8 = 256)`.
Before, the run failed with no message.
A stream that ends inside a message now prints `premature EOF`.
