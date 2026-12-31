`capnp-eval convert` accepts `canonical` input that `capnp convert` 1.6.1 accepts, such as an empty list whose offset runs past the segment end.
It checks that input with `capnp_message_is_canonical` instead of canonicalizing it again.
