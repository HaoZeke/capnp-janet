Loading a schema finds the pending groups scoped to a struct through an index by scope id.
It no longer scans every loaded struct for them.
A request with 25000 structs that share 1 id after 25000 groups loads in 0.036 s, where it took 3.3 s before.
`capnp` 1.6.1 loads it in 0.019 s.
