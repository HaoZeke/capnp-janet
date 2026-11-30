/* Writes short-scope and large void-superclass fixtures and prints what
 * SchemaLoader::load does with each. Link against Cap'n Proto 1.4.0.
 *
 * Compile it with g++ in C++17 mode using the capnp pkg-config flags,
 * then run it with the fixture directory as its only argument.
 */
#include <capnp/message.h>
#include <capnp/schema-loader.h>
#include <capnp/schema.capnp.h>
#include <capnp/serialize.h>
#include <kj/exception.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
namespace schema = capnp::schema;

static uint64_t rd(const uint8_t *p) {
  uint64_t v;
  memcpy(&v, p, 8);
  return v;
}
static void wr(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static void set_prefix(schema::Node::Builder n, const char *disp) {
  n.setDisplayName(disp);
  std::string s(disp);
  auto p = s.rfind(':');
  n.setDisplayNamePrefixLength(p == std::string::npos ? 0 : (uint32_t)(p + 1));
}

static std::vector<uint8_t> builder_bytes(capnp::MallocMessageBuilder &b) {
  auto segs = b.getSegmentsForOutput();
  std::vector<std::vector<uint8_t>> parts;
  for (auto seg : segs) {
    std::vector<uint8_t> s(seg.size() * 8u);
    memcpy(s.data(), seg.begin(), s.size());
    parts.push_back(std::move(s));
  }
  uint32_t n = (uint32_t)parts.size();
  uint32_t hdr = 1u + n;
  if (hdr & 1u)
    hdr++;
  std::vector<uint8_t> out(hdr * 4u);
  uint32_t nm1 = n - 1;
  memcpy(out.data(), &nm1, 4);
  for (uint32_t i = 0; i < n; i++) {
    uint32_t w = (uint32_t)(parts[i].size() / 8u);
    memcpy(out.data() + 4 + 4 * i, &w, 4);
  }
  for (auto &p : parts)
    out.insert(out.end(), p.begin(), p.end());
  return out;
}

static std::vector<uint8_t> seg0(const std::vector<uint8_t> &flat) {
  uint32_t nm1;
  memcpy(&nm1, flat.data(), 4);
  uint32_t n = nm1 + 1, words;
  memcpy(&words, flat.data() + 4, 4);
  uint32_t hdr = 1 + n;
  if (hdr & 1)
    hdr++;
  size_t off = (size_t)hdr * 4u;
  return std::vector<uint8_t>(flat.begin() + off, flat.begin() + off + (size_t)words * 8u);
}

static std::vector<uint8_t> pack1(const std::vector<uint8_t> &seg) {
  uint32_t words = (uint32_t)(seg.size() / 8u);
  std::vector<uint8_t> out(8);
  uint32_t z = 0;
  memcpy(out.data(), &z, 4);
  memcpy(out.data() + 4, &words, 4);
  out.insert(out.end(), seg.begin(), seg.end());
  return out;
}

static std::vector<uint8_t> pack2(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b) {
  std::vector<uint8_t> out(16);
  uint32_t nm1 = 1, wa = (uint32_t)(a.size() / 8u), wb = (uint32_t)(b.size() / 8u), pad = 0;
  memcpy(out.data(), &nm1, 4);
  memcpy(out.data() + 4, &wa, 4);
  memcpy(out.data() + 8, &wb, 4);
  memcpy(out.data() + 12, &pad, 4);
  out.insert(out.end(), a.begin(), a.end());
  out.insert(out.end(), b.begin(), b.end());
  return out;
}

static void load_flat(const char *title, const std::vector<uint8_t> &flat) {
  printf("== %s len %zu ==\n", title, flat.size());
  auto words = kj::arrayPtr(reinterpret_cast<const capnp::word *>(flat.data()), flat.size() / 8);
  capnp::FlatArrayMessageReader reader(words);
  auto req = reader.getRoot<schema::CodeGeneratorRequest>();
  capnp::SchemaLoader loader;
  uint32_t i = 0;
  for (auto node : req.getNodes()) {
    printf(" load[%u] id=%llu\n", i, (unsigned long long)node.getId());
    try {
      loader.load(node);
      printf("  OK which=%u\n", (unsigned)loader.get(node.getId()).getProto().which());
    } catch (const kj::Exception &e) {
      printf("  THROW %s\n", e.getDescription().cStr());
    }
    i++;
  }
  for (uint64_t id : {200ull, 12290ull}) {
    KJ_IF_MAYBE(s, loader.tryGet(id))
    printf(" try %llu which=%u\n", (unsigned long long)id, (unsigned)s->getProto().which());
    else printf(" try %llu MISSING\n", (unsigned long long)id);
  }
}

static void writef(const char *p, const std::vector<uint8_t> &b) {
  FILE *f = fopen(p, "wb");
  if (!f)
    return;
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
  printf("wrote %s %zu\n", p, b.size());
}

static void add_later(schema::Node::Builder n) {
  n.setId(200);
  set_prefix(n, "probe.capnp:Later");
  auto st = n.initStruct();
  st.setDataWordCount(1);
  st.setPointerCount(0);
  auto f = st.initFields(1)[0];
  f.setName("x");
  f.setCodeOrder(0);
  f.getOrdinal().setExplicit(0);
  auto slot = f.initSlot();
  slot.initType().setUint32();
  slot.initDefaultValue().setUint32(0);
}

static void add_iface(schema::Node::Builder n, uint64_t super_id) {
  n.setId(12290);
  set_prefix(n, "probe.capnp:BadIface");
  auto ib = n.initInterface();
  ib.initMethods(0);
  auto sc = ib.initSuperclasses(1);
  sc[0].setId(super_id);
  auto scopes = sc[0].initBrand().initScopes(1);
  scopes[0].setScopeId(200);
  scopes[0].initBind(1)[0].initType().initAnyPointer();
}

/* scopeId word whose preceding word is the inline-composite element tag. */
static int find_scope(std::vector<uint8_t> &seg) {
  for (size_t i = 8; i + 8 <= seg.size(); i += 8) {
    if (rd(seg.data() + i) != 200)
      continue;
    uint64_t tag = rd(seg.data() + i - 8);
    /* Scope's data section is scopeId plus the discriminant, two words.
     * A superclass id sits behind a one-word tag and must not match. */
    if ((tag & 3ull) == 0ull && ((uint32_t)tag >> 2) == 1u &&
        ((tag >> 32) & 0xffffu) == 2u)
      return (int)(i / 8);
  }
  return -1;
}

static uint64_t bit_list(void) { return 1ull | (1ull << 32); }

static void set_dw(std::vector<uint8_t> &seg, int tag, uint32_t dw) {
  uint64_t t = rd(seg.data() + tag * 8);
  t = (t & ~((uint64_t)0xffff << 32)) | ((uint64_t)dw << 32);
  wr(seg.data() + tag * 8, t);
}

static std::vector<uint8_t> brand_seg(int later_first) {
  capnp::MallocMessageBuilder b;
  auto req = b.initRoot<schema::CodeGeneratorRequest>();
  auto nodes = req.initNodes(2);
  if (later_first) {
    add_later(nodes[0]);
    add_iface(nodes[1], 400);
  } else {
    add_iface(nodes[0], 200);
    add_later(nodes[1]);
  }
  return seg0(builder_bytes(b));
}

/* Lengthen the interface node's pointer section so the traversal limit
 * charges a void superclass list to the copied targets. */
static void inflate(std::vector<uint8_t> &seg, int void_word, int extra) {
  int listw = -1;
  for (size_t i = 0; i + 8 <= seg.size(); i += 8) {
    uint64_t w = rd(seg.data() + i);
    if ((w & 3ull) == 1ull && ((w >> 32) & 7ull) == 7ull && (int)(i / 8) != void_word) {
      listw = (int)(i / 8);
      break;
    }
  }
  uint64_t lw = rd(seg.data() + listw * 8);
  int32_t off = (int32_t)(((uint32_t)lw >> 2) & 0x3fffffffu);
  if (off & 0x20000000)
    off -= 0x40000000;
  int tag = listw + 1 + off;
  uint64_t tw = rd(seg.data() + tag * 8);
  uint32_t dw = (uint32_t)((tw >> 32) & 0xffffu);
  uint32_t pw = (uint32_t)((tw >> 48) & 0xffffu);
  int pstart = tag + 1 + (int)dw;
  int insert_at = pstart + (int)pw;
  for (int pi = pstart; pi < insert_at; pi++) {
    uint64_t w = rd(seg.data() + pi * 8);
    if ((w & 3ull) == 0ull || (w & 3ull) == 2ull)
      continue;
    int32_t o = (int32_t)(((uint32_t)w >> 2) & 0x3fffffffu);
    if (o & 0x20000000)
      o -= 0x40000000;
    if (pi + 1 + o >= insert_at) {
      o += extra;
      uint32_t uo = (uint32_t)o & 0x3fffffffu;
      w = (w & ~((uint64_t)0x3fffffffu << 2)) | ((uint64_t)uo << 2);
      wr(seg.data() + pi * 8, w);
    }
  }
  uint32_t cnt = (uint32_t)(lw >> 35) + (uint32_t)extra;
  lw = (lw & ((1ull << 35) - 1ull)) | ((uint64_t)cnt << 35);
  wr(seg.data() + listw * 8, lw);
  tw = (tw & ~((uint64_t)0xffff << 48)) | ((uint64_t)(pw + (uint32_t)extra) << 48);
  wr(seg.data() + tag * 8, tw);
  seg.insert(seg.begin() + insert_at * 8, (size_t)extra * 8u, 0);
}

int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : "test/fixtures/schema-parity";
  auto save = [&](const char *name, const std::vector<uint8_t> &flat) {
    load_flat(name, flat);
    writef((std::string(dir) + "/" + name + ".bin").c_str(), flat);
  };

  {
    auto seg = brand_seg(1);
    int scope = find_scope(seg);
    int tag = scope - 1;
    set_dw(seg, tag, 0);
    wr(seg.data() + scope * 8, bit_list());
    save("scope-d0-bit", pack1(seg));
  }
  {
    auto seg = brand_seg(1);
    int scope = find_scope(seg);
    set_dw(seg, scope - 1, 1);
    wr(seg.data() + (scope + 1) * 8, bit_list());
    save("scope-d1-bit", pack1(seg));
  }
  {
    auto seg = brand_seg(1);
    int scope = find_scope(seg);
    set_dw(seg, scope - 1, 1);
    wr(seg.data() + (scope + 1) * 8, 1ull | (0x100000ull << 2) | (2ull << 32) | (1ull << 35));
    save("scope-d1-oob", pack1(seg));
  }
  {
    auto seg = brand_seg(1);
    int scope = find_scope(seg);
    set_dw(seg, scope - 1, 1);
    wr(seg.data() + (scope + 1) * 8, 2ull | (1ull << 32));
    save("scope-d1-far0", pack2(seg, {}));
  }
  {
    auto seg = brand_seg(1);
    int scope = find_scope(seg);
    set_dw(seg, scope - 1, 1);
    wr(seg.data() + (scope + 1) * 8, 2ull | (1ull << 32));
    std::vector<uint8_t> pad(8);
    wr(pad.data(), bit_list());
    save("scope-d1-farbit", pack2(seg, pad));
  }
  {
    auto seg = brand_seg(1);
    int scope = find_scope(seg);
    int tag = scope - 1;
    int lp = -1;
    for (size_t i = 0; i + 8 <= seg.size(); i += 8) {
      uint64_t w = rd(seg.data() + i);
      if ((w & 3ull) != 1ull)
        continue;
      int32_t raw = (int32_t)((uint32_t)w >> 2);
      if (raw & (1 << 29))
        raw |= ~((1 << 30) - 1);
      if ((int)(i / 8) + 1 + raw == tag)
        lp = (int)(i / 8);
    }
    set_dw(seg, tag, 1);
    wr(seg.data() + (scope + 1) * 8, bit_list());
    uint64_t body = 2;
    std::vector<uint8_t> far(4 * 8);
    wr(far.data(), 1ull | (7ull << 32) | (body << 35));
    wr(far.data() + 8, 4ull | (1ull << 32) | (1ull << 48));
    wr(far.data() + 16, 200);
    wr(far.data() + 24, bit_list());
    wr(seg.data() + lp * 8, 2ull | (1ull << 32));
    save("scope-far-bit", pack2(seg, far));
  }
  {
    auto seg = brand_seg(1);
    int scope = find_scope(seg);
    int tag = scope - 1;
    int lp = -1;
    for (size_t i = 0; i + 8 <= seg.size(); i += 8) {
      uint64_t w = rd(seg.data() + i);
      if ((w & 3ull) != 1ull)
        continue;
      int32_t raw = (int32_t)((uint32_t)w >> 2);
      if (raw & (1 << 29))
        raw |= ~((1 << 30) - 1);
      if ((int)(i / 8) + 1 + raw == tag)
        lp = (int)(i / 8);
    }
    set_dw(seg, tag, 1);
    wr(seg.data() + (scope + 1) * 8, bit_list());
    std::vector<uint8_t> far(5 * 8);
    wr(far.data(), 2ull | ((uint64_t)2 << 3) | (1ull << 32));
    wr(far.data() + 8, 1ull | (7ull << 32) | (2ull << 35));
    wr(far.data() + 16, 4ull | (1ull << 32) | (1ull << 48));
    wr(far.data() + 24, 200);
    wr(far.data() + 32, bit_list());
    wr(seg.data() + lp * 8, 6ull | (1ull << 32));
    save("scope-dfar-bit", pack2(seg, far));
  }
  {
    /* The interface and the struct share an id. The brand throw drops
     * the interface before that id is kept, so the struct still loads. */
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_iface(nodes[0], 400);
    nodes[0].setId(200);
    add_later(nodes[1]);
    auto seg = seg0(builder_bytes(b));
    int scope = find_scope(seg);
    set_dw(seg, scope - 1, 1);
    wr(seg.data() + (scope + 1) * 8, bit_list());
    save("scope-sameid-bit", pack1(seg));
  }
  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(1);
    nodes[0].setId(12290);
    set_prefix(nodes[0], "probe.capnp:BadIface");
    auto ib = nodes[0].initInterface();
    ib.initMethods(0);
    ib.initSuperclasses(1)[0].setId(400);
    auto seg = seg0(builder_bytes(b));
    int hit = -1;
    for (size_t i = 0; i + 8 <= seg.size(); i += 8) {
      uint64_t w = rd(seg.data() + i);
      if ((w & 3ull) == 1ull && ((w >> 32) & 7ull) == 7ull)
        hit = (int)(i / 8);
    }
    inflate(seg, hit, 15);
    for (uint64_t count : {8388575ull, 8388576ull, 8388594ull}) {
      wr(seg.data() + hit * 8, 1ull | (count << 35));
      char name[64];
      snprintf(name, sizeof(name), "super-void%llu", (unsigned long long)count);
      save(name, pack1(seg));
    }
  }
  return 0;
}
