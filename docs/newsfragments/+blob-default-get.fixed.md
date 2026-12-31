A Text or Data field with a damaged schema default now fails each encode that prints the field.
Cap'n Proto 1.6.1 reads that default on every get of the field, so it fails the same way.
The error names the pointer kind that 1.6.1 found.
A non-byte list error now prints both element sizes as "(can't stringify)", as 1.6.1 does.
