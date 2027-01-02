`capnp-eval` loads a schema whose compiled request passes 8 Mi words, such as a pair fan-out of 19 generic levels.
It reads the request from `capnp compile` with the 1 Gi word limit that `capnpc-c++` uses.
Each `capnp_dyn_t` call now starts from the whole 8 Mi word limit instead of the part the load left.
A schema that 1.6.1 `SchemaLoader` loads under that limit therefore also converts.
