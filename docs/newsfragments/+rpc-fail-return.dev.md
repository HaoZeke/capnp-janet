capnp/rpc-fail returns true from the handler and from the restorer.
It returns false outside those calls and changes nothing.
capnp/rpc-fail returns false from the fill function passed to capnp/rpc-call when that fill runs outside the handler and the restorer.
capnp/rpc-fail returns true when that fill runs inside the handler or the restorer.
The Janet return value of that fill function is discarded.
rpc_fill_cb returns 0 when the Janet call succeeds.
capnp_rpc_fail during a restorer call answers with that exception when the callback returns a null server.
A returned server leaves that exception unsent.
