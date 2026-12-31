A field default or a const nested past 60 levels now reads in full.
1.6.1 reads a loaded default or const with no nesting limit.
`capnp-eval` used to print 0 for the fields below that depth, with status 0.
Each text and JSON encoder still stops at its own depth limit.
