`capnp_read_frame` refuses a frame larger than its buffer on 32-bit targets too.
Before, a segment size of 2^29 words or more wrapped the byte count, so the frame passed the size check.
