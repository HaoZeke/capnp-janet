/* Writes test/fixtures/schema-parity/struct-reject.bin, a
 * CodeGeneratorRequest whose struct and interface nodes fail
 * SchemaLoader validation in Cap'n Proto C++ 1.6.1, and prints the
 * exception description of loading each node. C++17. */
#include <capnp/message.h>
#include <capnp/schema-loader.h>
#include <capnp/schema.capnp.h>
#include <capnp/serialize.h>
#include <kj/exception.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
namespace schema = capnp::schema;

static const uint64_t kFile = 0xd1f3c4a5b6e7f800ull;

static schema::Node::Struct::Builder start(schema::Node::Builder n, uint64_t id,
                                           const char *disp, unsigned nfields) {
  n.setId(id);
  n.setDisplayName(disp);
  n.setDisplayNamePrefixLength(12);
  n.setScopeId(kFile);
  auto st = n.initStruct();
  st.setDataWordCount(1);
  st.setPointerCount(0);
  auto fields = st.initFields(nfields);
  for (unsigned i = 0; i < nfields; i++) {
    auto f = fields[i];
    f.setName(i == 0 ? "a" : i == 1 ? "b" : "c");
    f.setCodeOrder(i);
    f.getOrdinal().setExplicit(i);
    auto slot = f.initSlot();
    slot.initType().setUint16();
    slot.initDefaultValue().setUint16(0);
    slot.setOffset(i);
  }
  return st;
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: gen-struct-reject-probe OUT\n");
    return 2;
  }
  capnp::MallocMessageBuilder b;
  auto req = b.initRoot<schema::CodeGeneratorRequest>();
  auto nodes = req.initNodes(5);

  nodes[0].setId(kFile);
  nodes[0].setDisplayName("probe.capnp");
  nodes[0].setDisplayNamePrefixLength(0);
  nodes[0].setFile();

  start(nodes[1], 0xd1f3c4a5b6e7f801ull, "probe.capnp:Keep", 2);

  /* discriminantCount 3 with 2 fields. */
  auto many = start(nodes[2], 0xd1f3c4a5b6e7f802ull, "probe.capnp:TooMany", 2);
  many.setDiscriminantCount(3);
  many.setDiscriminantOffset(3);
  many.getFields()[0].setDiscriminantValue(0);
  many.getFields()[1].setDiscriminantValue(1);

  /* discriminantCount 2, but only 1 of 2 fields is in the union. */
  auto mismatch = start(nodes[3], 0xd1f3c4a5b6e7f803ull, "probe.capnp:Mismatch", 2);
  mismatch.setDiscriminantCount(2);
  mismatch.setDiscriminantOffset(3);
  mismatch.getFields()[0].setDiscriminantValue(0);

  /* 2 methods named ping. */
  auto in = nodes[4];
  in.setId(0xd1f3c4a5b6e7f804ull);
  in.setDisplayName("probe.capnp:DupMethod");
  in.setDisplayNamePrefixLength(12);
  in.setScopeId(kFile);
  auto methods = in.initInterface().initMethods(2);
  for (unsigned i = 0; i < 2; i++) {
    methods[i].setName("ping");
    methods[i].setCodeOrder(i);
    methods[i].setParamStructType(0xd1f3c4a5b6e7f801ull);
    methods[i].setResultStructType(0xd1f3c4a5b6e7f801ull);
  }

  capnp::SchemaLoader loader;
  for (auto node : req.asReader().getNodes()) {
    KJ_IF_MAYBE(e, kj::runCatchingExceptions([&]() { loader.load(node); })) {
      printf("%s\t%s\n", node.getDisplayName().cStr(), e->getDescription().cStr());
    } else {
      printf("%s\tok\n", node.getDisplayName().cStr());
    }
  }

  int fd = open(argv[1], O_CREAT | O_TRUNC | O_WRONLY, 0644);
  if (fd < 0) {
    perror(argv[1]);
    return 1;
  }
  capnp::writeMessageToFd(fd, b);
  close(fd);
  return 0;
}
