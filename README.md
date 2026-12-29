# capnp-janet

[![Cap'n Proto: capnp-janet](https://capnp-janet.rgoswami.me/capnp-janet-shield.svg)](https://capnp-janet.rgoswami.me/)
[![Mapped on SciMap](https://scimap.rgoswami.me/scimap-shield.svg)](https://scimap.rgoswami.me/#repo=capnp-janet)
[![Cite with OokCite](https://ookcite.turtletech.us/ookcite-shield.svg)](https://capnp-janet.rgoswami.me/citing.html)

A native Cap'n Proto serialization runtime for [Janet](https://janet-lang.org),
plus a C library embedders can link without the Janet VM. Docs:
<https://capnp-janet.rgoswami.me/> (org-mode source in `docs/orgmode/`).
Same family as
[capnp-fortran](https://capnp-fortran.rgoswami.me) and
[c-capnproto](https://c-capnproto.rgoswami.me): wire-format first,
zero-copy segment views, schema evolution defaults, and the `capnpc-janet`
schema compiler plugin.

**Status:** `0.3.3`. Reader, multi-segment builder, packed and canonical
codecs, and typed `capnpc-janet` readers/builders. Non-canonical bytes
follow allocation order, so an AddressBook matches official `capnp encode`
when nested objects are allocated in schema order. Canonical bytes match
`capnp convert binary:canonical` regardless of that order.

## Why this exists

Janet packs read Cap'n Proto messages in process. This repository is that
runtime and the `capnpc-janet` schema compiler plugin.

## Features (current)

- Stream-framed deserialize (copy) and zero-copy view of caller buffers
- Struct / list / far / double-far / capability pointer resolution
- Data field readers (`u8`/`u16`/`u32`/`u64`/`f32`/`f64`/`bool`) with past-end defaults
- Text, Data, `List(Text)`, primitive lists (`u8`/`u16`/`u32`/`u64`/`f32`/`f64`)
- `List(Bool)` bit-lists (`capnp_list_get_bool` / `capnp_builder_set_list_bool`)
- `List(Void)` length-only (`capnp_builder_set_list_void` + `capnp_list_len`)
- Schema-evolution list upgrade/downgrade views (see below)
- Multi-segment builder: growable arena, far / double-far pointer writes, stream serialize
- Packed codec (`capnp_pack` / `capnp_unpack`); **byte-identical** to
  Cap'n C++ `PackedOutputStream` / `capnp convert binary:packed` (AddressBook golden)
- Canonical form (`capnp_canonicalize`) — **byte-identical** to
  `capnp convert binary:canonical` on AddressBook
- Sample parity tests: AddressBook + calculator Expression (C++/pycapnp shapes)
- Janet module with arena-backed nested builders, typed primitive lists, and
  lossless `Int64`/`UInt64`; plain C API for static embeds
- Generated scalar-default, union, group, struct, and list reader/builder helpers
- `capnp_janet_lookup_into` + `janet/policy.janet` for compiled `.jimage` packs
- Traversal word budget and depth limit (C++ defaults)
- Dynamic field access over a `CodeGeneratorRequest`, plus text and JSON codecs (`capnp_dyn.h`)

## Parity

| Feature | capnp-c | capnp-C++ | capnp-fortran | capnp-janet |
|---------|---------|-----------|---------------|-------------|
| Wire format read (struct/list/far/cap) | yes | yes | yes | **yes** |
| Stream framing | yes | yes | yes | **yes** |
| Packed codec | yes | yes | yes | **yes** (byte-identical C++ pack heuristic) |
| Zero-copy reads from caller buffer | yes | yes | yes | **yes** |
| Traversal and depth limits | yes (0.2+) | yes | yes | **yes** |
| Schema-evolution reads (defaults past end, list up/downgrade) | partial | yes | yes | **yes** (supported cases below) |
| Builder / deep copy | limited | yes | yes | **multi-seg builder + far/double-far + copy_flat + orphans + setp** |
| Canonical form | yes (0.3.0) | yes | yes | **yes** (byte-parity tested) |
| Code generator (`capnp compile -o`) | yes | yes | yes | **yes** (typed readers/builders, unions, groups, scalar defaults, lists, interfaces) |
| RPC levels 1-4 | no | L1-L2 (no L4) | L1-L2 (no L4) | **L1-L2** (C vat, `include/capnp-janet/capnp_rpc.h`; Provide, Accept, and Join answered with an Unimplemented echo, as Cap'n Proto C++ 1.4.0 does) |

## Schema-evolution list views

Cap'n Proto allows a writer and a reader to disagree on whether a list is a
primitive list or a list of structs that only use field `@0` (encoding.html
"list upgrades"). This runtime implements the same cases as Cap'n C++ and
[capnp-fortran](https://github.com/HaoZeke/capnp-fortran) parity tests:

| Writer encoded | Reader asks for | API |
|----------------|-----------------|-----|
| `List(UInt8/16/32/64)` | `List(Struct)` with scalar `@0` | `capnp_list_get_struct` then `capnp_get_u*` |
| `List(pointer)` e.g. `List(Text)` | `List(Struct)` with pointer `@0` | `capnp_list_get_struct` then `capnp_get_text` / `capnp_getp` |
| `List(Struct)` with data word 0 | `List(UInt*)` field `@0` | `capnp_list_get_u8` / `u16` / `u32` / `u64` / `f64` |
| `List(Struct)` with pointer 0 | `List(Text)` / pointer list | `capnp_list_get_text` (already accepted composite) |

**Guarantees on upgrade views.** Synthetic structs limit `data_bits` to the
element width: reading a wider field (e.g. `u64` on a `u32` element view)
returns the caller default and never spills into the next element.

`List(Void)` upgrades to empty structs (`capnp_list_get_struct`).
`capnp_list_get_struct` on `List(Bool)` returns a struct whose data
begins at byte i/8 of the list body when nesting remains. The data
section is one bit, so `capnp_get_bool` at offset 0 reads the low bit
of that byte for either caller default. The call returns
`CAPNP_ERR_DEPTH` when nesting does not remain.
`capnp_get_struct_list` still returns `CAPNP_ERR_KIND` for a bit list.

**Explicit non-goals (refuse with `CAPNP_ERR_KIND` or default, no silent
partial).** Matching C++/fortran:

- Cross-width primitive demotion without a composite (e.g. treat `List(u8)` as
  `List(u32)`) is not supported; only exact-width prim lists or composite
  field-`@0` downgrade.
- `capnp_getp` remains struct-only; for composite first-pointer access use
  `capnp_list_getp` / `capnp_list_get_struct` then `capnp_getp` on the element
  (fortran overloads `getp` on lists; the C surface keeps the split).
- Full matrix of every esize pair is not claimed: implement the fortran
  `t_list_upgrade_views` / `t_list_downgrade_views` shapes above; other pairs
  return a kind error or the supplied default.

Tests: `test/test_list_evolution.c` (meson target `list_evolution`).


## Install

Janet + jpm (native module `(import capnp)`):

```console
$ jpm install https://github.com/HaoZeke/capnp-janet.git
# after janet-lang/pkgs lists it:
$ jpm install capnp
```

Janet 1.36+ bundle installer (same `project.janet`, needs `spork`):

```console
$ janet --install .
```

Toolchain via [pixi](https://pixi.sh) (conda-forge):

```console
$ pixi install
$ pixi run configure
$ pixi run build
$ pixi run test
```

Or bare Meson 1.2 or newer (Debian bookworm's apt package is 1.0.1 and cannot configure this tree):

```console
$ meson setup build
$ meson compile -C build
$ meson test -C build
```

Optional Janet module: configure with a `janet` pkg-config package visible,
or `-Djanet=enabled`.

### C embed

`examples/hello.c` builds a struct with one data word and one pointer
word. It writes a `u32` and a text pointer. It reads them back.

Link `libcapnp_janet` (pkg-config: `capnp-janet`).

`examples/hello.c` starts from a zeroed message:

```c
capnp_message_t message = {0};
```

A `capnp_message_t` has to be zero-initialized that way, or passed to
`capnp_message_init` before `from_flat`, `view_flat`, `from_segments`,
or `capnp_message_free`. Those calls free the previous buffer when the
message is already live, so parsing into the same struct again does not
leak. A zero `ready` field means the struct owns nothing.

JSON `\u` escapes decode one unit at a time, as Cap'n Proto C++ 1.4.0
does: a surrogate pair (`\uD83D\uDE00`) is stored as two three-byte
sequences (CESU-8), and a lone surrogate is accepted the same way.

### Janet

Build a framed root struct in one growable arena, then read it back:

```janet
(import capnp)

(def builder (capnp/new-builder))
(def body (capnp/init-root builder 1 1))
(capnp/set-u32 body 0 42)
(capnp/set-text body 0 "hello")
(def buf (capnp/finish-builder builder))
(def root (capnp/root (capnp/message-from-buffer buf)))
(print (capnp/get-u32 root 0))       # 42
(print (capnp/get-text root 0))      # hello
```

`init-struct`, `init-struct-list`, and `struct-list-at` return mutable views
into the same arena. Typed setters accept the schema default as an optional
final argument and store the required XOR wire value. `build-message` remains
as a compact compatibility helper for flat demo structs.

Lists come out of a decoded message. A list pointer carries Janet's
`length`, index and iteration protocols, so it answers to the same forms
as an array rather than to a parallel set of functions:

```janet
(import capnp)

(def msg (capnp/message-from-buffer
           (slurp "test/fixtures/addressbook_alice_bob.bin")))
(def people (capnp/getp (:root msg) 0))

(length people)                       # 2
(:text (in people 0) 0)               # "Alice"
(:u32 (people 1) 0)                   # 456
(get people 99)                       # nil

(map |(string (:text $ 0)) people)    # @["Alice" "Bob"]
(seq [p :in people] (:u32 p 0))       # @[123 456]
(each p people (print (:text p 0)))
```

`(:verb receiver ...)` reaches the same accessors as the `capnp/` functions:
`:kind`, `:ptr`, every signed/unsigned scalar width, `:f32`, `:f64`, `:bool`,
`:text`, and typed `:*-at` primitive-list readers. A message answers to `:root`.
The long forms (`capnp/get-u32`, `capnp/list-len`, `capnp/list-getp`, …)
remain and behave identically.

Embedders that amalgamate Janet call `capnp_janet_register(env)` after
`janet_init` (see `src/janet_mod.c`).

## Samples and tests

Wire tests include the classic Cap'n samples (same content as C++/pycapnp):

| Suite | Schema | What |
|-------|--------|------|
| `addressbook` | `schema/addressbook.capnp` | Alice/Bob book, phones, employment union; builder + `capnp encode` golden |
| `calculator` | `schema/calculator.capnp` | Expression trees (literal / call / nested), evaluate in-process; goldens |
| `wire` / `list_text` | demo shapes | core reader/builder |

The calculator schema here is a serialization-only Expression subset of the
official sample: it exercises the wire format, not the vat. The RPC surface
lives in `capnp_rpc.h` and is tested against a live capnp-C++ peer
(`interop/run_rpc_interop.sh`). `scripts/gen-rpc-frames.sh` regenerates
`test/fixtures/rpc-{provide,accept,introduce}.bin`.

Regenerate goldens (needs system `capnp`):

```console
$ ./scripts/gen-sample-fixtures.sh
```

## Layout

```
src/           C runtime + Janet module
include/       public headers (capnp-janet/)
test/          C wire + sample tests
test/fixtures/ capnp encode goldens
schema/        demo + addressbook + calculator
examples/      programs the guide runs
app/           capnpc-janet schema compiler plugin
interop/       official CLI and live capnp-C++ interop
docs/orgmode/  documentation source
```

## Compatibility boundaries

The supported surface includes readers, arena builders, packed and canonical
codecs, generated typed helpers (including struct and list pointer
defaults), the C dynamic API in `capnp_dyn.h` (text and JSON over a compiled
`CodeGeneratorRequest`), and the C RPC vat through level 2, with Provide, Accept, and Join
answered as Unimplemented. Janet code can drive that vat with `capnp/rpc-connect` and the
`rpc-*` calls, including host dispatch and streams.
Orphans can be allocated, adopted, and disowned, including composite
lists. Calls
outside the documented list-evolution matrix return a kind error or the
supplied default.

Schema source is parsed by the official compiler, not a second implementation
of the language. `capnp compile -o- schema.capnp` writes a
`CodeGeneratorRequest` to stdout (`-o-` is the compiler's dump of the request
it would hand a plugin). `capnp_dyn_init` reads those bytes. Imports,
generics, and annotations stay in lockstep with the compiler that produced
them.

## Related

- [capnp-fortran](https://github.com/HaoZeke/capnp-fortran) — native F2018 Cap'n
- [c-capnproto](https://github.com/HaoZeke/c-capnproto) — C reference encoder
- [capnp-ts](https://github.com/HaoZeke/capnp-ts) — TypeScript port
- [Cap'n Proto](https://capnproto.org) — encoding and RPC specs

## Citation and badges

Cite as: Rohit Goswami, *capnp-janet: native Cap'n Proto runtime and schema
compiler plugin for Janet and C*, 2026. Machine-readable metadata is in
[`CITATION.cff`](CITATION.cff), and the manual provides self-hosted badge
snippets and machine-readable guides:

- Citing and badges: <https://capnp-janet.rgoswami.me/citing.html>
- Downstream README shield: `https://capnp-janet.rgoswami.me/uses-capnp-janet.svg`
- Manual `llms.txt` integration guide: <https://capnp-janet.rgoswami.me/llms.txt>
- SciMap bearings and badge builder: <https://scimap.rgoswami.me/#repo=capnp-janet> ([badge builder](https://scimap.rgoswami.me/badges#stack=capnp-janet))
- Shared OokCite bibliography record: <https://ookcite.turtletech.us/shared/-ncrROvWhZuA>

```markdown
[![Uses capnp-janet](https://capnp-janet.rgoswami.me/uses-capnp-janet.svg)](https://capnp-janet.rgoswami.me/)
```

## License

MIT — see [LICENSE](LICENSE).
