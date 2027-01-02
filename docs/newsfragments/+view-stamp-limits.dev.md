The reference manual states when a struct-list view of an earlier parse can still read as live.
A stamp repeats after 2^32 stamps.
A compiler other than MSVC, GCC and clang that has no C11 atomics can give 2 threads the same stamps.
A segment table that the caller filled gets no stamp.
The manual also states that ownership compares only the low 32 bits of `ready`.
