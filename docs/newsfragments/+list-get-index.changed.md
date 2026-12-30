`capnp/list-get-<kind>` reads an index that is an integral number in range without a call into Janet, and passes any other value to the checked getter, so the panic is unchanged.
A loop of `capnp/list-get-u64` over 262144 elements took 16.4 ms of CPU time against 17.5 ms in 0.3.4.
