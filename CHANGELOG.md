# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).
Pre-1.0 minor releases may include breaking API changes.

<!-- towncrier release notes start -->

## [0.3.5] - 2026-12-31

[0.3.5]: https://github.com/HaoZeke/capnp-janet/tree/v0.3.5

### Added

- `capnp/list-get-field-<kind>` reads one data field of a struct-list element, and `capnp/struct-list-set-<kind>` writes one, for bool, i8, u8, i16, u16, i32, u32, i64, u64, f32 and f64.
  Each call gives the value or bytes and the checks of `capnp/get-<kind>` on `capnp/list-getp`, or `capnp/set-<kind>` on `capnp/struct-list-at`, without a pointer value per element.
  Summing field 0 of a 16384-element `List(Item)` took 1.10 ms of CPU time against 3.10 ms for the two-call form in 0.3.4, and filling it took 2.00 ms against 3.95 ms.
- `capnp_view.h` adds a struct-list reader view: `capnp_struct_list_view_open` checks a list once, and the inline `capnp_struct_list_view_get_*` getters check only the index, the field offset, and that the message was not freed or parsed again.
  Each getter returns the value `capnp_list_get_struct` and `capnp_get_*` return for that element, and the default past the end, outside the data section, or on a stale view.
  Reading 1 field from each of 16384 structs of 1 data word through the view, parse to free, took 18.9 us of CPU time.
  The inline `capnp_list_getp` and `capnp_get_u64` took 49.7 us, and 0.3.4 took 97.8 us.
  A view of an earlier parse is refused also when the new buffer has the same address and size.
  `capnp_struct_list_view_open` does not write to the message, so threads can open views on one message without a lock, and on a message in read-only memory.

### Changed

- After a parse, the high 32 bits of `capnp_message_t.ready` hold a stamp, and only the low 32 bits keep the value `capnp_message_init` stores.
  A stamp repeats only after 2^20 blocks of 4096 stamps, which 2^20 threads that each parse once also use up.
  `capnp_message_init` and `capnp_message_free` store the same values as before.
- `capnp/list-get-<kind>` reads an index that is an integral number in range without a call into Janet, and passes any other value to the checked getter, so the panic is unchanged.
  A loop of `capnp/list-get-u64` over 262144 elements took 16.4 ms of CPU time against 17.5 ms in 0.3.4.
- `capnp_get_u8` to `capnp_get_bool`, `capnp_list_get_struct`, `capnp_list_getp` and `capnp_builder_set_u8` to `capnp_builder_set_bool` are inline in the public headers for the common case, as the primitive list readers already were.
  Every other case calls the exported symbol, which keeps its body, so results, error codes, written bytes and the poisoned-message flag are unchanged.
  Only a call uses the inline body, and the name without a call is the exported function.
  Reading 1 field from each of 16384 structs of 1 data word through `capnp_list_getp` and `capnp_get_u64`, parse to free, took 49.7 us of CPU time.
  0.3.4 took 97.8 us and Cap'n Proto C++ 1.4.0 took 62.6 us.
  Building and serializing that list took 73.9 us against 95.3 us in 0.3.4.
  Cap'n Proto C++ 1.4.0 took 94.1 us in the same process, and 53.1 us against 74.4 us for this release when the process loads no input files.
  Code compiled against the older headers keeps calling the exported symbols.

### Fixed

- `capnp_dyn_eval`, `capnp_dyn_eval_ex`, `capnp_dyn_eval_struct` and `capnp-eval eval` start a path such as `c.a` at the constant `c`.
  Before, a file that declared another constant after `c` gave that constant's value, or "could not evaluate".
  A top-level constant is now chosen over a nested constant with the same short name, as in `capnp eval`. ([#11](https://github.com/HaoZeke/capnp-janet/issues/11))
- A restorer passed to `capnp/rpc-restore` that throws no longer forces a garbage collection inside `capnp/rpc-handle`.
  That collection could free the connection and other values a host held in C while the reply was still being written.
- A type name or an eval path that names a top-level struct or enum resolves to it when a nested type has the same short name, as in `capnp eval` and `capnp convert`.
  Before, `S.x` printed the default of a nested `H.S`, and `capnp-eval convert text:json file.capnp S` encoded as `H.S` and dropped the fields `H.S` lacks.
- `(native path)` with 1 argument returns the module table with every binding.
  The loader no longer runs a garbage collection that freed that table while Janet was still filling it, which hung, aborted, or corrupted the heap.
- `capnp/get-f32`, `capnp/get-f64`, `capnp/list-get-f32`, `capnp/list-get-f64`, the matching methods and generated getters return Janet's NaN for every NaN read from a message.
  Before, a NaN with a payload, such as a field holding -1.75 read with the default -2.25, reached Janet as a tagged value and could crash the interpreter.
  The C library returns the same bits as before, and the wire bytes are unchanged.
- `capnp_list_get_u8` and the other primitive list readers in `capnp_message.h` redirect to their inline bodies through function-like macros.
  Taking the address of one, or calling it in parentheses, gives the exported function again, with the same address in every file, and a struct member with the same name compiles.


## [0.3.4] - 2026-12-30

[0.3.4]: https://github.com/HaoZeke/capnp-janet/tree/v0.3.4

### Security

- 1 JSON handler walk reads 32768 type bindings and then stops.
  JSON encode and decode of `Grow(T)` with a field of type `Grow(Box(T))` return `CAPNP_ERR_KIND`, and the error text starts with "too many generic type bindings for JSON".
- 34 Hold JSON rows for a nested group follow Cap'n Proto 1.6.1.
  Kind 2 is 176 bytes and kind 3 is 80 bytes, where Cap'n Proto 1.4.0 writes 112 bytes and 48 bytes.
- 64 empty JSON objects decode, and 65 fail.
  A value inside a JSON object adds 0 levels.
- A `Json.Value` field decodes 63 nested arrays, and 64 are a parse error.
  A `Json.Value` list element decodes 62 nested arrays, and 63 are a parse error.
- A flattened group, struct, or union arm adds 0 steps to the JSON depth.
- A group must be scoped to the struct that references it.
- A struct inside a JSON union group counts as 1 step.
- A struct that stores a list of itself counts the list as 1 step and the element as 0.
  31 levels decode in text and JSON, and 32 are a parse error, as in Cap'n Proto 1.6.1.
- Schema load rejects a field or discriminant offset that wraps a 32-bit size check.
- Text parentheses and brackets stop at 64 levels even when the reader nesting limit is higher.
  64 empty parentheses decode, and depth 65 is a parse error.
  A value token inside those delimiters counts as 1 more level.
  A leaf inside 63 groups decodes, and a leaf inside 64 groups is a parse error.
- The type of a flattened field is read at a schema nesting limit of 512.
  127 flattened `Wrap(T)` structs load, and 128 report `nestingLimit > 0` and write 0 bytes, where Cap'n Proto 1.6.1 loads them.
- When a nested group grows, its size is copied onto each smaller enclosing scope.
  The copy stops at the first scope whose word counts already meet the request, or at the struct that stores the words.

### Added

- Primitive list readers such as `capnp_list_get_u64` are inline in the public header.
  Reading 1,000,000 u64 values with `capnp_list_get_u64` took 0.71 ms of thread CPU, and 2.58 ms on v0.3.3.
  A Janet `capnp/list-get-u64` loop over those values took 90.17 ms, and 88.69 ms on v0.3.3, so it is not faster.
  A static CMake archive and the Janet bundle define `capnp_list_get_u64` and the other list readers as functions.
- `capnp/list-bytes` reads or writes a primitive list as 1 buffer of raw little-endian values.
  A `:bool` write takes an element count, because 1 byte stores 8 elements.
  Reading 1,000,000 u64 values with it took 0.84 ms of thread CPU, and a `capnp/list-get-u64` loop on v0.3.3 took 88.69 ms.
  `capnp_builder_set_list_bytes` is the C write.
  Writing 1,000,000 u64 values with it took 1.12 ms, and `capnp_builder_set_list_u64` took 1.86 ms on v0.3.3 and on this release.
- `capnp/text-view`, `capnp/data-view`, and `capnp/list-text-view` borrow segment bytes while the message is reachable.
  The pointer methods `:text-view`, `:data-view`, and `:text-view-at` call them.
  `capnp/text-view` of a 1,000,000-byte text took 225 ns of thread CPU, and `capnp/get-text` of that text took 1.07 ms on v0.3.3.
  `capnp/data-view` of 1,000,000 bytes took 213 ns, and `capnp/get-data` took 1.07 ms on v0.3.3.
  A view stays readable if the aliased buffer grows.
  `capnp/get-text` and `capnp/get-data` still return an owned string.
  They still read a message from `capnp/message-view-buffer` after that buffer grows.

### Developer

- CI installs Cap'n Proto 1.4.0 and checks that version before the interop jobs.
  The byte oracles and the C++ peers use that release.
- Pushes to `develop` run the CI, prek, and big-endian workflows.
  Pull requests into `develop` run the big-endian workflow, and CI and prek run on every pull request.
  Documentation deployment stays on `main`.
- The big-endian job runs `clear_zero` and `schema_parity` under an s390x kernel.
- The guide runs the RPC how-to from Janet and C.
  The reference states the frame codes and the `capnp_rpc_fail` and `capnp/rpc-fail` returns.
  The reference and the guide state that `capnp_rpc_free` leaves the bootstrap server pointer stored, so the caller keeps that server alive.
  The tutorial covers `capnpc-janet` output and `.jimage` packs.
  The install page states that `janet --install` needs Janet 1.38 or newer, and that an installed `capnpc-janet` may need `libdir` on `LD_LIBRARY_PATH`.
  The website has a new landing page, a 404 page, discovery metadata, a citing page, light and dark badges, and tablet navigation.
  Links between chapters open the rendered pages.
- The large-files workflow audits repository history for files at or above its `1M` threshold.
- The release workflow attaches `capnp-janet-<version>.tar.gz` and its sha256 file.
  The archive is the tagged source tree.
- `CITATION.cff` records the software citation, and `llms.txt` and `llms-full.txt` repeat it.
- `cog bump` rewrites the FetchContent tag, `CITATION.cff`, the citing page, `llms.txt`, `llms-full.txt`, `codemeta.json`, and the badge endpoint message.
  `CITATION.cff` also receives the release date.

### Fixed

- Flattened JSON names are keyed by the struct id and the brand.
  A repeated ordinary name is rejected, 2 union arms may share 1 name, and a flattened list or a flattened `Json.Value` is rejected.
  A cycle reports "cyclic JSON flattening detected" and writes 0 bytes.
  Field names, prefixes, discriminator tags, enumerants, and type-parameter names are stored in full.


## [0.3.3] - 2026-12-16

[0.3.3]: https://github.com/HaoZeke/capnp-janet/tree/v0.3.3

### Developer

- The documentation adds a usage guide and an API reference. It also adds a Cap'n Proto 1.4.0 parity table and contributor notes. The programs under `examples/` are what those pages show. The test suite runs them.

### Fixed

- `capnp_canonicalize` of a struct root charges the traversal limit the way Cap'n Proto 1.4.0 `AnyStruct::canonicalize` does. The struct body, including a trailing zero data word, is unread before the children are copied, and a double-far landing pad is charged twice.
- `capnp_list_get_struct` returns `CAPNP_ERR_BOUNDS` when a composite element's pointer word sits outside the segment, before the nesting check and before that word is read. An in-range composite `capnp_list_getp` checks nesting first and returns the struct, including when that pointer word sits past the segment. On a one-word segment with one data word and one pointer word, `depth_left` 5 returns 0 and `depth_left` 0 returns `CAPNP_ERR_DEPTH`. An index past the end returns `CAPNP_ERR_BOUNDS` from both calls before the nesting check, as `List::Reader::operator[]` requires. A data or bit element whose byte sits past the segment is still returned. The later read uses the caller default. When the pointer word sits inside the segment, `capnp_list_get_struct` checks nesting before the element size. `capnp_list_get_struct` returns `CAPNP_ERR_DEPTH` when `depth_left` is already zero, including a bit list. An in-range composite `capnp_list_getp` returns `CAPNP_ERR_DEPTH` in that same case. A bit list checks nesting before the byte address. `depth_left` already zero returns `CAPNP_ERR_DEPTH`, including a list whose word is `SIZE_MAX`. With nesting left, a byte address that overflows `size_t` returns `CAPNP_ERR_BOUNDS`. A single far whose target segment is missing or has zero words returns `CAPNP_ERR_KIND` from `capnp_root`, `capnp_canonicalize`, `capnp_canonicalize_framed`, and `capnp_message_set_root_flat`. `followFars` throws `expected segment != nullptr` for that far. A double-far whose content segment is missing or has zero words returns the same code, and `followFars` throws `expected newSegment != nullptr` for that content segment. The 1.4.0 oracle classifies both texts as 2. When nesting remains, bit list element i starts at byte i/8 of the list body. The data section is one bit, so `capnp_get_bool` at offset 0 reads the low bit of that byte for either caller default. A bit list that is a field of a struct returns `CAPNP_ERR_DEPTH` at `depth_limit` 2. A pointer list of one struct in a struct field returns `CAPNP_ERR_DEPTH` at `depth_limit` 2. At `depth_limit` 4 that list's `depth_left` is 2 and the element's `depth_left` is 1. A pointer-list root at `depth_limit` 2 returns 0. The list's `depth_left` is 1 and the element's `depth_left` is 0. `capnp_canonicalize` of a struct that contains such a non-empty composite list fails the same way. A non-canonical copy of a data-only composite still succeeds. That copy returns `CAPNP_ERR_DEPTH` when the element holds a non-null struct or list pointer and the list nesting is already zero. A capability word returns 2 (`CAPNP_ERR_KIND`) from `capnp_message_set_root_flat`. Cap'n Proto 1.4.0 `setRoot` reports an invalid capability pointer. A canonical copy of a struct whose nesting is already zero returns 3 (`CAPNP_ERR_DEPTH`) when that struct holds a capability, because nesting is checked before the capability kind. Cap'n Proto 1.4.0 `AnyStruct::canonicalize` throws Message is too deeply-nested. When nesting remains, that canonical copy returns 2 (`CAPNP_ERR_KIND`). A null pointer word in the element copies. `capnp_canonicalize`, `capnp_canonicalize_framed`, and `capnp_message_set_root_flat` of any list root return `CAPNP_ERR_DEPTH` at `depth_limit` 0. That includes an out-of-bounds byte list, a truncated far text, a double-far list whose body does not fit, and a list with a negative offset. Reading those four returns `CAPNP_ERR_BOUNDS`, so `capnp_canonicalize_recover` is not called on them. An in-bounds list root still returns `CAPNP_ERR_DEPTH` from `capnp_canonicalize_recover` at that limit. Reading an in-bounds Text or Data root still succeeds. `List(Text)`, `List(Data)`, `List(List)`, and `List(AnyPointer)` use `getPointerElement`, including a composite list upgraded from a pointer list, and do not spend the struct-element level.


## [0.3.2] - 2026-12-08

[0.3.2]: https://github.com/HaoZeke/capnp-janet/tree/v0.3.2

### Breaking

- Provide, Accept, and Join are answered with an Unimplemented message that echoes the message received, matching Cap'n Proto C++ 1.4.0. The Janet functions `rpc-provide`, `rpc-send-accept`, `rpc-disembargo`, `rpc-share-vat`, and `rpc-provisions` are removed, along with `capnp_rpc_send_provide`, `capnp_rpc_send_accept`, `capnp_rpc_send_disembargo_provide`, `capnp_rpc_pending_provisions`, `capnp_rpc_embargoed_accepts`, and `capnp_rpc_set_vat`.

### Added

- A vat can restore a Cap'n Proto 0.4 named export. `capnp_rpc_set_restorer` installs a callback that receives the Bootstrap `deprecatedObjectId` as text. The callback returns a Janet function. A cfunction is rejected. The hosted server follows the same rule as `capnp_rpc_set_bootstrap`. With no restorer, a named Bootstrap is refused before the id text is read. With a restorer, a zero-length text is a failed Return. A text whose final byte differs from NUL is a failed Return. A failed read skips the callback. When the callback declines, that bootstrap is refused with the message a vat without a restorer returns. A Bootstrap with no object id uses the bootstrap capability when one is set. Otherwise the callback is asked for the empty name. With neither a bootstrap nor a restorer, that bootstrap is the refusal a vat with no public interface returns. Nil is the stock named-export refusal. A throw is a failed Return carrying the reason. So is every return of some other type. An error with no printable text uses the fixed reason "could not print error". Janet code installs the callback with `capnp/rpc-restore`.

### Developer

- Add a source schema and regen script so the schema-validate probe can be rebuilt from the recorded loader checks.
- Add towncrier news fragments, cocogitto release config, release workflows, labels and issue and PR templates.
- Drop unused Disembargo size macros and describe level-3 Unimplemented replies on the join key.
- Removed `myst-parser` from Sphinx documentation configuration and updated GitHub Actions artifact pins.
- The dynamic schema tests run under AddressSanitizer without the malloc hook.
- capnp_dyn stays incomplete in the installed headers. The library allocates it and callers only hold a pointer, so its layout is not part of the ABI.

### Fixed

- A Return that describes a capability as `thirdPartyHosted` is an import of that descriptor's `vineId`, which is how Cap'n Proto C++ reads the vine. Dropping the import sends `Release` for the vine. `senderHosted` and `receiverHosted` are unchanged.
- A composite list is charged for its tag and its claimed body before the tag is checked. With those words already spent, a later read in the same message hits the traversal limit at the same count as Cap'n Proto C++ 1.4.0.
- A flat buffer with no bytes reads as an empty message. A root pointer word of zero reads as a zero-size struct, so its fields are the defaults.
- A group is the parent struct. Reads and writes use that struct's data and pointer words and the segment that holds them. A data write past the used end stays in spare capacity and is the next object's initial content. A data write past the allocation fails. A pointer slot past the used end and inside the segment is stored. The used end moves to cover that slot only when the object's allocation covers it; a text pointer whose body ends before the slot leaves the used end short of the slot. A slot outside the segment is left unstored, while the value and a landing pad are still allocated. A data field is stored at its own width and bit offset. A group nested in a list element or in another group is that same struct. A pointer adopted from another segment is a far pointer whose landing pad sits in the object's segment. Overwriting a pointer whose lower 32 bits are a non-capability other-pointer fails with "Unknown pointer type." and the word is left unchanged. A double-far pointer whose landing pad names a segment that is not in the message fails with that segment id, and no word is cleared. Text fills a group in place on the parent. JSON builds the group as an orphan in the same message, adopts each set field, and the orphan's words remain in the message. A data field past a list element is stored into the following bytes, so a group wider than the element overwrites the next word the element allocated.
- A root text or data value reads at nesting limit zero. A root struct, or a root list that is not text or data, still fails at that limit and succeeds at one, matching Cap'n Proto C++ 1.4.0.
- An RPC method handler can collect garbage and still allocate its results. A parameter callback on a call or a stream can do the same with the struct it fills.
- Clearing a pointer zeroes the object and then the pointer word. Zeroing is bounded by the segment allocation, so a body that fits the allocation is zeroed, including words past the used length. A body larger than the allocation returns CAPNP_ERR_BOUNDS and is left in place. Disown leaves a far landing pad while the orphan lives, and capnp_builder_orphan_free zeroes it, as Cap'n Proto 1.4.0 does. Disown of a capability pointer zeroes that slot. Disown of an unknown pointer word returns an error and writes nothing. capnp_builder_disown of a single far whose landing is an unknown pointer returns 0 and zeroes the far word. capnp_builder_orphan_free returns CAPNP_ERR_KIND and the landing stays. A double far whose pad tag is an unknown pointer returns an error and writes nothing. A short pointer cycle returns 0 and zeroes the pointer words in the cycle. A cycle first seen with 65 pointer frames already on the walk returns CAPNP_ERR_DEPTH and leaves every word unchanged. A list of pointers whose elements run past the segment allocation returns an error and writes nothing. Clear, disown, overwrite, and capnp_builder_orphan_free leave each segment's used length where it was. The allocation stays, and zeroed words are left in place. An inline composite is sized from its tag, the element count times the struct size plus the tag word, for clear, disown, overwrite, capnp_builder_drop_word, and capnp_builder_set_cap. The element count in that tag is the low 29 bits of the offset field. A chain of far pointers zeroes each landing pad from the address read before the body. Disown of a double far whose pad tag is a capability returns 0 and zeroes the original slot. The landing pad stays, and capnp_builder_orphan_free returns CAPNP_ERR_KIND. Disown of a same-word double far whose second pad word is an inline composite returns 0, and capnp_builder_orphan_free zeroes both landing-pad words and leaves the composite body. Disown of a same-word double far whose second pad word is a capability zeroes the slot and returns CAPNP_ERR_KIND. Disown of a non-struct inline composite returns CAPNP_ERR_KIND and zeroes the slot. Disown of a struct whose body is larger than the allocation returns CAPNP_ERR_BOUNDS and zeroes the slot. The rest of that struct stays. A new segment is the greater of the requested word count and the running next size, with the landing pad as the first word of that allocation. Clearing a capability whose index is in the table zeroes that slot. Clearing a capability index outside the table returns an error and leaves the word in place.
- Loading a List(Void) superclass list now reads one empty body after charging the element count, so a schema with a long void list loads in constant time. The accepted and rejected inputs are unchanged.
- Schema loading marks a node loaded only after its whole check succeeds. A node Cap'n Proto C++ 1.4.0 rejects is left out with its id unset. An interface whose superclass list or superclass brand fails those checks, or names a loaded node of another kind, is left out. A missing superclass leaves the interface loaded. A missing superclass id counts as an empty interface, so a later node of another kind is a kind change. The load uses one traversal budget for a message. A far landing pad stays charged after the object bodies are given back, as Cap'n Proto C++ 1.4.0 does. An unreadable pointer keeps those words spent and leaves the node out. A list in an annotation value is counted the same way, including a void list and a zero-size composite. A zero-word object past the end of its segment is kept when Cap'n Proto C++ 1.4.0 keeps it. The struct in an annotation value is counted when the later read leaves that pointer closed. A struct list rejects a bit list and a struct pointer, and a struct rejects a list. Those messages are the Cap'n Proto C++ 1.4.0 text preceded by "no schema node loaded; ".
- Schema loading omits a struct or enum that Cap'n Proto C++ 1.4.0 `SchemaLoader` rejects when explicit ordinals go backwards, a `discriminantValue` is invalid, a default `Value` tag disagrees with the field type, parameters are present while `isGeneric` is false, a group `scopeId` is 0, or an enum `codeOrder` is repeated or out of range. The error text includes the C++ wording. Other nodes from the same request still load.
- Schema loading raises only the struct named by a group's scopeId, and only to the data and pointer counts that group has when it is loaded. A later rewrite of the group does not raise that scope again. A group field is read and written with the data and pointer counts of the struct that owns the body. A group whose scopeId names a node already loaded as a non-struct is rejected. group-write-late.bin keeps Holder.g and rejects the interface loaded after the group.
- SchemaLoader::load charges a schema node's display name once, on the checked reader. The later read of that name is on the copy. A void superclass list stays loaded through a near count of 8388597, a far count of 8388595, and a double-far count of 8388593, and the next count is rejected. A pad list stays loaded at 8388582 and is rejected at 8388583. An inherited scope list is rejected at 8388578 when it is near and at 8388576 when it is far. An annotation value is rejected at 8388590 when it is near, at 8388588 when it is far, and at 8388586 when it is double-far. A zero-size composite superclass list is rejected at 8388597 when it is near, at 8388595 when it is far, and at 8388593 when it is double-far. An inherited zero-size composite is rejected at 8388577. A far annotation whose value is a zero-size composite is rejected at 8388587.
- Streaming calls share a byte window of unacknowledged message bodies, 65536 by default, counted the way Cap'n Proto C++ counts them. A full window refuses the next send and does not Finish a call that has not been answered. `capnp/rpc-stream` takes that budget in bytes.
- The Janet module no longer registers the GC test hooks unless it is built with `CAPNP_JANET_TEST_HOOKS`.
- The schema loader follows Cap'n Proto C++ 1.4.0 on malformed struct and enum nodes. A union discriminant is checked with the 32-bit product `(discriminantOffset + 1) * 16`, so an offset that wraps still loads. A one-member union, a repeated field name, a codeOrder outside the field list, a slot offset past the struct, and a repeated enumerant name are omitted. Other nodes from the same request remain available. A field offset that wraps in that same 32-bit product still loads, and decoding it still reports `bad value`.
- `capnp-eval eval -ojson` ignores `$Json` annotations, matching `capnp eval`. `capnp-eval convert` JSON still applies them.
- `capnp-eval eval` prints a Float32 constant with the same digits as `capnp eval`. A Float32 field keeps its shorter text.
- `capnp-eval eval` writes a struct constant at the size stored for that struct, so binary, flat, and packed output agrees with `capnp eval`.


## [Unreleased]

## [0.3.1] - 2026-11-23

### Fixed

- Transport tests give only big-endian hosts the longer first read, so
  the scenario table drops its per-entry wait field.

## [0.3.0] - 2026-11-22

### Added

- `capnp_rpc_result_cap` lets a method put capabilities in its results:
  its exports as `senderHosted`, the peer's handed back as
  `receiverHosted`. `capnp_rpc_answer_cap` reads an answer's capTable
  entry as an import or an export of ours.
- `random_parity` test: seeded random `Parity` messages encoded and
  converted by `capnp` and `capnp-eval` (binary, packed, canonical, flat,
  text, JSON and random `--segment-size`), byte-compared.
- `capnp_builder_orphan_free` zeroes an orphan that will not be adopted,
  including text reachable from it, and leaves the orphan dead.
- `capnp_dyn_error` returns the text of the last decode failure.
- `capnp_u32_grow` grows a `uint32_t` capacity without wrapping.
- Janet arena builders expose root, nested-struct, struct-list, pointer, and
  typed primitive-list construction without rebuilding intermediate messages.
- Janet scalar access covers every signed/unsigned width, Float32/Float64,
  schema-default XOR, and exact `Int64`/`UInt64` values.
- `capnpc-janet` emits executable typed readers and builders for scalars,
  Text/Data, structs, primitive and struct lists, unions, groups, and interface
  metadata. Generated field names follow Janet's kebab-case convention.
- The builder can lay out segments the way C++ `MallocMessageBuilder`
  does. The entry points are internal to `capnp-eval`, so the shared
  library ABI is unchanged.
- `capnp_rpc_send_call_ex` takes a `capnp_rpc_call_t`, which can address
  a promised answer through getPointerField steps. A call pipelined on
  the capnp-C++ Adder's `self()` answer returns before that answer does.
- A `capnp_rpc_call_t` can pass capabilities in its params: this vat's
  exports as senderHosted and the peer's imports as receiverHosted.
- Tail calls: a call can ask for `sendResultsTo.yourself`, a vat keeps
  such results for a later `takeFromOtherQuestion`, and the Return arms
  rpc.c++ refuses abort the connection with its reasons.
- A Return claiming `canceled` before Finish, `acceptFromThirdParty`,
  or an unknown arm aborts the connection with the reason capnp-C++
  gives. `test_transport bad-return` checks each reason against a live
  capnp-C++ client.
- `capnp_read_frame_alloc` reads a frame of any size into a heap buffer,
  refusing more than 8388608 words as C++ RPC does.
- `capnp_rpc_fail` and `capnp_rpc_unimplemented` let a dispatch function
  choose the exception a failing method is answered with, and Janet
  handlers can call `capnp/rpc-fail`.
- `capnp_rpc_recv_fd` reads and handles one frame from a socket the way
  C++ BufferedMessageStream reads it. `capnp_link_recv` and
  `capnp/rpc-recv` use it, so an ended stream or a frame C++ refuses is
  answered with the Abort rpc.c++ sends.
- `capnp_rpc_idle` reports that no frame is waiting. After its first
  call a senderLoopback Disembargo that fails its brand check aborts at
  the next idle report, as rpc.c++ checks it from `evalLast`.

### Fixed

- A question finished before its Return stays in the table until that
  Return, as in rpc.c++. A Return for a question this vat does not
  have, or a second Return, now aborts with capnp-C++'s reason; such a
  Return used to be ignored.
- Calls and bootstraps are refused as rpc.c++ refuses them. A call to an
  export this vat lacks, an unknown target arm, `sendResultsTo.thirdParty`
  or a question id still in use aborts with capnp-C++'s reason; these
  used to be answered with an exception or served. A call pipelined on a
  missing or failed answer fails with capnp-C++'s reason, a null target
  means export 0, and a `deprecatedObjectId` bootstrap gets capnp-C++'s
  exception. Exception answers are kept until Finish, as in rpc.c++.
  `test_transport vat-diff` sends the same frames to a live capnp-C++
  server and to this vat and compares the replies.
- A Release naming no export, or more references than the export has,
  aborts with capnp-C++'s reason, and so does a Finish whose results name
  an export already released. These used to be ignored, or to drop the
  export.
- An Unimplemented reply to anything but Resolve aborts with capnp-C++'s
  reason; it used to end the connection with nothing sent. An
  Unimplemented Resolve gives back the reference its descriptor carried,
  as rpc.c++ does.
- An Abort is answered once with an Abort of the same type carrying
  `remote exception: ` and the peer's reason, as rpc.c++ sends when it
  disconnects. A reason that already has that prefix is echoed
  unchanged, and a vat that has sent its own Abort does not answer.
- A call pipelined through a bootstrap answer with any transform is
  refused with `Invalid pipeline transform.`, and one pipelined on
  results without capabilities with rpc.c++'s no-pipeline text.
- Results collected with `takeFromOtherQuestion` name their capabilities
  from the asking side: our exports come back as exports, and the
  peer's own as imports. They used to read as the peer wrote them.
- A call with `sendResultsTo.yourself` is answered `resultsSentElsewhere`
  when a `takeFromOtherQuestion` collects its results, or at `Finish`,
  as rpc.c++ sends it. It used to go out as soon as the method ran.
- A Return with `releaseParamCaps` gives back the reference each export
  in the call's params took, as rpc.c++ releases a question's
  paramExports. Those references used to stay taken.
- Results without capabilities are returned with `noFinishNeeded` and
  forgotten at once, as rpc.c++ does, so their question id is free for
  the caller to reuse. They used to wait for `Finish`.
- Finishing a question whose Return said `noFinishNeeded` sends nothing,
  as rpc.c++ skips that Finish. It used to be sent anyway.
- A call with `onlyPromisePipeline` is never returned, as rpc.c++ sends
  nothing for it; its answer stays for pipelining until `Finish`. It
  used to be returned like any other call.
- A Disembargo `senderLoopback` aborts with rpc.c++'s reason for its
  target, since every export here is local, and a `receiverLoopback`
  aborts as naming no embargo. They used to be echoed or ignored. An
  `accept`, an unknown context, or a `provide` naming no Provide aborts
  with the text rpc.c++ prints.
- A Resolve is handled as rpc.c++ handles one for a promise it never
  imported: the new capability is released when the peer hosts it, and
  a `none` descriptor or unknown arm aborts. It used to be answered
  with Unimplemented. A Resolve naming a `senderHosted` import still on
  the table aborts after that release, as does one whose new capability
  the peer hosts under the promise's own id. A new capability naming an
  import still on the table is given back with that import's last
  release.
- A Call or Disembargo whose promisedAnswer transform has an op other
  than `noop` or `getPointerField` aborts with the rpc.c++ reason, on
  any answer. The op used to be skipped.
- Finish sets `requireEarlyCancellationWorkaround` to false, as rpc.c++
  does. It used to keep the schema default of true.
- A Finish with `requireEarlyCancellationWorkaround` set for a running
  onlyPromisePipeline call releases its params capabilities at the next
  idle report, as rpc.c++ cancels it from `evalLast`.
- Actions that wait for the idle report run last in, first out, as
  `kj::evalLast` runs them.
- Each incoming message is read the way C++ PointerReader reads it. A
  pointer it refuses aborts with the rpc.c++ reason, a null body reads
  as defaults, and a refused Bootstrap object id is answered with that
  reason. These messages used to be dropped or answered.
- A list of void or of empty structs is charged to the traversal limit
  for each element it claims, so a count past the limit aborts as
  rpc.c++ does. A call with an unknown CapDescriptor arm aborts, and a
  Disembargo of an unknown context with a pointer rpc.c++ refuses aborts
  with that pointer's reason.
- A Return naming a question id with the high bit set is ignored, as
  rpc.c++ keeps those ids for calls that want no Return. It used to
  abort as naming no question.
- A Bootstrap to a vat with no bootstrap capability is answered as
  rpc.c++ answers it: a `senderPromise` that a Resolve then breaks with
  `This vat does not expose any public/bootstrap interfaces.`. A
  `senderLoopback` Disembargo to it aborts with that reason.
- Capabilities in a call's params are released as rpc.c++ releases
  them, and the call's Return says `releaseParamCaps` false. They used
  to stay imported for the life of the connection.
- A call's params capabilities are released last to first, as rpc.c++
  destroys its capability array, and a Finish releases them before the
  answer's result exports. They used to go first to last, and after.
- The JSON encoder follows every pointer under a `Json.Value`, as the
  copy in `JsonValueHandler` does, and fails on one it cannot read. A
  corrupt pointer the active member never reads used to pass, where
  `capnp convert` prints the message and exits 1.
- A union discriminant of 0xffff names no member. JSON output used to
  print the first non-union field a second time, and `capnp_dyn_which`
  named that field; it now returns `CAPNP_ERR_KIND`.
- A text float with an empty exponent, such as `1e`, `1.e` or `-1E-`,
  reads as 0 or -0 after a recoverable error, in fields, lists and a
  `Json.Value`, as `capnp` does.
- Text encoding no longer follows the pointer of an inactive union
  member, so a corrupt one there is not an error, as in `stringify.c++`.
- A JSON number with an empty exponent, such as `1e` or `2E-`, reads as
  0 after a recoverable error, as kj lexes and parses it.
- `capnp-eval convert` goes on after the text errors `capnp` recovers
  from: a list item that does not parse, a value of the wrong type, an
  unknown field and a non-struct root are dropped, and integers out of
  range are clamped. It prints the message and exits 1. Lexer errors,
  extra tokens and external names still fail the message, as in C++.
- `capnp-eval convert` goes on after the JSON errors `JsonCodec`
  recovers from, as `capnp` does: a number out of range is clamped or
  wrapped, a bad numeric string reads as 0, and a non-array list is
  empty. It prints the message and exits 1. JSON enum numbers and
  values of 2^63 or 2^64 are cast with the host's own conversion, like
  C++, and a float string may start with spaces, in the library too.
- A call whose dispatch function fails is answered with
  `Return.exception`, as `rpc.c++` answers a method that throws. No
  Return used to be sent, so the caller waited forever.
- `capnpc-janet` lists inherited methods in `<Interface>-methods`, as
  `capnpc-c++` exposes them on the derived client, and emits
  `<Interface>-superclasses`. Each entry carries the `:interface-id` a
  call must use. Superclasses used to be ignored.
- `capnp_rpc_answer_cap_id` reads a `senderPromise` descriptor, which
  names an export as `senderHosted` does. A promised capability, such
  as a bootstrap that resolves later, used to have no id.
- `capnp_link_recv` and `capnp/rpc-recv` accept frames over 64 KiB, so
  a 70000-byte result from the C++ Adder arrives.
- `capnp_link_close` frees the large answers and returns its connection
  kept, which leaked when no Finish arrived.
- An RPC answer or Return longer than `CAPNP_RPC_MAX_ANSWER_BYTES` is
  kept on the heap. A vat used to drop such answers and a client failed
  such Returns, though C++ allows any size. `capnp_rpc_free` releases
  the frames a connection still holds.
- `capnpc-janet` emits struct and list constants as the root of an
  embedded canonical message, as `capnpc-c++` embeds their words. They
  used to be an `error` form, so modules with one could not be imported.
- The text decoder rejects single-quoted strings, which the capnp lexer
  does not know. They used to decode like double-quoted ones.
- The JSON decoder reads any value as `Void`, in fields, lists and union
  members, as `JsonCodec` does. Only `null` used to be accepted.
- JSON `\u` escapes decode one unit at a time, as `JsonCodec` does, so
  surrogates, paired or lone, are stored as CESU-8. A pair used to be
  joined into one UTF-8 scalar and a lone surrogate was an error.
- `capnp-eval` splits text and JSON input into messages as `capnp` does,
  counting brackets and comment starts inside strings, and input with no
  tokens fails. Whitespace-only input used to succeed with no output.
- `capnp-eval` reports a crash signal on an alternate stack and exits
  with status 1, as kj does, and writes each converted message at once.
  A pointer cycle used to kill it with the signal and lose the output of
  earlier messages.
- Text and JSON encoders treat a pointer field as absent when its far
  pointer or pointer kind cannot be followed, as `DynamicStruct::has`
  does. A null or unreadable struct prints its default fields, union
  member 0 included, and a flattened null struct in JSON prints its
  defaults too. They used to print nothing for these.
- `capnp-eval` reads binary and packed streams as kj does. A short read
  is zero-filled with a recoverable error, a packed stream that ends
  inside a word stops the run, and later segments are read only when a
  pointer reaches them. A header of 512 or more segments reads segment 0
  as empty and still consumes its declared size.
- `capnp-eval convert` prints what `capnp` recovers from a corrupt
  message. A pointer it cannot follow reads as its default or copies as
  null, later messages are still converted, and the exit status is 1.
  It used to print nothing. Text output of a capability ends the run, as
  `capnp` has no capability context.
- `capnp_canonicalize` returns the reader error of a corrupt nested
  pointer. It used to return `CAPNP_ERR_ALLOC`.
- `capnp-eval` refuses empty input, and input whose first bytes cannot be
  in the source format, unless `--quiet` is given, as `capnp` does. Empty
  input used to succeed with no output.
- Text and JSON float literals have no length limit. Literals of 128
  characters or more used to fail to parse.
- The builder emits any number of segments, like `MallocMessageBuilder`.
  `capnp-eval convert --segment-size=1` failed past 512 segments.
- `capnp_dyn_get_text` and `capnp_dyn_get_ptr` read Text and Data at any
  depth and fail on corrupt pointers or pointers of the wrong kind, as
  `DynamicStruct::Reader::get` does. They used to return the default.
- `capnp-eval` exits with status 1 on usage errors, like `capnp`.
- Text number literals follow the kj lexer: a leading zero reads octal
  digits only, so `08` and `09e1` are parse errors, and `0X` starts neither
  a hex integer nor hex binary.
- Text integer literals past 64 bits wrap modulo 2^64, as kj's
  `ParseInteger` does, so `99999999999999999999` no longer fails to parse.
- `capnp_message_from_flat`, `capnp_message_view_flat` and
  `capnp_message_from_segments` take any segment count, like
  `FlatArrayMessageReader` and `SegmentArrayMessageReader`.
- Stream readers (`capnp_read_frame` and `capnp-eval` input) refuse a
  segment table of 512 entries, as `InputStreamMessageReader` does.
- The text parser rejects runs of operator characters such as `=-5` or
  `=.5`, which the C++ lexer reads as one unknown operator.
- `capnp-eval` rejects `-q` everywhere and `--quiet` outside `convert` and
  `decode`, matching the option sets of the C++ `capnp` subcommands.
- The traversal budget is spent the way C++ spends it: two words for the
  root pointer and nothing for pointer words inside their parent, so a
  message readable under a C++ limit is readable under the same limit here.
- The reader checks the nesting limit only when it lands a struct or list,
  as C++ does. A struct at the limit reads its null pointers, Text and Data,
  and a far pointer no longer costs an extra level.
- `capnp-eval convert`, `decode` and `encode` lift the nesting and
  traversal limits, as `capnp` does for every conversion. A struct nested
  more than 64 deep, or more than 8M words read, used to fail. Canonical
  output follows the message's nesting limit and no longer stops at 64.
- A `Finish` with `releaseResultCaps` releases the export reference each
  capability in the stored Return took, as C++ does. Such references used
  to stay held until the connection closed.
- `capnp_rpc_send_finish` sets `releaseResultCaps` to false once the Return
  has arrived, as C++ does. It used to leave the default of true, so a C++
  server released the capabilities in the answer, the bootstrap included,
  and the next call on them failed.
- JSON `$Json.base64` and `$Json.hex` strings decode as `capnp convert`
  does: characters outside the alphabet are skipped, a bad hex digit reads
  as 0, and an odd hex character or partial base64 byte is dropped. These
  inputs used to be rejected.
- `capnpc-janet` writes only a file's own nodes into its module. Every
  module used to repeat the nodes of every other requested or imported file.
- Generated getters return the schema default for a null Text, Data, struct
  or list field. Text and Data defaults were not emitted, and the struct and
  list default check never matched because it took `(v :kind)` for a call.
- A double-far landing pad only has to be a far pointer, as in C++. Pads
  with their own double-far bit set, and tags with a non-zero offset, used
  to be rejected.
- List readers follow C++ for wider elements: scalars read the low bytes of
  each element, `List(Bool)` reads bit `index` from the start of any data
  list, and a `List(Void)` reads as empty structs. They used to return the
  default or fail.
- `capnp-eval convert` to binary or packed matches `capnp convert` byte for
  byte across segments. `--segment-size` up to 32 words used to fail, and a
  message over 1024 words came out as one segment.
- The text and JSON encoders fail on a corrupt pointer, a pointer of the
  wrong kind, or a list whose elements are too narrow for the field. They
  used to print the default and succeed; `capnp convert` 1.4.0 fails.
- The text and JSON encoders print a null root as an empty struct, with
  every scalar default, as `capnp convert` does.
- `capnp-eval convert` writes a null root as an empty struct in binary,
  packed and flat output, and rejects a list or capability root in every
  output format, as `capnp convert` 1.4.0 does.
- The RPC vat no longer answers Unimplemented or Abort with another
  Unimplemented. Abort, or Unimplemented for anything but Resolve, fails
  every unanswered question and returns an error, as the C++ 1.4.0 vat
  ends the connection there.
- `capnp_builder_new_orphan_list` rejects an element count above `2^29 - 1`
  when the orphan is created. It used to accept a larger count for void,
  bit, byte, two-byte and four-byte elements and fail only at adopt. C++
  1.4.0 rejects the same counts at creation.
- `capnp_builder_new_orphan_struct_list` rejects an element count above
  `2^29 - 1`. The tag stores that count, and a larger value is truncated
  by the 30-bit offset mask. C++ 1.4.0 rejects the same counts.
- `capnp_builder_set_text` rejects a length of `2^29 - 1` or more before
  allocating. The NUL makes the list one byte longer than the text, and
  that byte count has to fit in 29 bits.
- An empty list is not left pointing past the segment after a tail
  reclaim, and a zero-word list or struct aimed past the segment end
  reads as empty.
- `capnp_builder_adopt` zeroes the object an occupied slot already
  named before it links the orphan.
- A JSON lone surrogate is reported as `lone surrogate`. A valid pair
  is still stored as UTF-8. C++ 1.4.0 stores CESU-8 for each `\u` unit
  and accepts a lone surrogate.
- A discriminant that does not land in the struct data section is
  `CAPNP_ERR_SCHEMA` rather than an allocation error.
- Scalar byte-range validation rejects offset arithmetic overflow before
  touching the message buffer.
- `List(Text)` builders preserve explicit lengths, including embedded NUL
  bytes, and Float32 access avoids strict-aliasing and host-endian assumptions.
- Generated group initialization clears overlapping pointer storage and selects
  the union arm, matching the C++ builder contract.
- Standalone generated-module tests retain the native library search path and
  preload an instrumented runtime when required.
- A call pipelined through a noop on a bootstrap answer fails with
  `Invalid pipeline transform.`, as rpc.c++ answers it. A transform long
  enough to pass the traversal limit twice is read once, as rpc.c++ does.
- A method that reads the params of a call whose content pointer rpc.c++
  refuses fails with that reason, as `getParams` throws. A method that
  never reads them answers. The handler used to see empty params.

### Changed

- `capnp_builder_orphan_free` leaves the segment tail where it is, as
  C++ `OrphanBuilder::euthanize` does. `capnp_orphan_t` identity lives in
  an arena-owned table, so the public struct keeps its released layout.
  C++ `Orphan` is move-only; keep one handle per orphan.
- `capnp_rpc_fill_fn` returns `int`. A callback that returns `void` is
  an incompatible pointer type. Return nonzero when the callback fails
  so the call is not sent.
- Decode, encode, and eval take a mutable `capnp_dyn_t`. Decode and
  eval record `capnp_dyn_error` on that object.
- `capnp_message_t` must be zero-initialized or passed to
  `capnp_message_init` before it is parsed or freed. A second parse
  releases the previous buffer.
- Generated modules import `capnp` themselves, and CI executes their builders
  through the native module rather than checking source text alone.
- Interop documentation describes the wired official-CLI and live C++ gates;
  the unused `interop` Meson option is removed.

## [0.2.5] - 2026-08-15

### Fixed

- The RPC tests keep their connections in static storage rather than on
  the stack. A `capnp_rpc_conn_t` is about a megabyte, since the answer
  and question tables hold their replies inline, and Windows gives a
  thread a 1 MiB stack where Linux gives 8: the three RPC tests died
  with STATUS_STACK_OVERFLOW on MSYS2, and the handoff test wanted six
  connections at once. `capnp_rpc.h` now says so, so a caller does not
  meet it the hard way.

## [0.2.4] - 2026-08-15

### Fixed

- `capnp_builder_seg_data` is exported too. 0.2.3 annotated the public
  API by pattern and this one declaration, which puts the `*` on the
  name rather than the type, slipped through: a Windows consumer linking
  the shared library got an undefined symbol instead of a missing import
  library. Checked exhaustively this time, and against the symbols the
  tests actually use.

## [0.2.3] - 2026-08-15

### Fixed

- A shared build links on Windows. MSVC writes an import library only
  when something is `__declspec(dllexport)`, so the build produced no
  `capnp_janet.lib` and every consumer failed with LNK1181. The public
  headers now carry `CAPNP_JANET_EXPORT`, defined by
  `CAPNP_JANET_BUILDING` while building and `CAPNP_JANET_STATIC` for a
  static archive, as c-capnproto already does. Found by WrapDB's MSVC
  runners.

### Changed

- `capnp_rpc.h` no longer says level 3 is absent by construction. It has
  been present since 0.2.0, over `schema/rpc-threeparty.capnp`.

## [0.2.2] - 2026-08-15

### Fixed

- Primitive lists are written little-endian element by element. The
  builder bulk-copied the caller's array into the message, which is the
  host's byte order, so on a big-endian host every element came back
  swapped: 1 read as 16777216. The round-trip tests could not see it,
  because the reader undid exactly what the writer did; a test that pins
  the serialized bytes can, and now does. Found by WrapDB's s390x
  runners.
- `capnpc-janet` builds under MSVC. It reached for `getcwd` through
  `<unistd.h>`, which MSVC does not have; it is `_getcwd` in
  `<direct.h>` there, while MinGW and the MSYS2 environments keep the
  POSIX spelling.

## [0.2.1] - 2026-08-15

### Fixed

- `bash` is optional. It was a hard `find_program(required: true)` for
  one test script, so configure failed outright on a musl host, which
  ships busybox `ash` and no bash: the library could not be built at all
  because of a smoke test. The test registers only when bash is present.
  Found by WrapDB's Alpine runners, on every architecture.

## [0.2.0] - 2026-08-15

First tagged release. RPC levels 1 through 4, level 3 over the
three-party network layer this family shares, and a meson build a
consumer can pull in as a subproject.

### Changed

- `VERSION` is now `VERSION.txt`. On a case-insensitive filesystem a
  file called `VERSION` in an implicit include directory answers
  `#include <version>`, which is how libc++ breaks on macOS; c-capnproto
  met exactly that and this avoids it before a release goes out.

### Added

- RPC level 3, both halves. `Provide` holds a capability under the
  recipient's nonce and `Accept` claims it; an `Accept` with `embargo`
  waits for `Disembargo` with `context.provide`. A `thirdPartyHosted`
  CapDescriptor records an introduction, handed over by
  `capnp_rpc_pending_introductions` and finished by
  `capnp_rpc_introduction_done`, which releases the vine.
  `capnp_rpc_send_provide`, `capnp_rpc_send_accept` and
  `capnp_rpc_send_disembargo_provide` are the introducer's side.
- `schema/rpc-threeparty.capnp`, the network layer that names a third
  vat, shared verbatim with c-capnproto, capnp-fortran and capnp-ts.
  `rpc.capnp` leaves those ids to the network, and `rpc-twoparty.capnp`
  declares them empty because a two-party connection has no third to
  name. A vat speaks one layer or the other, not both.
- `capnp_rpc_set_vat`: level 3 arrangements belong to a vat rather than
  a connection, since a handoff is made on one and claimed on another.
- `capnp_rpc_answer_cap_id`, without which a capability returned in an
  answer could not be called.
- Level 3 goldens the reference `capnp` CLI encodes
  (`test/fixtures/rpc-{provide,accept,introduce}.bin`), regenerated and
  verified by `scripts/gen-rpc-frames.sh`.
- Janet bundle config (`bundle/info.jdn`, `bundle/init.janet`) so
  `janet --install .` wraps the existing `project.janet` via
  `jpm-shim-env`, same shape as jhydro.
- Sphinx docs from `docs/orgmode/` via ox-rst (`emacs --batch -l docs/export.el`).
  Generated RST is not tracked.

### Fixed

- Builder empty struct pointer is B=-1 (`0xFFFFFFFC`), matching
  encoding.html and c-capnproto 0.3.0.

### Added

- Schema-order AddressBook encode memcmp against the official
  `capnp encode` golden.
- CHANGELOG.md.

## [0.2.0-dev] - 2026-08-10

Packed codec matches Cap'n C++ `PackedOutputStream` (0xFF extra words
with fewer than two zero bytes). Canonical AddressBook matches
`capnp convert binary:canonical`. Multi-segment builder, far/double-far,
`capnpc-janet` v1, list upgrade views.

[Unreleased]: https://github.com/HaoZeke/capnp-janet/compare/v0.3.1...main
[0.3.1]: https://github.com/HaoZeke/capnp-janet/compare/v0.3.0...v0.3.1
[0.3.0]: https://github.com/HaoZeke/capnp-janet/compare/v0.2.5...v0.3.0
[0.2.5]: https://github.com/HaoZeke/capnp-janet/compare/v0.2.4...v0.2.5
[0.2.4]: https://github.com/HaoZeke/capnp-janet/compare/v0.2.3...v0.2.4
[0.2.3]: https://github.com/HaoZeke/capnp-janet/compare/v0.2.2...v0.2.3
[0.2.2]: https://github.com/HaoZeke/capnp-janet/compare/v0.2.1...v0.2.2
[0.2.1]: https://github.com/HaoZeke/capnp-janet/compare/v0.2.0...v0.2.1
[0.2.0]: https://github.com/HaoZeke/capnp-janet/releases/tag/v0.2.0
