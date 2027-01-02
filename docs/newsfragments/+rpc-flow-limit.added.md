`capnp_rpc_set_flow_limit` and `capnp/rpc-set-flow-limit` set a flow limit in words, as Cap'n Proto C++ 1.6.1 `RpcSystem::setFlowLimit` does.
The vat stops reading while the Call messages of calls not yet returned exceed it.
`capnp_rpc_recv_fd` then returns the new `CAPNP_ERR_FLOW` without reading, and `capnp/rpc-recv` panics.
`capnp_rpc_flow_check` makes the same check for a caller that feeds frames to `capnp_rpc_handle`.
