Schema load checks the brand of each struct, enum and interface type.
This covers field, const and annotation types, and method param and result brands.
A text, list or capability pointer where a brand belongs fails with the 1.6.1 non-struct pointer error.
A method brand that binds a type of another kind or a non-pointer type also fails.
Cap'n Proto 1.6.1 fails these loads, and they used to load.
