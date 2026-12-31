The builder refuses an allocation whose byte count passes `SIZE_MAX` on 32-bit targets.
Before, a segment appended to the shared block of a malloc mode builder could wrap the block size and write past the block.
A `max_seg_words` above `CAPNP_BUILDER_MAX_SEGMENT_WORDS` now acts as that limit, the largest segment the wire format carries.
