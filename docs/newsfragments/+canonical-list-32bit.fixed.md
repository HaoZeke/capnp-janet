Canonicalizing a primitive list of 2^32 bits or more copies every element on 32-bit targets.
Before, the bit count wrapped, and a `List(UInt64)` of 2^26 elements came out as an empty list body.
