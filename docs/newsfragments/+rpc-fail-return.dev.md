capnp/rpc-fail returns true from the handler and from the restorer when type is from 0 through 65535.
A negative type returns false from those calls and changes nothing.
A type above 65535 returns false from those calls and changes nothing.
It returns false outside those calls and changes nothing.
A fill passed to capnp/rpc-call can run outside the handler and the restorer.
capnp/rpc-fail returns false from that fill.
capnp/rpc-fail returns true when that fill runs inside the handler or the restorer.
The type for that true result is 0 through 65535.
A negative type returns false from that fill and changes nothing.
A type above 65535 returns false from that fill and changes nothing.
The Janet return value of that fill function is discarded.
The C fill callback returns 0 when the Janet call succeeds.
capnp_rpc_fail during a restorer call answers with that exception when the callback returns a null server.
A returned server leaves that exception unsent.
