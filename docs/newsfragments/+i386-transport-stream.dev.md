The 32-bit test runner now runs the size tests, with address randomization off where the system allows it, and the transport tests.
It also reads a stream message whose segment sizes wrap a 32-bit `size_t`.
