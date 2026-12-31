`capnp_message_is_canonical` keeps its nesting on the heap, so its C stack use no longer grows with `depth_limit`.
A 20000-level message with a matching `depth_limit` now passes on a 256 KiB thread stack, where the call used to overflow the stack.
