The text and JSON encoders return `CAPNP_ERR_ALLOC` when an output buffer cannot grow.
Before, they returned `CAPNP_ERR_KIND`.
