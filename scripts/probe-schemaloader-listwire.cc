/* Cap'n Proto 1.4.0 SchemaLoader results for superclass list shapes.
 * Writes test/fixtures/schema-parity/super-pad1.bin and the other
 * list-wire fixtures. Build it against Cap'n Proto 1.4.0.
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
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <string>
#include <vector>

namespace schema = capnp::schema;

static uint64_t rd(const uint8_t *p) {
  uint64_t v;
  memcpy(&v, p, 8);
  return v;
}

static void wr(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static std::vector<uint8_t> read_file(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) {
    perror(path);
    exit(1);
  }
  if (fseek(f, 0, SEEK_END) != 0)
    exit(1);
  long n = ftell(f);
  rewind(f);
  std::vector<uint8_t> b((size_t)n);
  if (fread(b.data(), 1, b.size(), f) != b.size())
    exit(1);
  fclose(f);
  return b;
}

static void write_file(const char *path, const std::vector<uint8_t> &b) {
  FILE *f = fopen(path, "wb");
  if (!f) {
    perror(path);
    exit(1);
  }
  if (fwrite(b.data(), 1, b.size(), f) != b.size())
    exit(1);
  fclose(f);
}

/* Flat message: one or more segments. sizes are in words. */
static std::vector<uint8_t> pack_flat(const std::vector<std::vector<uint8_t>> &segs) {
  uint32_t n = (uint32_t)segs.size();
  uint32_t hdr = 1u + n;
  if (hdr & 1u)
    hdr++;
  std::vector<uint8_t> out(hdr * 4u);
  uint32_t nm1 = n - 1u;
  memcpy(out.data(), &nm1, 4);
  for (uint32_t i = 0; i < n; i++) {
    uint32_t words = (uint32_t)(segs[i].size() / 8u);
    memcpy(out.data() + 4 + 4 * i, &words, 4);
  }
  for (uint32_t i = 0; i < n; i++)
    out.insert(out.end(), segs[i].begin(), segs[i].end());
  return out;
}

static std::vector<uint8_t> seg0_of(const std::vector<uint8_t> &flat) {
  uint32_t nm1;
  memcpy(&nm1, flat.data(), 4);
  uint32_t n = nm1 + 1u;
  uint32_t words;
  memcpy(&words, flat.data() + 4, 4);
  uint32_t hdr = 1u + n;
  if (hdr & 1u)
    hdr++;
  size_t off = (size_t)hdr * 4u;
  return std::vector<uint8_t>(flat.begin() + off, flat.begin() + off + (size_t)words * 8u);
}

static int find_word(std::vector<uint8_t> &seg, uint64_t want) {
  for (size_t i = 0; i + 8 <= seg.size(); i += 8) {
    if (rd(seg.data() + i) == want)
      return (int)(i / 8u);
  }
  return -1;
}

static void load_flat(const char *title, const std::vector<uint8_t> &flat) {
  printf("== %s ==\n", title);
  if (flat.size() % 8u)
    exit(1);
  kj::ArrayPtr<const capnp::word> words(reinterpret_cast<const capnp::word *>(flat.data()),
                                        flat.size() / 8u);
  capnp::FlatArrayMessageReader reader(words);
  schema::CodeGeneratorRequest::Reader req = reader.getRoot<schema::CodeGeneratorRequest>();
  capnp::SchemaLoader loader;
  uint32_t i = 0;
  for (auto node : req.getNodes()) {
    printf(" load[%u] id=%llu which=%u name=[%s]\n", i, (unsigned long long)node.getId(),
           (unsigned)node.which(), node.getDisplayName().cStr());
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
      printf("  tryGet id=%llu which=%u\n", (unsigned long long)node.getId(),
             (unsigned)s->getProto().which());
    } else {
      printf("  tryGet id=%llu MISSING\n", (unsigned long long)node.getId());
    }
  }
}

static void set_prefix(schema::Node::Builder n, const char *disp) {
  n.setDisplayName(disp);
  std::string s(disp);
  auto p = s.rfind(':');
  n.setDisplayNamePrefixLength(p == std::string::npos ? 0 : (uint32_t)(p + 1));
}

static void add_empty(schema::Node::Builder n, uint64_t id, const char *disp) {
  n.setId(id);
  set_prefix(n, disp);
  auto st = n.initStruct();
  st.setDataWordCount(0);
  st.setPointerCount(0);
  st.initFields(0);
}

static void add_iface(schema::Node::Builder n, uint64_t id, const char *disp, uint64_t sup) {
  n.setId(id);
  set_prefix(n, disp);
  auto ib = n.initInterface();
  auto methods = ib.initMethods(1);
  auto m = methods[0];
  m.setName("ping");
  m.setCodeOrder(0);
  m.setParamStructType(0x1111111111111111ull);
  m.setResultStructType(0x2222222222222222ull);
  auto sc = ib.initSuperclasses(1);
  sc[0].setId(sup);
}

static std::vector<uint8_t> builder_bytes(capnp::MallocMessageBuilder &b) {
  auto segs = b.getSegmentsForOutput();
  std::vector<std::vector<uint8_t>> parts;
  for (auto seg : segs) {
    std::vector<uint8_t> s(seg.size() * 8u);
    memcpy(s.data(), seg.begin(), s.size());
    parts.push_back(std::move(s));
  }
  return pack_flat(parts);
}

int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : ".";
  printf("capnp %d.%d.%d\n", CAPNP_VERSION_MAJOR, CAPNP_VERSION_MINOR, CAPNP_VERSION_MICRO);
  auto path = [&](const char *name) {
    std::string s(dir);
    if (!s.empty() && s.back() != '/')
      s.push_back('/');
    s += name;
    return s;
  };

  const uint64_t kList = 0x0000001600000049ull; /* esize 6, count 2, the super-p list */
  auto base = read_file(path("super-p.bin").c_str());
  auto seg = seg0_of(base);
  int at = find_word(seg, kList);
  if (at < 0) {
    fprintf(stderr, "list word missing\n");
    return 1;
  }

  auto save = [&](const char *name, const std::vector<uint8_t> &flat) {
    write_file(path(name).c_str(), flat);
    load_flat(name, flat);
  };

  {
    auto s = seg;
    s.insert(s.end(), 8, 0);
    save("super-pad1.bin", pack_flat({s}));
  }
  {
    auto s = seg;
    s.insert(s.end(), 64, 0);
    save("super-pad8.bin", pack_flat({s}));
  }
  {
    auto s = seg;
    /* Bit list, count 0. getList rejects it before any superclass id. */
    uint64_t w = 1ull | (1ull << 32); /* list, esize BIT, count 0, off 0 */
    wr(s.data() + (size_t)at * 8u, w);
    save("super-bit.bin", pack_flat({s}));
  }
  {
    auto s = seg;
    /* Eight-byte elements over the composite body: tag, then id 12289. */
    uint64_t w = 1ull | ((uint64_t)18 << 2) | (5ull << 32) | (2ull << 35);
    wr(s.data() + (size_t)at * 8u, w);
    save("super-w8.bin", pack_flat({s}));
  }
  {
    auto s = seg;
    /* Composite list whose body is past the segment. */
    uint64_t w = 1ull | ((uint64_t)0x100000 << 2) | (7ull << 32) | (2ull << 35);
    wr(s.data() + (size_t)at * 8u, w);
    save("super-loob.bin", pack_flat({s}));
  }
  {
    /* Pointer list of count 1 whose only element is a far pointer to an
     * empty struct. 1.4.0 follows it and keeps the interface. A reader
     * that requires the element word itself to be a near struct does not. */
    auto s = seg;
    uint64_t w = 1ull | ((uint64_t)18 << 2) | (6ull << 32) | (1ull << 35);
    wr(s.data() + (size_t)at * 8u, w);
    wr(s.data() + 47 * 8, 2ull | (1ull << 32));
    std::vector<uint8_t> land(16, 0);
    /* Zero-size struct. Its brand is empty. */
    wr(land.data(), 0);
    save("super-c1.bin", pack_flat({s, land}));
  }
  {
    /* The published count-1 file: element size 6, count 1, tag intact,
     * segment not extended. Live 1.4.0 omits the interface. */
    auto s = seg;
    uint64_t w = 1ull | ((uint64_t)18 << 2) | (6ull << 32) | (1ull << 35);
    wr(s.data() + (size_t)at * 8u, w);
    save("super-v2.bin", pack_flat({s}));
  }
  {
    auto s = seg;
    uint64_t w = 2ull | (5ull << 32); /* far, segment 5 */
    wr(s.data() + (size_t)at * 8u, w);
    save("super-fmiss.bin", pack_flat({s}));
  }
  {
    auto s = seg;
    uint64_t w = 2ull | (1ull << 32); /* far, segment 1, which has no words */
    wr(s.data() + (size_t)at * 8u, w);
    save("super-fzero.bin", pack_flat({s, {}}));
  }
  {
    /* Far landing is the esize-6 list. Its first element's struct does
     * not fit, the same miss as super-p. */
    std::vector<uint8_t> body(5 * 8u);
    uint64_t lp = 1ull | (1ull << 2) | (6ull << 32) | (2ull << 35);
    wr(body.data(), lp);
    memcpy(body.data() + 16, seg.data() + 47 * 8, 24);
    auto s = seg;
    wr(s.data() + (size_t)at * 8u, 2ull | (1ull << 32));
    save("super-far.bin", pack_flat({s, body}));
  }
  {
    std::vector<uint8_t> pad(16);
    wr(pad.data(), 2ull | (2ull << 32));             /* far to segment 2 */
    wr(pad.data() + 8, 1ull | (6ull << 32) | (2ull << 35)); /* list tag */
    std::vector<uint8_t> body(3 * 8u);
    memcpy(body.data(), seg.data() + 47 * 8, 24);
    auto s = seg;
    wr(s.data() + (size_t)at * 8u, 2ull | 4ull | (1ull << 32)); /* double far, seg 1 */
    save("super-dfar.bin", pack_flat({s, pad, body}));
  }

  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    auto nodes = req.initNodes(2);
    add_iface(nodes[0], 12290, "probe.capnp:BadIface", 12289);
    add_empty(nodes[1], 12290, "probe.capnp:Later");
    auto flat = builder_bytes(b);
    auto parts = seg0_of(flat);
    /* The only composite list of word count 2 is the superclass list. */
    int hit = -1;
    for (size_t i = 0; i + 8 <= parts.size(); i += 8) {
      uint64_t w = rd(parts.data() + i);
      if ((w & 3ull) == 1ull && ((w >> 32) & 7ull) == 7ull && (w >> 35) == 2ull)
        hit = (int)(i / 8u);
    }
    if (hit < 0) {
      fprintf(stderr, "bit-later list missing\n");
      return 1;
    }
    wr(parts.data() + (size_t)hit * 8u, 1ull | (1ull << 32));
    /* builder_bytes may be multi-segment; this request is one segment. */
    auto out = pack_flat({parts});
    save("super-blat.bin", out);
  }

  {
    capnp::MallocMessageBuilder b;
    auto req = b.initRoot<schema::CodeGeneratorRequest>();
    const uint32_t N = 1025;
    auto nodes = req.initNodes(N);
    for (uint32_t i = 0; i < N; i++) {
      char name[64];
      snprintf(name, sizeof(name), "probe.capnp:S%u", i);
      add_empty(nodes[i], 1000ull + i, name);
    }
    auto flat = builder_bytes(b);
    write_file(path("super-n1025.bin").c_str(), flat);
    kj::ArrayPtr<const capnp::word> words(reinterpret_cast<const capnp::word *>(flat.data()),
                                          flat.size() / 8u);
    capnp::FlatArrayMessageReader reader(words);
    auto root = reader.getRoot<schema::CodeGeneratorRequest>();
    capnp::SchemaLoader loader;
    uint32_t ok = 0, threw = 0;
    for (auto node : root.getNodes()) {
      try {
        loader.load(node);
        ok++;
      } catch (const kj::Exception &) {
        threw++;
      }
    }
    int a = 0, z = 0;
    KJ_IF_MAYBE(sa, loader.tryGet(1000)) { a = 1; }
    KJ_IF_MAYBE(sz, loader.tryGet(2024)) { z = 1; }
    printf("== super-n1025.bin == ok=%u threw=%u try1000=%d try2024=%d bytes=%zu\n", ok, threw, a,
           z, flat.size());
  }
  return 0;
}
