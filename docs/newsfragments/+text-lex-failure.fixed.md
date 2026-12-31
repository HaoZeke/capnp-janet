`capnp-eval encode`, `convert text:*` and `decode` now fail on input that the Cap'n Proto lexer rejects, as `capnp` 1.6.1 does.
A token inside 64 levels of parentheses or brackets makes the lexer fail.
An example: a field name inside 64 nested `(child = ` groups with an empty last value.
That case used to write 512 bytes of partial output.
capnp-eval now writes nothing and exits 1.
It prints `capnp/serialize-text.c++:107: failed: Failed to read input.`
Unbalanced parentheses, an unclosed string and blank input get the same message.
