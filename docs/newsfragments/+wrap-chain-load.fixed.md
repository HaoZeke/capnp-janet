Schemas with deep generic chains such as `Wrap(Wrap(...(T)))` now load, flattened or plain, as they do in Cap'n Proto 1.6.1.
Before, a flattened chain of 128 and a plain chain of 15 failed with `nestingLimit > 0`.
Loading such a chain takes time linear in its length.
A cyclic brand still fails to load.
Padding a request with Data or Text does not raise the work a load may do.
