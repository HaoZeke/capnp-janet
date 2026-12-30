1 JSON handler walk reads 32768 type bindings and then stops.
JSON encode and decode of `Grow(T)` with a field of type `Grow(Box(T))` return `CAPNP_ERR_KIND`, and the error text starts with "too many generic type bindings for JSON".
