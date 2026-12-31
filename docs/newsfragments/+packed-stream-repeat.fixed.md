`capnp-eval convert` ends with status 1 on a packed stream whose zero or literal run reaches past the end of a message.
Such a run is left unread, so every later message starts at the same byte and decodes the same way.
`capnp` 1.6.1 writes that message and its error block without end.
`capnp-eval` writes them once and then prints `packed input did not end cleanly on a message boundary; the next message would repeat this one`.
It used to repeat them without end like `capnp`.
