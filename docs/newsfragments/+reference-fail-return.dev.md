capnp_rpc_fail returns 0 during a dispatch and during a restorer call when the reason is non-null, the type is in 0 through 65535, and the copy succeeds.
It returns -1 outside those calls, when the reason is null, when the type is outside that range, or when the copy fails.
capnp_rpc_fail_owned keeps the caller buffer and does not copy it.
