Text encoding reserves the least output a list can produce before it walks the list.
A list too long for the memory limit now fails at once with an allocation error, as `capnp` 1.6.1 does.
Under a 3 GiB address space, `capnp-eval convert binary:text` on a list of 2^29 - 1 zero-size structs ends in 0.007 s, where it took 12.7 s before.
The output and the error are the same as before.
