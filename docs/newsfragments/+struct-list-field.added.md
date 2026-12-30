`capnp/list-get-field-<kind>` reads one data field of a struct-list element, and `capnp/struct-list-set-<kind>` writes one, for bool, i8, u8, i16, u16, i32, u32, i64, u64, f32 and f64.
Each call gives the value or bytes and the checks of `capnp/get-<kind>` on `capnp/list-getp`, or `capnp/set-<kind>` on `capnp/struct-list-at`, without a pointer value per element.
Summing field 0 of a 16384-element `List(Item)` took 1.10 ms of CPU time against 3.10 ms for the two-call form in 0.3.4, and filling it took 2.00 ms against 3.95 ms.
