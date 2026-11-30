/* Read a capnp 1.4.0 CodeGeneratorRequest for schema-loader-probe.capnp
 * and write schema-loader-probe.bin. The node list and each mutation are
 * in the comment block of that schema: file node omitted, ids 0x1001
 * through 0xA001, display name probe.capnp:<name> with prefix 12,
 * implicit ordinals, empty preferredListEncoding, parent counts left at
 * the values from before requireStructSize, and BadIface's superclass
 * rewritten to NotIface.
 */
#include <capnp/message.h>
#include <capnp/schema.capnp.h>
#include <capnp/serialize.h>

#include <kj/io.h>

#include <fcntl.h>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace schema = capnp::schema;

enum Ty { TY_VOID, TY_U32, TY_U64, TY_TEXT, TY_LIST, TY_GROUP };

struct Fld {
  const char *name;
  uint16_t code;
  int disc;
  Ty ty;
  uint32_t offset;
  uint64_t id;
};

struct Nd {
  uint64_t id;
  const char *name;
  uint64_t scope;
  int iface;
  int group;
  uint16_t dw;
  uint16_t pw;
  uint16_t ndisc;
  uint64_t super_id;
  int nf;
  Fld f[2];
};

/* Parent data and pointer counts are the counts stored on the node.
 * requireStructSize raises them when the group is loaded. */
static const Nd k_nodes[] = {
    {0x1001, "WideParent", 0, 0, 0, 0, 0, 0, 0, 1,
     {{"g", 0, -1, TY_GROUP, 0, 0x1002}}},
    {0x1002, "WideParent.g", 0x1001, 0, 1, 1, 0, 0, 0, 1,
     {{"x", 0, -1, TY_U64, 0, 0}}},
    {0x2001, "PtrParent", 0, 0, 0, 0, 0, 0, 0, 1,
     {{"g", 0, -1, TY_GROUP, 0, 0x2002}}},
    {0x2002, "PtrParent.g", 0x2001, 0, 1, 0, 1, 0, 0, 1,
     {{"t", 0, -1, TY_TEXT, 0, 0}}},
    {0x3001, "NotIface", 0, 0, 0, 0, 0, 0, 0, 0, {}},
    {0x3002, "BadIface", 0, 1, 0, 0, 0, 0, 0x3001, 0, {}},
    {0x3003, "GoodIface", 0, 1, 0, 0, 0, 0, 0, 0, {}},
    {0x4001, "Keep", 0, 0, 0, 1, 0, 0, 0, 1,
     {{"x", 0, -1, TY_U32, 0, 0}}},
    {0x5001, "NestOuter", 0, 0, 0, 0, 0, 0, 0, 1,
     {{"mid", 0, -1, TY_GROUP, 0, 0x5002}}},
    {0x5002, "NestOuter.mid", 0x5001, 0, 1, 0, 0, 0, 0, 1,
     {{"inner", 0, -1, TY_GROUP, 0, 0x5003}}},
    {0x5003, "NestOuter.mid.inner", 0x5002, 0, 1, 1, 0, 0, 0, 1,
     {{"x", 0, -1, TY_U64, 0, 0}}},
    {0x6001, "DataPtr", 0, 0, 0, 1, 0, 0, 0, 2,
     {{"a", 0, -1, TY_U64, 0, 0}, {"g", 1, -1, TY_GROUP, 0, 0x6002}}},
    {0x6002, "DataPtr.g", 0x6001, 0, 1, 0, 1, 0, 0, 1,
     {{"t", 0, -1, TY_TEXT, 0, 0}}},
    {0x7001, "Sib", 0, 0, 0, 0, 0, 0, 0, 2,
     {{"g1", 0, -1, TY_GROUP, 0, 0x7002},
      {"g2", 1, -1, TY_GROUP, 0, 0x7003}}},
    {0x7002, "Sib.g1", 0x7001, 0, 1, 1, 0, 0, 0, 1,
     {{"x", 0, -1, TY_U64, 0, 0}}},
    {0x7003, "Sib.g2", 0x7001, 0, 1, 0, 1, 0, 0, 1,
     {{"t", 0, -1, TY_TEXT, 0, 0}}},
    {0x8001, "GUnion", 0, 0, 0, 1, 0, 2, 0, 2,
     {{"n", 0, 0, TY_VOID, 0, 0}, {"g", 1, 1, TY_GROUP, 0, 0x8002}}},
    {0x8002, "GUnion.g", 0x8001, 0, 1, 0, 1, 0, 0, 1,
     {{"t", 0, -1, TY_TEXT, 0, 0}}},
    {0x9001, "Deep", 0, 0, 0, 0, 0, 0, 0, 1,
     {{"mid", 0, -1, TY_GROUP, 0, 0x9002}}},
    {0x9002, "Deep.mid", 0x9001, 0, 1, 0, 0, 0, 0, 1,
     {{"inner", 0, -1, TY_GROUP, 0, 0x9003}}},
    {0x9003, "Deep.mid.inner", 0x9002, 0, 1, 1, 1, 0, 0, 2,
     {{"x", 0, -1, TY_U64, 0, 0}, {"t", 1, -1, TY_TEXT, 0, 0}}},
    {0xA001, "Hold", 0, 0, 0, 0, 1, 0, 0, 1,
     {{"items", 0, -1, TY_LIST, 0, 0x7001}}},
};

static void die(const char *msg) {
  fprintf(stderr, "gen-schema-loader-probe: %s\n", msg);
  exit(1);
}

static std::string textOf(capnp::Text::Reader t) {
  return std::string(t.cStr(), t.size());
}

static std::string shortName(capnp::Text::Reader t) {
  std::string s = textOf(t);
  std::string::size_type p = s.rfind(':');
  if (p == std::string::npos)
    return s;
  return s.substr(p + 1);
}

static schema::Node::Reader need(schema::CodeGeneratorRequest::Reader req,
                                 const char *name) {
  int hits = 0;
  schema::Node::Reader found;
  for (auto n : req.getNodes()) {
    if (shortName(n.getDisplayName()) == name) {
      hits++;
      found = n;
    }
  }
  if (hits != 1)
    die(name);
  return found;
}

static void needField(schema::Node::Reader n, const char *name) {
  if (!n.isStruct())
    die(name);
  for (auto f : n.getStruct().getFields()) {
    if (textOf(f.getName()) == name)
      return;
  }
  die(name);
}

static void check(schema::CodeGeneratorRequest::Reader req) {
  int files = 0, rest = 0;
  for (auto n : req.getNodes()) {
    if (n.isFile())
      files++;
    else
      rest++;
  }
  if (files != 1 || rest != (int)(sizeof(k_nodes) / sizeof(k_nodes[0])))
    die("compiled request node count");
  for (const Nd &nd : k_nodes) {
    auto n = need(req, nd.name);
    if (nd.iface) {
      if (!n.isInterface())
        die(nd.name);
      continue;
    }
    if (!n.isStruct())
      die(nd.name);
    for (int i = 0; i < nd.nf; i++)
      needField(n, nd.f[i].name);
  }
  auto bad = need(req, "BadIface");
  auto good = need(req, "GoodIface");
  auto supers = bad.getInterface().getSuperclasses();
  if (supers.size() != 1 || supers[0].getId() != good.getId())
    die("BadIface superclass");
  auto notIface = need(req, "NotIface");
  if (!notIface.isStruct())
    die("NotIface");
}

static void setDefault(schema::Value::Builder v, Ty ty) {
  switch (ty) {
  case TY_VOID:
    v.setVoid();
    break;
  case TY_U32:
    v.setUint32(0);
    break;
  case TY_U64:
    v.setUint64(0);
    break;
  case TY_TEXT:
    v.setText(capnp::Text::Reader());
    break;
  case TY_LIST:
    v.initList();
    break;
  case TY_GROUP:
    break;
  }
}

static void setType(schema::Type::Builder t, Ty ty, uint64_t id) {
  switch (ty) {
  case TY_VOID:
    t.setVoid();
    break;
  case TY_U32:
    t.setUint32();
    break;
  case TY_U64:
    t.setUint64();
    break;
  case TY_TEXT:
    t.setText();
    break;
  case TY_LIST:
    t.initList().initElementType().initStruct().setTypeId(id);
    break;
  case TY_GROUP:
    break;
  }
}

static void emitOne(schema::Node::Builder n, const Nd &nd) {
  std::string disp = std::string("probe.capnp:") + nd.name;
  n.setId(nd.id);
  n.setDisplayName(disp);
  n.setDisplayNamePrefixLength(12);
  if (nd.scope)
    n.setScopeId(nd.scope);
  if (nd.iface) {
    auto iface = n.initInterface();
    if (nd.super_id)
      iface.initSuperclasses(1)[0].setId(nd.super_id);
    return;
  }
  auto st = n.initStruct();
  st.setDataWordCount(nd.dw);
  st.setPointerCount(nd.pw);
  if (nd.group)
    st.setIsGroup(true);
  if (nd.ndisc)
    st.setDiscriminantCount(nd.ndisc);
  if (!nd.nf)
    return;
  auto fields = st.initFields((unsigned)nd.nf);
  for (int i = 0; i < nd.nf; i++) {
    const Fld &f = nd.f[i];
    auto fb = fields[i];
    fb.setName(f.name);
    fb.setCodeOrder(f.code);
    if (f.disc >= 0)
      fb.setDiscriminantValue((uint16_t)f.disc);
    if (f.ty == TY_GROUP) {
      fb.initGroup().setTypeId(f.id);
      continue;
    }
    auto slot = fb.initSlot();
    slot.setOffset(f.offset);
    setType(slot.initType(), f.ty, f.id);
    setDefault(slot.initDefaultValue(), f.ty);
  }
}

static void emit(void) {
  capnp::MallocMessageBuilder message;
  auto out = message.initRoot<schema::CodeGeneratorRequest>();
  unsigned n = (unsigned)(sizeof(k_nodes) / sizeof(k_nodes[0]));
  auto nodes = out.initNodes(n);
  for (unsigned i = 0; i < n; i++)
    emitOne(nodes[i], k_nodes[i]);
  kj::FdOutputStream outFd(1);
  capnp::writeMessage(outFd, message);
}

int main(int argc, char **argv) {
  if (argc != 2)
    die("usage: gen-schema-loader-probe request.bin");
  kj::AutoCloseFd fd(open(argv[1], O_RDONLY));
  if (fd.get() < 0)
    die("open request");
  capnp::StreamFdMessageReader reader(kj::mv(fd));
  auto req = reader.getRoot<schema::CodeGeneratorRequest>();
  check(req);
  emit();
  return 0;
}
