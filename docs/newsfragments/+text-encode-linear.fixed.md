Text encoding takes time linear in the output size at any nesting depth.
In a release build, `capnp-eval decode --short` on a chain of 300000 structs takes 0.5 s, where it took 47.3 s before.
The text is byte for byte the same.
