`capnp_builder_orphan_truncate` and `capnp_builder_orphan_truncate_text` resize a list or text orphan, as `Orphan::truncate` does in Cap'n Proto C++ 1.6.1.
A list that ends its segment shrinks or grows in place.
Otherwise it moves to a new allocation, with the same bytes C++ 1.6.1 writes.
When an allocation fails during that move, the call returns `CAPNP_ERR_ALLOC` and the orphan keeps the old list.
