`capnp/build-message` raises "out of range" for a `:u16` value outside 0 to 65535, a `:u32` value outside 0 to 4294967295, and an offset that is not a 32-bit integer.
Before, these values were cut to the field width or converted with undefined behavior, so 4294967295 was stored as 2147483648 on x86-64.
The capability id, method id, word counts, question id and port arguments of `capnp/rpc-call`, `capnp/rpc-stream-send`, `capnp/rpc-answered?`, `capnp/rpc-failed?`, `capnp/rpc-answer`, `capnp/rpc-finish`, `capnp/rpc-answer-cap`, `capnp/rpc-listen-tcp` and `capnp/rpc-dial-tcp` raise "out of range" in the same way instead of wrapping.
`capnp/list-get-text` raises an error for a text longer than Janet's string limit, as `capnp/get-text` does.
