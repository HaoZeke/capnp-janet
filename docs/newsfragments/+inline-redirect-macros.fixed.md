`capnp_list_get_u8` and the other primitive list readers in `capnp_message.h` redirect to their inline bodies through function-like macros.
Taking the address of one, or calling it in parentheses, gives the exported function again, with the same address in every file, and a struct member with the same name compiles.
