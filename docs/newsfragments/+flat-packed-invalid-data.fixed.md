`capnp-eval` now prints an error line for flat-packed input that it cannot unpack, where it used to exit with status 1 and print nothing after the format warning.
Invalid packed data prints the 1.6.1 `capnp/serialize-packed.c++` line of the check that fails, such as `capnp/serialize-packed.c++:489: failed: expected end - ptr >= count [5 >= 6]; invalid packed data`.
Packed data that unpacks to fewer words than its segment table needs prints `kj/io.c++:118: failed: expected result.size() > 0 [0 > 0]; Premature EOF`.
