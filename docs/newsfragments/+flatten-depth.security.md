The type of a flattened field is read at a schema nesting limit of 512.
127 flattened `Wrap(T)` structs load, and 128 report `nestingLimit > 0` and write 0 bytes, where Cap'n Proto 1.6.1 loads them.
