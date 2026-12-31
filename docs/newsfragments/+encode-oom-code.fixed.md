A JSON or text encode now returns `CAPNP_ERR_ALLOC` when memory runs out.
This covers the read of the type name and the gather of the JSON fields.
Those failures used to return `CAPNP_ERR_KIND`, the code for a wrong type.
