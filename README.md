# capnp-janet

capnp-janet is a Cap'n Proto runtime for [Janet](https://janet-lang.org)
and a C library you link without the Janet VM. The manual is at
<https://capnp-janet.rgoswami.me/>. The source is `docs/orgmode/`.
[capnp-fortran](https://capnp-fortran.rgoswami.me) and
[c-capnproto](https://c-capnproto.rgoswami.me) implement the same wire rules.

**Status:** `0.3.3`. The library reads messages, builds multi-segment
messages, packs and canonicalizes them, and generates typed Janet readers
and builders with `capnpc-janet`. The C RPC vat covers level 1 and level 2.
Non-canonical bytes follow allocation order. An AddressBook matches
official `capnp encode` when you allocate nested objects in schema order.
Canonical bytes match `capnp convert binary:canonical` for either order.
[`docs/orgmode/parity.org`](docs/orgmode/parity.org) lists the cases the
tests cover.

## Install

Janet module. You need `jpm` and a C11 compiler:

```console
$ jpm install https://github.com/HaoZeke/capnp-janet.git
```

After janet-lang/pkgs lists the package:

```console
$ jpm install capnp
```

From this tree, with Janet 1.36 or newer and `spork`:

```console
$ janet --install .
```

C library, with [pixi](https://pixi.sh):

```console
$ pixi install
$ pixi run configure
$ pixi run build
$ pixi run test
```

Or Meson 1.2 or newer. Debian bookworm's apt package is 1.0.1 and cannot
configure this tree.

```console
$ meson setup build
$ meson compile -C build
$ meson test -C build
```

You build the Janet module when a `janet` pkg-config package is visible,
or when you pass `-Djanet=enabled`. You link the C library with pkg-config
name `capnp-janet`. [`docs/orgmode/install.org`](docs/orgmode/install.org)
includes `examples/hello.c` and the downstream CMake and Meson checks.

## One message

This example uses the Janet API.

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

[`docs/orgmode/tutorial.org`](docs/orgmode/tutorial.org) builds that
message, reads it back, and runs `capnpc-janet`.
[`docs/orgmode/guide.org`](docs/orgmode/guide.org) covers lists, unions,
and RPC. The usage guide walks that vat from `examples/rpc_adder.janet`
and `examples/rpc_adder.c`. [`docs/orgmode/reference.org`](docs/orgmode/reference.org) names
the C functions and the Janet functions.

## C message

This program uses the C API. `examples/hello.c` builds a struct with one data word and one pointer
word. It writes a `u32` and a text pointer, then reads them back.

`examples/hello.c` starts from a zeroed message:

```c
capnp_message_t message = {0};
```

A `capnp_message_t` has to be zero-initialized that way, or passed to
`capnp_message_init`, before `from_flat`, `view_flat`, `from_segments`,
or `capnp_message_free`.

## List views

`List(Void)` upgrades to empty structs (`capnp_list_get_struct`).
The wire page lists the upgrades the tests cover.

**Explicit non-goals (refuse with `CAPNP_ERR_KIND` or the supplied default).**

- Cross-width primitive demotion without a composite is not supported.
  Treating `List(u8)` as `List(u32)` is one such pair.
- `capnp_getp` stays on structs. A list uses `capnp_list_getp`.

Tests: `test/test_list_evolution.c` (meson target `list_evolution`).

## Layout

```
src/           C runtime and the Janet module
include/       public headers (capnp-janet/)
app/           capnpc-janet and capnp-eval
schema/        schemas the tests compile
examples/      programs the guide runs
test/          C and Janet tests
interop/       live capnp-C++ peer
docs/orgmode/  manual source
```

## Related

- [capnp-fortran](https://github.com/HaoZeke/capnp-fortran), F2018 runtime
- [c-capnproto](https://github.com/HaoZeke/c-capnproto), C runtime and `capnpc-c`
- [capnp-ts](https://github.com/HaoZeke/capnp-ts), TypeScript runtime
- [Cap'n Proto](https://capnproto.org), encoding and RPC specifications

## License

MIT. See [LICENSE](LICENSE).
