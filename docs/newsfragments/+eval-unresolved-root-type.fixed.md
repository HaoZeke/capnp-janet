`capnp-eval` now exits 1 for a root type behind an import alias when the import does not compile even without the statements with an error.
A conversion between binary formats exited 0 there, where `capnp` 1.6.1 exits 1.
