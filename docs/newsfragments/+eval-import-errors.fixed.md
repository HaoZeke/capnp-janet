`capnp-eval` now resolves names in an imported file that has a compile error elsewhere.
A failed import inside that file has the same effect.
`capnp` 1.6.1 only loads the nodes a path or root type names, so the other names still resolve there.
A name that the error removes fails as not defined, as in 1.6.1.
