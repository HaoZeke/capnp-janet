`capnpc-janet` writes every annotation in the schema, as `capnpc-c++` 1.6.1 exposes them through `Schema::getProto`.
A struct, list or AnyPointer annotation value is now the root of a message.
A `Float32`, `Float64` or `Data` annotation value is now the value itself.
Before, those values were nil.
The file, enums, enumerants, interfaces, methods, constants and annotation declarations get `<name>-annotations` lists, such as `file-annotations` and `E-a-annotations`.
Each annotation declaration `t` gets `t-annotation` with its `:id`, value `:type` and `:targets`.
A `Data` constant is now written with byte escapes and keeps the same bytes.
