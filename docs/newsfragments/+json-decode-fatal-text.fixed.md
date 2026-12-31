`capnp-eval convert` prints the `capnp` 1.6.1 code location and description when JSON input fails to parse or gives a field a value of the wrong JSON type.
Examples are `capnp/compat/json.c++:478: failed: Expected text value` and `capnp/compat/json.c++:566: failed: expected current == expected [} == "]; Unexpected input in JSON message.`.
It used to print `bad value for field` or a `json:` parse message.
The library's own error text for these inputs stays the same.
