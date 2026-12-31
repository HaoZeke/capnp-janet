Schema load spends the traversal limit on every list a node reaches, as the Cap'n Proto 1.6.1 copy of that node does.
A list of bits, bytes, wider integers or pointers that the loader did not read was left out of that count.
128 structs that each held 1 annotation with the same 65536-word Data value all loaded.
1.6.1 fails the 128th struct on the traversal limit, and so does the library now.
