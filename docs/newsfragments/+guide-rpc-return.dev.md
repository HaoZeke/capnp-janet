The usage guide says nil or 0 answers a call.
Every Janet type other than number answers the call.
(int/s64 1) and (int/u64 1) answer the call.
A Janet number other than 0 makes the dispatch return -1.
With no earlier capnp/rpc-fail, the exception reason is method failed.
0 after capnp/rpc-fail answers the call.
nil after capnp/rpc-fail from the handler answers the call.
The restorer still sends its exception when it returns nil.
A later use of the fill struct panics with capnp/builder: value is no longer valid.
The results slot closes when the handler returns.
A later use of that slot panics with the same string.
A struct allocated from that slot panics with the same string.
