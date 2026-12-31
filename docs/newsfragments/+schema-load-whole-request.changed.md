`capnp_dyn_init` fails with `CAPNP_ERR_SCHEMA` when any node of the request fails a Cap'n Proto 1.6.1 `SchemaLoader` check, as 1.6.1 does.
It used to leave that node out and load the rest.
The new `capnp_dyn_init_ex` also returns the 1.6.1 exception description.
