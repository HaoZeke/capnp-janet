`capnp-eval encode`, `decode` and `convert` now read a root type through `using` aliases, imports included, as `capnp` 1.6.1 does.
A name such as `LL` for `using LL = import "lib.capnp".Lib` names `Lib`.
A const, enum or file as the root type prints `Type is not a struct.` in place of `unknown type`.
A name path with a missing member prints `'<scope>' has no member named '<name>'` and its byte span.
