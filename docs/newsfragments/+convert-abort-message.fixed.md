`capnp-eval convert` prints a message when it ends a run at a point where `capnp` 1.6.1 throws an uncaught exception.
The message carries the 1.6.1 code location and description.
This covers an AnyPointer field sent to JSON, a capability field, and running out of memory.
It also covers a canonical copy that fails its check and canonical input that is not canonical.
Any other fatal end prints `the message cannot be converted`.
The run used to exit 1 with an empty stderr.
