`capnp-eval convert` decodes an array, object, number, bool or null given for a `$Json.base64` or `$Json.hex` field as `capnp` 1.6.1 does.
An array or object prints the conversion error block and leaves empty Data.
A number, bool or null gives empty Data with no error.
