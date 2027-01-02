Loading a schema looks up the group of each `$Json.discriminator` group field through an id index instead of a scan of every loaded struct.
A request with 40000 such fields that name missing groups loads in 0.14 s, where it took 4.7 s before, against 2.9 s for `capnp` 1.6.1.
