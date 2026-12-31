`capnp-eval` counts the words of a flat-packed input in 64 bits, as it counts stream segment sizes.
The result is the same on every input, because a count that wrapped on 32-bit targets also ended in a rejection.
