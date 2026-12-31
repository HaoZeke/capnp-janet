`capnpc-janet` writes a client and a server helper for each interface, as `capnpc-c++` 1.6.1 writes `Client` and `Server` classes.
`(I-call conn cap-id :m fill)` sends a call to method `m` with its interface id, ordinal and parameter sizes.
`(I-server impl)` returns an `rpc-serve` handler.
The handler calls the function for `:m` in `impl` with the parameters and a result struct of the method's size.
It covers every superclass.
An unknown interface, an unknown method or a method missing from `impl` fails with the 1.6.1 `Unimplemented` text.
A generic method gets `I-m-parameters`, and a generic interface gets `I-generic` and `I-parameters`.
