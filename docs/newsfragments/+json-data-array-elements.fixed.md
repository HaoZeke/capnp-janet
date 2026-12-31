The JSON decoder (`capnp_dyn_decode_json`, `capnp-eval convert json:...`) writes byte 0 for an element of a Data byte array that is not a number, such as `{"data": ["a", 7]}`, as `capnp convert` 1.6.1 and 1.4.0 do.
Before, the message was rejected with "bad value for field data".
A number outside 0 to 255, or with a fraction, is still rejected.
