A restorer passed to `capnp/rpc-restore` that throws no longer forces a garbage collection inside `capnp/rpc-handle`.
That collection could free the connection and other values a host held in C while the reply was still being written.
