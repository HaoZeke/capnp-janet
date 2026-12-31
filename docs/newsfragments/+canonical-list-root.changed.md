`capnp_canonicalize` and `capnp_canonicalize_framed` return `CAPNP_ERR_KIND` for a message whose root is a list, as `getRoot<AnyStruct>().canonicalize()` and `capnp convert binary:canonical` reject it in Cap'n Proto 1.6.1.
Before, a list root was copied like `MessageBuilder::setRoot` of an `AnyPointer`.
A non-null root at `depth_limit` 0 now returns `CAPNP_ERR_DEPTH` before its far pointers are followed, where a far pointer to a missing segment returned `CAPNP_ERR_KIND`.
