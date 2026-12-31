On 32-bit targets, `capnp-eval` ends the run on a stream message whose segment sizes add up past `SIZE_MAX` bytes.
That is what it does with any message too large to allocate.
Before, it wrapped the total, allocated a smaller buffer, and could read far outside it.
