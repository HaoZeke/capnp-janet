// Load every node of a CodeGeneratorRequest with capnp::SchemaLoader. The
// request is read at the default traversal limit and a nesting limit of
// 1 << 30, the limits the library loads a request with. Prints
// "ok <count>" or "err <description>".
#include <capnp/schema-loader.h>
#include <capnp/schema.capnp.h>
#include <capnp/serialize.h>
#include <kj/io.h>
#include <fcntl.h>
#include <unistd.h>
#include <cstdio>
#include <string>
int main(int argc, char **argv) {
  int fd = open(argv[1], O_RDONLY);
  std::string in;
  char buf[65536];
  ssize_t n;
  while ((n = read(fd, buf, sizeof buf)) > 0) in.append(buf, n);
  try {
    kj::ArrayInputStream ais(kj::arrayPtr((const kj::byte *)in.data(), in.size()));
    capnp::ReaderOptions opts;
    opts.nestingLimit = 1 << 30;
    capnp::InputStreamMessageReader r(ais, opts);
    auto req = r.getRoot<capnp::schema::CodeGeneratorRequest>();
    capnp::SchemaLoader loader;
    size_t k = 0;
    for (auto node : req.getNodes()) { loader.load(node); k++; }
    printf("ok %zu\n", k);
  } catch (kj::Exception &e) {
    std::string d = e.getDescription().cStr();
    for (auto &c : d) if (c == '\n') c = ' ';
    printf("err %s\n", d.c_str());
  }
}
