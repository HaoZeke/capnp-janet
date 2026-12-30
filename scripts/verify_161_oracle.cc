/* Build the schema requests and the expected wires for test_verify_161.
 * Link against Cap'n Proto 1.6.1. The C test then checks this library
 * against the files this program writes.
 *
 *   g++ -std=c++17 -O2 -o /tmp/verify_161_oracle scripts/verify_161_oracle.cc \
 *     $(pkg-config --cflags --libs capnp)
 */
#include <capnp/dynamic.h>
#include <capnp/message.h>
#include <capnp/schema-loader.h>
#include <capnp/schema.capnp.h>
#include <capnp/serialize.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <kj/exception.h>

static void die(const char *m) {
  fprintf(stderr, "verify_161_oracle: %s\n", m);
  exit(1);
}

static void set_name(capnp::schema::Node::Builder node, const char *name) {
  node.setDisplayName(name);
  node.setDisplayNamePrefixLength(0);
}

static void init_struct(capnp::schema::Node::Struct::Builder st, uint16_t dw,
                        uint16_t pw) {
  st.setDataWordCount(dw);
  st.setPointerCount(pw);
  st.setPreferredListEncoding(capnp::schema::ElementSize::EMPTY);
  st.setDiscriminantCount(0);
  st.setDiscriminantOffset(0);
  st.setIsGroup(false);
}

static void add_slot(capnp::schema::Field::Builder f, const char *name,
                     uint16_t code, uint32_t offset, int kind) {
  f.setName(name);
  f.setCodeOrder(code);
  f.setDiscriminantValue(capnp::schema::Field::NO_DISCRIMINANT);
  auto slot = f.initSlot();
  slot.setOffset(offset);
  slot.setHadExplicitDefault(false);
  if (kind == 0) {
    slot.getType().setUint64();
    slot.getDefaultValue().setUint64(0);
  } else {
    slot.getType().setVoid();
    slot.getDefaultValue().setVoid();
  }
  f.getOrdinal().setImplicit();
}

static void add_group_field(capnp::schema::Field::Builder f, const char *name,
                            uint64_t id) {
  f.setName(name);
  f.setCodeOrder(0);
  f.setDiscriminantValue(capnp::schema::Field::NO_DISCRIMINANT);
  f.initGroup().setTypeId(id);
  f.getOrdinal().setImplicit();
}

static void write_req(const char *path, capnp::MallocMessageBuilder &msg) {
  auto words = capnp::messageToFlatArray(msg);
  FILE *fp = fopen(path, "wb");
  if (!fp)
    die(path);
  if (fwrite(words.begin(), sizeof(capnp::word), words.size(), fp) != words.size())
    die("write");
  fclose(fp);
}

enum { ACT_NONE = 0, ACT_U64 = 1, ACT_NEST = 2, ACT_GROUP = 3 };

static void expect_line(FILE *fp, const char *file, const char *type,
                        const char *text, capnp::SchemaLoader &loader,
                        uint64_t id, int act, uint64_t value) {
  fprintf(fp, "%s\t%s\t%s\t", file, type, text);
  kj::Maybe<capnp::Schema> got;
  try {
    got = loader.get(id);
  } catch (const kj::Exception &) {
    fprintf(fp, "err\n");
    return;
  }
  auto schema = KJ_REQUIRE_NONNULL(got).asStruct();
  try {
    capnp::MallocMessageBuilder mb;
    auto root = mb.initRoot<capnp::DynamicStruct>(schema);
    if (act == ACT_U64)
      root.set("x", value);
    else if (act == ACT_GROUP)
      root.get("g").as<capnp::DynamicStruct>().set("x", value);
    else if (act == ACT_NEST)
      root.get("mid").as<capnp::DynamicStruct>().get("inner").as<capnp::DynamicStruct>().set(
          "x", value);
    auto words = capnp::messageToFlatArray(mb);
    auto p = reinterpret_cast<const uint8_t *>(words.begin());
    size_t n = words.size() * sizeof(capnp::word);
    fprintf(fp, "ok\t");
    for (size_t i = 0; i < n; i++)
      fprintf(fp, "%02x", p[i]);
    fprintf(fp, "\n");
  } catch (const kj::Exception &e) {
    fprintf(stderr, "%s encode: %s\n", type, e.getDescription().cStr());
    fprintf(fp, "err\n");
  }
}

static void load_all(capnp::SchemaLoader &loader,
                     capnp::schema::CodeGeneratorRequest::Reader req) {
  for (auto node : req.getNodes()) {
    try {
      loader.load(node);
    } catch (const kj::Exception &) {
    }
  }
}

int main(int argc, char **argv) {
  if (argc != 2)
    die("usage: verify_161_oracle outdir");
  if (mkdir(argv[1], 0755) != 0 && errno != EEXIST)
    die("mkdir");
  char path[512];
  snprintf(path, sizeof(path), "%s/expect.txt", argv[1]);
  FILE *exp = fopen(path, "w");
  if (!exp)
    die("expect");

  {
    capnp::MallocMessageBuilder msg;
    auto req = msg.initRoot<capnp::schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(1);
    auto n = nodes[0];
    n.setId(1);
    set_name(n, "Ok");
    auto st = n.initStruct();
    init_struct(st, 1, 0);
    add_slot(st.initFields(1)[0], "x", 0, 0, 0);
    snprintf(path, sizeof(path), "%s/offset-ok.bin", argv[1]);
    write_req(path, msg);
    capnp::SchemaLoader loader;
    load_all(loader, req);
    expect_line(exp, "offset-ok.bin", "Ok", "(x = 1)", loader, 1, ACT_U64, 1);
  }
  {
    capnp::MallocMessageBuilder msg;
    auto req = msg.initRoot<capnp::schema::CodeGeneratorRequest>();
    auto n = req.initNodes(1)[0];
    n.setId(2);
    set_name(n, "Bad");
    auto st = n.initStruct();
    init_struct(st, 1, 0);
    add_slot(st.initFields(1)[0], "x", 0, 0x03ffffffu, 0);
    snprintf(path, sizeof(path), "%s/offset-wrap.bin", argv[1]);
    write_req(path, msg);
    capnp::SchemaLoader loader;
    load_all(loader, req);
    expect_line(exp, "offset-wrap.bin", "Bad", "(x = 1)", loader, 2, ACT_NONE, 0);
  }
  {
    capnp::MallocMessageBuilder msg;
    auto req = msg.initRoot<capnp::schema::CodeGeneratorRequest>();
    auto n = req.initNodes(1)[0];
    n.setId(3);
    set_name(n, "VoidMax");
    auto st = n.initStruct();
    init_struct(st, 0, 0);
    add_slot(st.initFields(1)[0], "v", 0, 0xffffffffu, 1);
    snprintf(path, sizeof(path), "%s/void-max.bin", argv[1]);
    write_req(path, msg);
    capnp::SchemaLoader loader;
    load_all(loader, req);
    expect_line(exp, "void-max.bin", "VoidMax", "()", loader, 3, ACT_NONE, 0);
  }
  {
    capnp::MallocMessageBuilder msg;
    auto req = msg.initRoot<capnp::schema::CodeGeneratorRequest>();
    auto n = req.initNodes(1)[0];
    n.setId(4);
    set_name(n, "DiscBad");
    auto st = n.initStruct();
    init_struct(st, 1, 0);
    st.setDiscriminantCount(2);
    st.setDiscriminantOffset(0x80000000u);
    auto fields = st.initFields(2);
    add_slot(fields[0], "a", 0, 0, 1);
    fields[0].setDiscriminantValue(0);
    add_slot(fields[1], "b", 1, 0, 1);
    fields[1].setDiscriminantValue(1);
    snprintf(path, sizeof(path), "%s/disc-wrap.bin", argv[1]);
    write_req(path, msg);
    capnp::SchemaLoader loader;
    load_all(loader, req);
    expect_line(exp, "disc-wrap.bin", "DiscBad", "(a = void)", loader, 4, ACT_NONE, 0);
  }
  {
    capnp::MallocMessageBuilder msg;
    auto req = msg.initRoot<capnp::schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    auto outer = nodes[0];
    outer.setId(10);
    set_name(outer, "Outer");
    auto ost = outer.initStruct();
    init_struct(ost, 0, 0);
    add_group_field(ost.initFields(1)[0], "g", 11);
    auto g = nodes[1];
    g.setId(11);
    set_name(g, "Foreign");
    g.setScopeId(99);
    auto gst = g.initStruct();
    init_struct(gst, 1, 0);
    gst.setIsGroup(true);
    add_slot(gst.initFields(1)[0], "x", 0, 0, 0);
    snprintf(path, sizeof(path), "%s/group-mis-outer.bin", argv[1]);
    write_req(path, msg);
    capnp::SchemaLoader loader;
    load_all(loader, req);
    expect_line(exp, "group-mis-outer.bin", "Outer", "(g = (x = 1))", loader, 10,
                ACT_GROUP, 1);
  }
  {
    capnp::MallocMessageBuilder msg;
    auto req = msg.initRoot<capnp::schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    auto g = nodes[0];
    g.setId(11);
    set_name(g, "Foreign");
    g.setScopeId(99);
    auto gst = g.initStruct();
    init_struct(gst, 1, 0);
    gst.setIsGroup(true);
    add_slot(gst.initFields(1)[0], "x", 0, 0, 0);
    auto outer = nodes[1];
    outer.setId(10);
    set_name(outer, "Outer");
    auto ost = outer.initStruct();
    init_struct(ost, 0, 0);
    add_group_field(ost.initFields(1)[0], "g", 11);
    snprintf(path, sizeof(path), "%s/group-mis-group.bin", argv[1]);
    write_req(path, msg);
    capnp::SchemaLoader loader;
    load_all(loader, req);
    expect_line(exp, "group-mis-group.bin", "Outer", "(g = (x = 1))", loader, 10,
                ACT_GROUP, 1);
  }
  {
    capnp::MallocMessageBuilder msg;
    auto req = msg.initRoot<capnp::schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(3);
    auto outer = nodes[0];
    outer.setId(20);
    set_name(outer, "Outer");
    auto ost = outer.initStruct();
    init_struct(ost, 0, 0);
    add_group_field(ost.initFields(1)[0], "mid", 21);
    auto mid = nodes[1];
    mid.setId(21);
    set_name(mid, "Mid");
    mid.setScopeId(20);
    auto mst = mid.initStruct();
    init_struct(mst, 0, 0);
    mst.setIsGroup(true);
    add_group_field(mst.initFields(1)[0], "inner", 22);
    auto inner = nodes[2];
    inner.setId(22);
    set_name(inner, "Inner");
    inner.setScopeId(21);
    auto inner_st = inner.initStruct();
    init_struct(inner_st, 3, 0);
    inner_st.setIsGroup(true);
    add_slot(inner_st.initFields(1)[0], "x", 0, 2, 0);
    snprintf(path, sizeof(path), "%s/group-nest.bin", argv[1]);
    write_req(path, msg);
    capnp::SchemaLoader loader;
    load_all(loader, req);
    expect_line(exp, "group-nest.bin", "Outer", "(mid = (inner = (x = 7)))",
                loader, 20, ACT_NEST, 7);
  }
  fclose(exp);
  return 0;
}
