JSON encoding takes time linear in the output size at any nesting depth.
In a release build, `capnp-eval convert binary:json` on a chain of 4000 structs takes 0.15 s, where it took 16.7 s before.
The JSON is byte for byte the same.
