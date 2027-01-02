`capnp/get-u8`, `capnp/get-i8`, `capnp/get-u16` and `capnp/get-i16`, and the matching `capnp/list-get-field-*` calls, raise "default out of range" for a schema default outside the field type.
Before, the default was cut to 8 or 16 bits, so a `capnp/get-u8` default of 256 acted as 0 and -1 as 255.
