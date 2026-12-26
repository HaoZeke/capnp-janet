A segment opened for the object and its 1-word pad adds its capacity.
The double-far object segment and the pad segment leave the next-size sum unchanged.
The sum stops at CAPNP_BUILDER_MAX_SEGMENT_WORDS, which is 2^29 - 1.
