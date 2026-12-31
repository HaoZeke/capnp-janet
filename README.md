# capnp-janet

[![Cap'n Proto: capnp-janet](https://capnp-janet.rgoswami.me/capnp-janet-shield.svg)](https://capnp-janet.rgoswami.me/)
[![Mapped on SciMap](https://scimap.rgoswami.me/scimap-shield.svg)](https://scimap.rgoswami.me/#repo=capnp-janet)
[![Cite with OokCite](https://ookcite.turtletech.us/ookcite-shield.svg)](https://capnp-janet.rgoswami.me/citing.html)

capnp-janet is a Cap'n Proto runtime for [Janet](https://janet-lang.org)
and a C library you link without the Janet VM. The manual is at
<https://capnp-janet.rgoswami.me/>. The source is `docs/orgmode/`.
[capnp-fortran](https://capnp-fortran.rgoswami.me) and
[c-capnproto](https://c-capnproto.rgoswami.me) implement the same wire rules.

**Status:** `0.3.5`. The library reads messages and builds multi-segment messages.
It packs them and canonicalizes them.
`capnpc-janet` generates typed Janet readers and builders. The C RPC vat covers level 1 and level 2.
Non-canonical bytes follow allocation order. An AddressBook matches
official `capnp encode` when you allocate nested objects in schema order.
Canonical bytes match `capnp convert binary:canonical` for either order.
[`docs/orgmode/parity.org`](docs/orgmode/parity.org) lists the cases the
tests cover.

## Install

The Janet module is the pixi `janet` environment. The default pixi
environment builds the C library alone.
[`docs/orgmode/install.org`](docs/orgmode/install.org) is the how-to for
`janet-pm`, Meson, CMake, and `capnpc-janet`.

Janet 1.38 or newer, with spork already installed. Janet 1.38 is the
first release with `janet --install`. spork puts `janet-pm` on
`(dyn :syspath)/bin`. From a clone of this repository:

```console
$ janet --install .
```

`janet-pm install capnp` installs the package listed in janet-lang/pkgs.
Both commands need spork in the same syspath. `(import capnp)` then loads
`capnp.so`.

C library, with [pixi](https://pixi.sh):

```console
$ pixi install
$ pixi run configure
$ pixi run build
$ pixi run test
```

The Janet module:

```console
$ pixi install -e janet
$ pixi run -e janet -- meson setup build-janet -Djanet=enabled
$ pixi run -e janet -- meson compile -C build-janet
$ JANET_PATH="$PWD/build-janet" pixi run -e janet -- janet -e '(import capnp)'
```

`-Djanet=enabled` stops configure when `janet.pc` is missing. The default
`-Djanet=auto` skips the module instead.

Or Meson 1.2 or newer. Debian bookworm's apt package is Meson 1.0.1.
Setup stops on that package.

```console
$ meson setup build
$ meson compile -C build
$ meson test -C build
```

`capnp compile -ojanet` runs `capnpc-janet` from `PATH`.
A flag value with a slash is the executable path.
`-ocapnpc-janet` looks for `capnpc-capnpc-janet` and fails.
You link the C library with pkg-config name `capnp-janet`.

## 1 message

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
and RPC. It runs `examples/rpc_adder.janet` and `examples/rpc_adder.c`.
[`docs/orgmode/reference.org`](docs/orgmode/reference.org) names
the C functions and the Janet functions.

## C message

This program uses the C API. `examples/hello.c` builds a struct with 1 data word and 1 pointer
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
`capnp/list-bytes` reads or writes a primitive list as 1 buffer of raw little-endian values.
`capnp/text-view`, `capnp/data-view`, and `capnp/list-text-view` borrow the segment bytes while the message is reachable.
`capnp/get-text` and `capnp/get-data` still return an owned string.

**Explicit non-goals (refuse with `CAPNP_ERR_KIND` or the supplied default).**

- Cross-width primitive demotion without a composite is not supported.
  Treating `List(u8)` as `List(u32)` is 1 such pair.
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

MIT. See [LICENSE](LICENSE).
