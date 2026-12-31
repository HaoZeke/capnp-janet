@0xd1f3c4a5b6e7f80b;

using Json = import "/capnp/compat/json.capnp";

struct Ann {
  b64 @0 :Data $Json.base64;
  hex @1 :Data $Json.hex;
  plain @2 :Text;
}

interface Cap {}

struct Opaque {
  any @0 :AnyPointer;
  cap @1 :Cap;
}

struct Tagged $Json.discriminator(name = "kind") {
  union {
    x @0 :UInt8;
    y @1 :Text;
  }
}
