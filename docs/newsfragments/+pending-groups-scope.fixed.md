A schema request with many group nodes listed before their struct loads faster.
Before, its load time grew with the number of groups times the number of structs.
A request with 25000 group nodes followed by 25000 structs that share 1 id loads in 0.036 s, where it took 3.3 s before.
`capnp` 1.6.1 loads it in 0.019 s.
