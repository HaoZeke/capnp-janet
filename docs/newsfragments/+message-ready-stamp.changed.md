After a parse, the high 32 bits of `capnp_message_t.ready` hold a stamp, and only the low 32 bits keep the value `capnp_message_init` stores.
A stamp repeats only after 2^20 blocks of 4096 stamps, which 2^20 threads that each parse once also use up.
`capnp_message_init` and `capnp_message_free` store the same values as before.
