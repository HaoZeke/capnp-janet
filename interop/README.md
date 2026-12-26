# Interop with official Cap'n Proto

## Official CLI goldens (wired)

`scripts/gen-sample-fixtures.sh` uses system `capnp encode` / `capnp convert`:

| Fixture | Source |
|---------|--------|
| `test/fixtures/addressbook_alice_bob.bin` | `capnp encode` AddressBook |
| `test/fixtures/addressbook_alice_bob.packed` | `capnp convert binary:packed` |
| `test/fixtures/addressbook_alice_bob.canonical` | `capnp convert binary:canonical` |
| `test/fixtures/calculator_*.bin` | Expression trees |

Assertions:

- **Reader**: decode encode frames (AddressBook / calculator suites)
- **Packed**: `capnp_pack` gives the same bytes as Cap'n C++
  `PackedOutputStream` / `capnp convert binary:packed` on AddressBook and the
  dense / zero / one-zero-verbatim fixtures in `test/test_packed.c`. Unpack of
  official packed frames is also required. Heuristic after tag `0xff`: include
  up to 255 following words that each contain **fewer than two** zero bytes
  (matches C++ `serialize-packed.c++`).
- **Canonical**: `capnp_canonicalize` gives the same bytes as
  `binary:canonical` on AddressBook

## Live capnp-C++ RPC peer

When the C++ toolchain, `capnp-rpc`, and compiler tools are present, Meson
generates C++ bindings for `schema/adder.capnp` and builds two processes:

- `rpc_peer_server`: serves `Adder` with `capnp::TwoPartyVatNetwork` and `capnp::RpcSystem`.
- `rpc_client_c`: the C vat from this runtime.

The client bootstraps the remote capability and calls `add(20, 22)`. It requires
the C++ peer to return `42`. The server is `interop/rpc_peer_server.c++`.
It serves `Adder` with `capnp::TwoPartyVatNetwork` and `capnp::RpcSystem`.
The client is `interop/rpc_client.c`, the C vat. Run the isolated gate with:

```console
meson test -C build rpc_interop_cpp --print-errorlogs
```

The usage guide walks the same `Adder.add` with two Janet vats and with
`examples/rpc_adder.c` before you point it at this peer. `examples/run_rpc_socket.sh`
is the Janet vat over TCP and over a Unix socket, with no C++ peer.

`interop/wide_server.c` serves `schema/wide.capnp` `Wide.make`. The result
is 3 data words and 1 pointer word. Meson target `wide_result` runs
`test/test_wide.sh` against `interop/wide_client.c++`.

`schema/rpc-threeparty.capnp` names third-party ids. Provide, Accept, and Join
are answered with an Unimplemented echo. `scripts/gen-rpc-frames.sh --check`
compares the checked-in frames with the official `capnp encode` output.
The Janet module does not send Provide, Accept, or Join, and it does not
wrap `capnp_rpc_send_call_ex`. Promise pipelining in
`interop/rpc_client.c` is that C call.
