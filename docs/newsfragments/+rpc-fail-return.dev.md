capnp/rpc-fail returns true from the handler and from the restorer.
It returns false outside those calls and changes nothing.
The fill function passed to capnp/rpc-call returns false when it runs outside those calls.
capnp_rpc_fail during a restorer call answers with that exception when the callback returns a null server.
A returned server leaves that exception unsent.
