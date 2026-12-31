`capnp-eval eval` prints the `capnp` 1.6.1 message when an expression path fails.
Examples are `nums[010]: 'nums[8]' is out-of-bounds.`, `nums[-1]: invalid syntax`, `Holder.Inner: 'Inner' cannot be evaluated.` and `Holder.zz: 'Holder' has no member 'zz'.`.
A union member that is not set prints the 1.6.1 line `capnp/dynamic.c++:141: failed: expected isSetInUnion(field); ...`.
The path walk follows 1.6.1, so a bare name no longer matches a declaration nested in a struct.
It used to print `could not evaluate EXPR`.
