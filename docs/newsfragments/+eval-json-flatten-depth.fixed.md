`capnp-eval convert` decodes a JSON input whose `$Json.flatten` fields build a message deeper than the input is long, such as a flattened `Wrap(T)` chain, as `capnp` 1.6.1 does.
Before, it printed the nesting error block after a partial message.
