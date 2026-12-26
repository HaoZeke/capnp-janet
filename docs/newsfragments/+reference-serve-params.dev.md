capnp/rpc-serve passes a copy of the call parameters, and that copy may be kept.
The results slot closes when the handler returns.
A later use of that slot panics with capnp/builder: value is no longer valid.
A struct allocated from that slot panics with the same string.
