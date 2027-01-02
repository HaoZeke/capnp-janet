The generated `I-call` helper takes an optional `capnp/rpc-stream` after `fill`.
With a stream, a method marked `:streaming true` goes through `capnp/rpc-stream-send`, as a `capnpc-c++` client sends it with `StreamingRequest`.
Without a stream, the same method goes through `capnp/rpc-call` as before.
A stream given for a method without `:streaming true` panics.
