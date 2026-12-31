Schema load compares 2 nodes that share an id and kind, as the Cap'n Proto 1.6.1 SchemaLoader does.
A changed field type, default value, offset, discriminant or method fails the load with the 1.6.1 text.
Otherwise the load keeps the newer node: the one with more fields, enumerants, methods, superclasses or parameters.
Before, the load kept the last struct and the first enum and interface.
