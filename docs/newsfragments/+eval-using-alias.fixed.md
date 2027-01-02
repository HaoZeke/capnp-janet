`capnp-eval eval` follows `using` aliases in a path, as `capnp eval` 1.6.1 does.
With `using L = import "lib.capnp";`, the paths `L.Lib.v` and `L.libConst` print the values from `lib.capnp`.
Aliases of local nodes work the same way.
So do aliases nested in a struct and aliases declared in an imported file.
Before, such a path printed `'L' is not defined.`
A `using` inside a comment or a string no longer counts as a declaration.
