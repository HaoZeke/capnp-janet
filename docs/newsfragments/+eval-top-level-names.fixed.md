`capnp-eval` looks up the first name of an `eval` expression or of a root type for `encode`, `decode` and `convert` among the schema file's top-level declarations, as `capnp` 1.6.1 does.
A bare `k` no longer finds a nested `Holder.k`, and a bare `S` no longer finds a nested or imported `S`.
The error names the missing name, as in `'k' is not defined.` and `Not defined: Inner`.
A name brought in by `using` passes this check, but `eval`, `encode`, `decode` and `convert` do not follow the alias yet, where `capnp` 1.6.1 does.
