capnp_rpc_fail returns 0 during a dispatch and during a restorer call when 3 conditions hold.
The reason is non-null.
The type is in 0 through 65535.
The copy succeeds.
Outside a dispatch and outside a restorer the return is -1.
A null reason returns -1.
A type outside that range returns -1.
A failed copy returns -1.
A 0 return from capnp_rpc_fail_owned stores the caller buffer.
That stored buffer is freed later.
A -1 return frees a non-null buffer before the call returns.
A -1 return leaves an earlier recorded exception in place.
