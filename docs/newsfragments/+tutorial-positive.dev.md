The tutorial says a reverse field order matches the schema-order canonical bytes.
janet -c after import capnp panics and writes no image.
capnp_janet_lookup_into on the table that load-image keeps binds the unmarshalled call.
That table starts as the :value entry of load-image-dict.
unmarshal of load-image-dict reads the current :value entry.
capnp_janet_lookup_into on the load-image-dict binding stores each cfunction on the binding and leaves the :value table unchanged.
