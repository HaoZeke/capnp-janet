The text decoder (`capnp_dyn_decode_text`, `capnp-eval encode`) reads a backtick line such as `` `line one `` as a string literal that ends in a newline, and joins it with adjacent string literals, as `capnp encode` 1.6.1 does.
Before, such input was rejected.
