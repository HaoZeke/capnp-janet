Schema load returns `CAPNP_ERR_ALLOC` when it runs out of memory while it records a rejected node or a group placeholder, or while it copies the request.
A failed copy used to return `CAPNP_ERR_FRAMING`.
