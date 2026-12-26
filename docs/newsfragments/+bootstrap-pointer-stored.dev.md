The reference says capnp_rpc_free leaves the bootstrap server pointer stored.
The caller keeps that pointer alive when 0 exports are in use.
capnp_rpc_init clears the stored pointer.
