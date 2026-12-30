Flattened JSON names are keyed by the struct id and the brand.
A repeated ordinary name is rejected, 2 union arms may share 1 name, and a flattened list or a flattened `Json.Value` is rejected.
A cycle reports "cyclic JSON flattening detected" and writes 0 bytes.
Field names, prefixes, discriminator tags, enumerants, and type-parameter names are stored in full.
