/* Cap'n Proto 1.4.0 SchemaLoader results for the superclass fixtures.
 * test/fixtures/schema-parity/super-*.bin is what this writes.
 *
 * Compile it with g++ in C++17 mode using the capnp pkg-config flags,
 * then run it with the fixture directory as its only argument.
 */
#include <capnp/message.h>
#include <capnp/schema-loader.h>
#include <capnp/schema.capnp.h>
#include <capnp/serialize.h>
#include <kj/exception.h>

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <string>

namespace schema = capnp::schema;

static uint64_t rd(const capnp::word *w) {
  uint64_t v;
  memcpy(&v, w, 8);
  return v;
}

static void wr(capnp::word *w, uint64_t v) {
  memcpy(reinterpret_cast<char *>(w), &v, 8);
}

static void set_prefix(schema::Node::Builder n, const char *disp) {
  n.setDisplayName(disp);
  std::string s(disp);
  auto p = s.rfind(':');
  n.setDisplayNamePrefixLength(p == std::string::npos ? 0 : (uint32_t)(p + 1));
}

static void add_uint32_void(schema::Node::Builder n, uint64_t id, const char *disp) {
  n.setId(id);
  set_prefix(n, disp);
  auto st = n.initStruct();
  st.setDataWordCount(1);
  st.setPointerCount(0);
  auto fields = st.initFields(1);
  auto f = fields[0];
  f.setName("x");
  f.setCodeOrder(0);
  f.getOrdinal().setExplicit(0);
  auto slot = f.initSlot();
  slot.initType().setUint32();
  slot.initDefaultValue().setVoid();
}

static void add_empty(schema::Node::Builder n, uint64_t id, const char *disp) {
  n.setId(id);
  set_prefix(n, disp);
  auto st = n.initStruct();
  st.setDataWordCount(0);
  st.setPointerCount(0);
  st.initFields(0);
}

static void add_iface(schema::Node::Builder n, uint64_t id, const char *disp,
                      const uint64_t *supers, int nsupers) {
  n.setId(id);
  set_prefix(n, disp);
  auto ib = n.initInterface();
  auto methods = ib.initMethods(1);
  auto m = methods[0];
  m.setName("ping");
  m.setCodeOrder(0);
  m.setParamStructType(0x1111111111111111ull);
  m.setResultStructType(0x2222222222222222ull);
  auto sc = ib.initSuperclasses(nsupers);
  for (int i = 0; i < nsupers; i++)
    sc[i].setId(supers[i]);
}

static void add_iface_bad_order(schema::Node::Builder n, uint64_t id, const char *disp) {
  n.setId(id);
  set_prefix(n, disp);
  auto ib = n.initInterface();
  auto methods = ib.initMethods(1);
  auto m = methods[0];
  m.setName("ping");
  m.setCodeOrder(1);
  m.setParamStructType(0x1111111111111111ull);
  m.setResultStructType(0x2222222222222222ull);
  ib.initSuperclasses(0);
}

static void add_iface_nongeneric(schema::Node::Builder n, uint64_t id, const char *disp,
                                 uint64_t super_id) {
  n.setId(id);
  set_prefix(n, disp);
  n.setIsGeneric(false);
  auto params = n.initParameters(1);
  params[0].setName("T");
  auto ib = n.initInterface();
  ib.initMethods(0);
  auto sc = ib.initSuperclasses(1);
  sc[0].setId(super_id);
}

static void add_file(schema::Node::Builder n, uint64_t id, const char *disp) {
  n.setId(id);
  set_prefix(n, disp);
  n.setFile();
}

static void add_const(schema::Node::Builder n, uint64_t id, const char *disp) {
  n.setId(id);
  set_prefix(n, disp);
  auto c = n.initConst();
  c.initType().setVoid();
  c.initValue().setVoid();
}

static void add_ann(schema::Node::Builder n, uint64_t id, const char *disp) {
  n.setId(id);
  set_prefix(n, disp);
  n.initAnnotation().initType().setVoid();
}

static void add_enum_ok(schema::Node::Builder n, uint64_t id, const char *disp) {
  n.setId(id);
  set_prefix(n, disp);
  auto e = n.initEnum();
  auto ens = e.initEnumerants(1);
  ens[0].setName("a");
  ens[0].setCodeOrder(0);
}

static void add_enum_bad(schema::Node::Builder n, uint64_t id, const char *disp) {
  n.setId(id);
  set_prefix(n, disp);
  auto e = n.initEnum();
  auto ens = e.initEnumerants(1);
  ens[0].setName("b");
  ens[0].setCodeOrder(1);
}

static void load_all(const char *title, schema::CodeGeneratorRequest::Reader req) {
  printf("== %s ==\n", title);
  capnp::SchemaLoader loader;
  uint32_t i = 0;
  for (auto node : req.getNodes()) {
    printf(" load[%u] id=%llu which=%u name=[%s]\n", i,
           (unsigned long long)node.getId(), (unsigned)node.which(),
           node.getDisplayName().cStr());
    try {
      loader.load(node);
      printf("  OK\n");
    } catch (const kj::Exception &e) {
      printf("  THROW [%s]\n", e.getDescription().cStr());
    }
    i++;
  }
  for (auto node : req.getNodes()) {
    KJ_IF_MAYBE(s, loader.tryGet(node.getId())) {
      auto proto = s->getProto();
      printf("  tryGet id=%llu which=%u name=[%s]\n",
             (unsigned long long)node.getId(), (unsigned)proto.which(),
             proto.getDisplayName().cStr());
    } else {
      printf("  tryGet id=%llu MISSING\n", (unsigned long long)node.getId());
    }
  }
}

static void write_req(const char *path, capnp::MallocMessageBuilder &b) {
  int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
  if (fd < 0) {
    perror(path);
    exit(1);
  }
  capnp::writeMessageToFd(fd, b);
  close(fd);
  printf("wrote %s\n", path);
}

/* The superclass list is the inline-composite list whose word count is 2. */
static int find_super_list(kj::ArrayPtr<const kj::ArrayPtr<const capnp::word>> segs,
                           int *seg_o, size_t *idx_o) {
  for (int s = 0; s < (int)segs.size(); s++) {
    auto seg = segs[s];
    for (size_t i = 0; i < seg.size(); i++) {
      uint64_t w = rd(seg.begin() + i);
      if ((w & 3ull) != 1ull)
        continue;
      uint32_t es = (uint32_t)(w >> 32) & 7u;
      uint32_t cnt = (uint32_t)(w >> 35);
      if (es == 7 && cnt == 2) {
        *seg_o = s;
        *idx_o = i;
        return 1;
      }
    }
  }
  return 0;
}

static void patch_esize6(capnp::MallocMessageBuilder &b) {
  auto segs = b.getSegmentsForOutput();
  int seg = -1;
  size_t idx = 0;
  if (!find_super_list(segs, &seg, &idx)) {
    fprintf(stderr, "superclass list not found\n");
    exit(1);
  }
  capnp::word *mut = const_cast<capnp::word *>(segs[seg].begin());
  uint64_t w = rd(mut + idx);
  w = (w & ~(7ull << 32)) | (6ull << 32);
  wr(mut + idx, w);
}

static void patch_tag_count(capnp::MallocMessageBuilder &b) {
  auto segs = b.getSegmentsForOutput();
  int seg = -1;
  size_t idx = 0;
  if (!find_super_list(segs, &seg, &idx)) {
    fprintf(stderr, "superclass list not found\n");
    exit(1);
  }
  capnp::word *mut = const_cast<capnp::word *>(segs[seg].begin());
  uint64_t w = rd(mut + idx);
  uint32_t lo = (uint32_t)w;
  int32_t raw = (int32_t)(lo >> 2);
  if (raw & (1 << 29))
    raw |= ~((1 << 30) - 1);
  size_t target = (size_t)((int64_t)idx + 1 + raw);
  wr(mut + target, rd(mut + target) + 4);
}

/* Node.which is the uint16 at byte 12 of the struct. The file node's
 * data word after the id holds displayNamePrefixLength 12 in the low
 * half; the discriminant in the high half is what we set to 7. */
static void patch_which7(capnp::MallocMessageBuilder &b, uint64_t id) {
  auto segs = b.getSegmentsForOutput();
  int n = 0;
  for (size_t s = 0; s < segs.size(); s++) {
    auto seg = segs[s];
    for (size_t i = 0; i + 1 < seg.size(); i++) {
      if (rd(seg.begin() + i) != id)
        continue;
      uint64_t next = rd(seg.begin() + i + 1);
      if ((next & 0xffffffffull) != 12)
        continue;
      next = (next & ~(0xffffull << 32)) | (7ull << 32);
      wr(const_cast<capnp::word *>(seg.begin()) + i + 1, next);
      n++;
    }
  }
  if (n != 1) {
    fprintf(stderr, "which patch hit %d\n", n);
    exit(1);
  }
}

int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : ".";
  printf("capnp %d.%d.%d\n", CAPNP_VERSION_MAJOR, CAPNP_VERSION_MINOR,
         CAPNP_VERSION_MICRO);
  auto path = [&](const char *name) {
    std::string s(dir);
    if (!s.empty() && s.back() != '/')
      s.push_back('/');
    s += name;
    return s;
  };
  const uint64_t kS = 12289;
  const uint64_t kI = 12290;

  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_uint32_void(nodes[0], kS, "probe.capnp:Broken");
    uint64_t sup = kS;
    add_iface(nodes[1], kI, "probe.capnp:BadIface", &sup, 1);
    load_all("A", req.asReader());
    write_req(path("super-a.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    uint64_t sup = kS;
    add_iface(nodes[0], kI, "probe.capnp:BadIface", &sup, 1);
    add_empty(nodes[1], kS, "probe.capnp:NotIface");
    load_all("B", req.asReader());
    write_req(path("super-b.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_empty(nodes[0], kS, "probe.capnp:NotIface");
    uint64_t sup = kS;
    add_iface(nodes[1], kI, "probe.capnp:BadIface", &sup, 1);
    load_all("C", req.asReader());
    write_req(path("super-c.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_iface(nodes[0], kS, "probe.capnp:Base", nullptr, 0);
    uint64_t sup = kS;
    add_iface(nodes[1], kI, "probe.capnp:Child", &sup, 1);
    load_all("D", req.asReader());
    write_req(path("super-d.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_iface_bad_order(nodes[0], kS, "probe.capnp:BadIface");
    add_empty(nodes[1], kS, "probe.capnp:NotIface");
    load_all("E", req.asReader());
    write_req(path("super-e.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_iface_nongeneric(nodes[0], kI, "probe.capnp:BadIface", 777);
    add_empty(nodes[1], 777, "probe.capnp:Later");
    load_all("N", req.asReader());
    write_req(path("super-n.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_file(nodes[0], 400, "probe.capnp:FileN");
    uint64_t sup = 400;
    add_iface(nodes[1], 200, "probe.capnp:BadIface", &sup, 1);
    load_all("F", req.asReader());
    write_req(path("super-f.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_const(nodes[0], 400, "probe.capnp:ConstN");
    uint64_t sup = 400;
    add_iface(nodes[1], 200, "probe.capnp:BadIface", &sup, 1);
    load_all("K", req.asReader());
    write_req(path("super-k.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_ann(nodes[0], 400, "probe.capnp:AnnN");
    uint64_t sup = 400;
    add_iface(nodes[1], 200, "probe.capnp:BadIface", &sup, 1);
    load_all("Ann", req.asReader());
    write_req(path("super-ann.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_file(nodes[0], 400, "probe.capnp:UnkN");
    uint64_t sup = 400;
    add_iface(nodes[1], 200, "probe.capnp:BadIface", &sup, 1);
    patch_which7(b, 400);
    load_all("U", req.asReader());
    write_req(path("super-u.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_empty(nodes[0], kS, "probe.capnp:NotIface");
    uint64_t sup = kS;
    add_iface(nodes[1], kI, "probe.capnp:BadIface", &sup, 1);
    patch_esize6(b);
    load_all("P", req.asReader());
    write_req(path("super-p.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_empty(nodes[0], kS, "probe.capnp:NotIface");
    uint64_t sup = kS;
    add_iface(nodes[1], kI, "probe.capnp:BadIface", &sup, 1);
    patch_tag_count(b);
    load_all("T", req.asReader());
    write_req(path("super-t.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_iface(nodes[0], kS, "probe.capnp:BadIface", nullptr, 0);
    add_uint32_void(nodes[1], kS, "probe.capnp:Broken");
    load_all("IB", req.asReader());
    write_req(path("super-ib.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_enum_ok(nodes[0], 500, "probe.capnp:OkEnum");
    nodes[1].setId(kI);
    set_prefix(nodes[1], "probe.capnp:BadIface");
    auto ib = nodes[1].initInterface();
    ib.initMethods(0);
    auto sc = ib.initSuperclasses(1);
    sc[0].setId(kS);
    auto scopes = sc[0].initBrand().initScopes(1);
    scopes[0].setScopeId(500);
    auto binds = scopes[0].initBind(1);
    binds[0].initType().initStruct().setTypeId(500);
    load_all("BR", req.asReader());
    write_req(path("super-br.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_enum_bad(nodes[0], kS, "probe.capnp:BadEnum");
    add_empty(nodes[1], kS, "probe.capnp:Later");
    load_all("EN", req.asReader());
    write_req(path("super-en.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_enum_ok(nodes[0], kS, "probe.capnp:OkEnum");
    uint64_t sup = kS;
    add_iface(nodes[1], kI, "probe.capnp:BadIface", &sup, 1);
    load_all("ES", req.asReader());
    write_req(path("super-es.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    uint64_t sup = kS;
    add_iface(nodes[0], kI, "probe.capnp:Child", &sup, 1);
    add_iface(nodes[1], kS, "probe.capnp:Base", nullptr, 0);
    load_all("CB", req.asReader());
    write_req(path("super-cb.bin").c_str(), b);
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(3);
    add_empty(nodes[0], 50, "probe.capnp:Real");
    nodes[1].setId(kI);
    set_prefix(nodes[1], "probe.capnp:BadIface");
    auto ib = nodes[1].initInterface();
    ib.initMethods(0);
    auto sc = ib.initSuperclasses(2);
    sc[0].setId(777);
    sc[1].setId(50);
    add_empty(nodes[2], 777, "probe.capnp:Later");
    load_all("MS", req.asReader());
    write_req(path("super-ms.bin").c_str(), b);
  }
  return 0;
}
