// Load a CodeGeneratorRequest into SchemaLoader, then decode 1 JSON value.
// argv[1] request, argv[2] struct name, argv[3] JSON text,
// argv[4] reader nesting limit (0 keeps the default of 64).
// Prints "ok <n>" with the byte count of the flat message,
// or "err <description>".
// Built against Cap'n Proto 1.6.1:
//   g++ -std=c++20 -O2 -I$P/include probe-flat-wrap-chain.cc \
//     -L$P/lib -lcapnp-json -lcapnp -lkj -lpthread
#include <capnp/compat/json.h>
#include <capnp/dynamic.h>
#include <capnp/schema-loader.h>
#include <capnp/schema.capnp.h>
#include <capnp/serialize.h>
#include <kj/io.h>

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

int main(int argc, char **argv) {
  if (argc != 5)
    return 2;
  int fd = open(argv[1], O_RDONLY);
  if (fd < 0)
    return 2;
  kj::FdInputStream in(fd);
  kj::BufferedInputStreamWrapper buf(in);
  capnp::ReaderOptions opts;
  opts.traversalLimitInWords = 1ull << 30;
  int limit = atoi(argv[4]);
  if (limit > 0)
    opts.nestingLimit = limit;
  try {
    capnp::InputStreamMessageReader reader(buf, opts);
    auto req = reader.getRoot<capnp::schema::CodeGeneratorRequest>();
    capnp::SchemaLoader loader;
    capnp::StructSchema target;
    bool found = false;
    for (auto node : req.getNodes())
      loader.load(node);
    for (auto node : req.getNodes()) {
      auto name = node.getDisplayName();
      const char *colon = strrchr(name.cStr(), ':');
      kj::StringPtr shortName = colon ? kj::StringPtr(colon + 1) : name;
      if (node.isStruct() && shortName == argv[2]) {
        target = loader.get(node.getId()).asStruct();
        found = true;
      }
    }
    KJ_REQUIRE(found, "no such struct");
    capnp::JsonCodec codec;
    codec.handleByAnnotation(target);
    capnp::MallocMessageBuilder mb;
    auto root = mb.initRoot<capnp::DynamicStruct>(target);
    codec.decode(kj::StringPtr(argv[3]), root);
    auto words = capnp::messageToFlatArray(mb);
    auto bytes = words.asBytes();
    printf("ok %zu\n", bytes.size());
  } catch (kj::Exception &e) {
    printf("err %s\n", e.getDescription().cStr());
  }
  return 0;
}
