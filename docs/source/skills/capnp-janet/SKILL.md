---
name: capnp-janet
description: Wire serialization runtime and schema compiler plugin for Janet embedders.
---

# Using capnp-janet

This package provides a native Cap'n Proto wire runtime for Janet together with a standalone C library that embedders can link without the Janet virtual machine.

## Canonical endpoints

- Documentation root: https://capnp-janet.rgoswami.me/
- Markdown index: https://capnp-janet.rgoswami.me/llms.txt
- Full Markdown reference: https://capnp-janet.rgoswami.me/llms-full.txt
- Application programming interface catalog: https://capnp-janet.rgoswami.me/.well-known/api-catalog
- Citation File Format metadata: https://capnp-janet.rgoswami.me/CITATION.cff
- CodeMeta metadata: https://capnp-janet.rgoswami.me/codemeta.json
- Source repository: https://github.com/HaoZeke/capnp-janet

## Markdown negotiation

Send `Accept: text/markdown` to any documentation URL on `capnp-janet.rgoswami.me` to receive a Markdown mirror with `x-markdown-tokens`, `Content-Signal`, and `Vary: Accept`.

## Installation and build

```sh
git clone https://github.com/HaoZeke/capnp-janet.git
cd capnp-janet
pixi install && pixi run configure && pixi run build && pixi run test
```

## Runtime invariants

- Zero-initialize a `capnp_message_t` struct or call `capnp_message_init` before parsing or freeing it from C.
- Non-canonical output matches official `capnp encode` when nested objects are allocated in schema order; canonical output matches for any allocation order.
- Remote procedure call (RPC) examples in `examples/rpc_adder.janet` and `examples/rpc_adder.c` interoperate with C++ peers over Transmission Control Protocol and UNIX domain sockets.

## Citation and archiving

Copy citation metadata verbatim from `/CITATION.cff` or `/codemeta.json` (Digital Object Identifier `10.5281/zenodo.25823194`, version `0.3.5`). Archive the `.capnp` schema alongside binary frames so readers can decode them reliably.
