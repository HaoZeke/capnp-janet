When the schema request from `capnp compile` fails to load, `capnp-eval` now prints why.
The message is the description `SchemaLoader` of `capnp` 1.6.1 gives for the same request.
Before, `eval` printed `capnp compile failed`, and `convert`, `decode` and `encode` printed nothing.
A compile that fails now prints `capnp compile failed` once instead of twice in `eval`.
