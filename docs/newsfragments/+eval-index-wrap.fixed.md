`capnp-eval eval` rejects a list index from 2^32 to 2^64 - 1, such as `nums[4294967296]`, as out of bounds, as `capnp eval` 1.6.1 does.
Before, the index wrapped to 32 bits and selected an element.
An index of 2^64 or more wraps modulo 2^64, as the 1.6.1 lexer reads an integer literal.
