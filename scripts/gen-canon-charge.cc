/* Print Cap'n Proto 1.4.0 AnyStruct::canonicalize results for the
 * traversal cases in test/test_doc_bounds.c. Build it with
 * scripts/gen-canon-charge.sh. The capnp on PATH must be 1.4.0.
 * Root list rows also print MessageBuilder::setRoot of an AnyPointer
 * copy, which is the path a list root takes.
 */
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <kj/exception.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>

static void store64(uint8_t *p, uint64_t w) {
  for (int i = 0; i < 8; i++)
    p[i] = (uint8_t)(w >> (8 * i));
}

static uint64_t make_struct(int32_t off, uint16_t dw, uint16_t pw) {
  uint64_t w = ((uint64_t)((uint32_t)off & 0x3fffffffu) << 2);
  w |= ((uint64_t)dw << 32);
  w |= ((uint64_t)pw << 48);
  return w;
}

static uint64_t make_list(int32_t off, int esize, uint32_t count) {
  uint64_t w = 1ull | ((uint64_t)((uint32_t)off & 0x3fffffffu) << 2);
  w |= ((uint64_t)(esize & 7) << 32);
  w |= ((uint64_t)(count & 0x1fffffffu) << 35);
  return w;
}

static uint64_t make_far(int two, uint32_t off, uint32_t seg) {
  uint64_t w = 2ull;
  if (two)
    w |= 4ull;
  w |= ((uint64_t)(off & 0x1fffffffu) << 3);
  w |= ((uint64_t)seg << 32);
  return w;
}

struct Seg {
  std::vector<capnp::word> words;
};

static void run_struct(const char *name, uint64_t limit, const std::vector<Seg> &segs) {
  kj::Array<kj::ArrayPtr<const capnp::word>> views = kj::heapArray<kj::ArrayPtr<const capnp::word>>(segs.size());
  for (size_t i = 0; i < segs.size(); i++)
    views[i] = kj::arrayPtr(segs[i].words.data(), segs[i].words.size());
  capnp::ReaderOptions opts;
  opts.traversalLimitInWords = limit;
  try {
    capnp::SegmentArrayMessageReader reader(views, opts);
    kj::Array<capnp::word> out = reader.getRoot<capnp::AnyStruct>().canonicalize();
    printf("OK %s words=%zu hex=", name, out.size());
    const uint8_t *b = reinterpret_cast<const uint8_t *>(out.begin());
    size_t n = out.size() * 8;
    size_t show = n > 32 ? 32 : n;
    for (size_t i = 0; i < show; i++)
      printf("%02x", b[i]);
    if (n > show)
      printf("...(%zu)", n);
    printf("\n");
  } catch (const kj::Exception &e) {
    kj::StringPtr msg = e.getDescription();
    const char *s = msg.cStr();
    const char *kind = "OTHER";
    if (strstr(s, "traversal limit"))
      kind = "TRAVERSAL";
    else if (strstr(s, "deeply-nested"))
      kind = "DEPTH";
    else if (strstr(s, "out-of-bounds") || strstr(s, "out of bounds"))
      kind = "BOUNDS";
    else if (strstr(s, "Schema mismatch"))
      kind = "KIND";
    printf("%s %s\n", kind, name);
  }
}

static Seg words_from(const uint8_t *bytes, size_t nbytes) {
  Seg s;
  s.words.resize(nbytes / 8);
  memcpy(s.words.data(), bytes, nbytes);
  return s;
}

static Seg one(uint64_t w) {
  uint8_t b[8];
  store64(b, w);
  return words_from(b, 8);
}

static void near_list(const char *name, int esize, uint32_t count, int body, uint64_t limit) {
  size_t n = (size_t)body + 2;
  std::vector<uint8_t> raw(n * 8, 0);
  store64(raw.data(), make_struct(0, 0, 1));
  store64(raw.data() + 8, make_list(0, esize, count));
  std::vector<Seg> segs;
  segs.push_back(words_from(raw.data(), raw.size()));
  run_struct(name, limit, segs);
}

static void near_zcomp(const char *name, uint32_t n, uint64_t limit) {
  uint8_t raw[24];
  memset(raw, 0, sizeof raw);
  store64(raw, make_struct(0, 0, 1));
  store64(raw + 8, make_list(0, 7, 0));
  store64(raw + 16, make_struct((int32_t)n, 0, 0));
  std::vector<Seg> segs;
  segs.push_back(words_from(raw, 24));
  run_struct(name, limit, segs);
}

static void data1_void(const char *name, uint32_t n) {
  uint8_t raw[24];
  memset(raw, 0, sizeof raw);
  store64(raw, make_struct(0, 1, 1));
  store64(raw + 16, make_list(0, 0, n));
  std::vector<Seg> segs;
  segs.push_back(words_from(raw, 24));
  run_struct(name, 8388608, segs);
}

static void dfar_void(const char *name, uint32_t n) {
  uint8_t s0[16], s1[16], s2[8];
  memset(s0, 0, sizeof s0);
  memset(s1, 0, sizeof s1);
  memset(s2, 0, sizeof s2);
  store64(s0, make_struct(0, 0, 1));
  store64(s0 + 8, make_far(1, 0, 1));
  store64(s1, make_far(0, 0, 2));
  store64(s1 + 8, make_list(0, 0, n));
  std::vector<Seg> segs;
  segs.push_back(words_from(s0, 16));
  segs.push_back(words_from(s1, 16));
  segs.push_back(words_from(s2, 8));
  run_struct(name, 8388608, segs);
}

static void dfar_zcomp(const char *name, uint32_t n) {
  uint8_t s0[16], s1[16], s2[8];
  memset(s0, 0, sizeof s0);
  memset(s1, 0, sizeof s1);
  memset(s2, 0, sizeof s2);
  store64(s0, make_struct(0, 0, 1));
  store64(s0 + 8, make_far(1, 0, 1));
  store64(s1, make_far(0, 0, 2));
  store64(s1 + 8, make_list(0, 7, 0));
  store64(s2, make_struct((int32_t)n, 0, 0));
  std::vector<Seg> segs;
  segs.push_back(words_from(s0, 16));
  segs.push_back(words_from(s1, 16));
  segs.push_back(words_from(s2, 8));
  run_struct(name, 8388608, segs);
}

static void dfar_body(const char *name, int esize, uint32_t count, int body, uint64_t limit) {
  uint8_t s0[16], s1[16];
  std::vector<uint8_t> s2((body ? (size_t)body : 1u) * 8, 0);
  memset(s0, 0, sizeof s0);
  memset(s1, 0, sizeof s1);
  store64(s0, make_struct(0, 0, 1));
  store64(s0 + 8, make_far(1, 0, 1));
  store64(s1, make_far(0, 0, 2));
  store64(s1 + 8, make_list(0, esize, count));
  std::vector<Seg> segs;
  segs.push_back(words_from(s0, 16));
  segs.push_back(words_from(s1, 16));
  segs.push_back(words_from(s2.data(), s2.size()));
  run_struct(name, limit, segs);
}

static void sfar_body(const char *name, int esize, uint32_t count, int body, uint64_t limit) {
  uint8_t s0[16];
  std::vector<uint8_t> s1(((size_t)body + 1) * 8, 0);
  memset(s0, 0, sizeof s0);
  store64(s0, make_struct(0, 0, 1));
  store64(s0 + 8, make_far(0, 0, 1));
  store64(s1.data(), make_list(0, esize, count));
  std::vector<Seg> segs;
  segs.push_back(words_from(s0, 16));
  segs.push_back(words_from(s1.data(), s1.size()));
  run_struct(name, limit, segs);
}

static void trail(void) {
  uint8_t raw[32] = {
      0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00,
      0xf0, 0xff, 0xff, 0x01, 0x00, 0x00, 0x00, 0x00};
  std::vector<Seg> segs;
  segs.push_back(words_from(raw, 32));
  run_struct("trail zcomp 8388604", 8388608, segs);
}

static void root_list(const char *name, const std::vector<Seg> &segs, uint64_t limit) {
  kj::Array<kj::ArrayPtr<const capnp::word>> views =
      kj::heapArray<kj::ArrayPtr<const capnp::word>>(segs.size());
  for (size_t i = 0; i < segs.size(); i++)
    views[i] = kj::arrayPtr(segs[i].words.data(), segs[i].words.size());
  capnp::ReaderOptions opts;
  opts.traversalLimitInWords = limit;
  try {
    capnp::SegmentArrayMessageReader reader(views, opts);
    capnp::MallocMessageBuilder builder;
    builder.setRoot(reader.getRoot<capnp::AnyPointer>());
    kj::ArrayPtr<const kj::ArrayPtr<const capnp::word>> out = builder.getSegmentsForOutput();
    printf("SETROOT_OK %s segs=%zu words0=%zu hex=", name, out.size(),
           out.size() ? out[0].size() : 0);
    if (out.size()) {
      const uint8_t *b = reinterpret_cast<const uint8_t *>(out[0].begin());
      size_t n = out[0].size() * 8;
      size_t show = n > 24 ? 24 : n;
      for (size_t i = 0; i < show; i++)
        printf("%02x", b[i]);
    }
    printf("\n");
  } catch (const kj::Exception &e) {
    kj::StringPtr msg = e.getDescription();
    const char *s = msg.cStr();
    const char *kind = strstr(s, "traversal limit") ? "TRAVERSAL" : "OTHER";
    printf("SETROOT_%s %s\n", kind, name);
  }
  try {
    capnp::SegmentArrayMessageReader reader(views, opts);
    (void)reader.getRoot<capnp::AnyStruct>().canonicalize();
    printf("ANYSTRUCT_OK %s\n", name);
  } catch (const kj::Exception &e) {
    kj::StringPtr msg = e.getDescription();
    printf("ANYSTRUCT_THROW %s msg=%s\n", name, msg.cStr());
  }
}

int main() {
  near_list("near void 45", 0, 45, 0, 48);
  near_list("near void 46", 0, 46, 0, 48);
  near_list("near void 47", 0, 47, 0, 48);
  near_list("near void 8388605", 0, 8388605, 0, 8388608);
  near_list("near void 8388606", 0, 8388606, 0, 8388608);
  near_list("near void 8388607", 0, 8388607, 0, 8388608);
  near_zcomp("near zcomp 44 lim48", 44, 48);
  near_zcomp("near zcomp 45 lim48", 45, 48);
  near_zcomp("near zcomp 46 lim48", 46, 48);
  for (uint32_t n = 40; n <= 50; n++) {
    char buf[64];
    snprintf(buf, sizeof buf, "sweep zcomp %u lim48", n);
    near_zcomp(buf, n, 48);
  }
  near_zcomp("near zcomp 8388604", 8388604, 8388608);
  near_zcomp("near zcomp 8388605", 8388605, 8388608);
  near_zcomp("near zcomp 8388606", 8388606, 8388608);
  data1_void("data1 void 8388604", 8388604);
  data1_void("data1 void 8388605", 8388605);
  data1_void("data1 void 8388606", 8388606);
  data1_void("data1 void 8388607", 8388607);
  dfar_void("dfar void 8388602", 8388602);
  dfar_void("dfar void 8388603", 8388603);
  dfar_void("dfar void 8388604", 8388604);
  dfar_zcomp("dfar zcomp 8388601", 8388601);
  dfar_zcomp("dfar zcomp 8388602", 8388602);
  dfar_zcomp("dfar zcomp 8388603", 8388603);
  trail();
  near_list("near byte 360", 2, 360, 45, 48);
  near_list("near byte 368", 2, 368, 46, 48);
  near_list("near eight 45", 5, 45, 45, 48);
  near_list("near eight 46", 5, 46, 46, 48);
  near_list("near ptr 45", 6, 45, 45, 48);
  near_list("near ptr 46", 6, 46, 46, 48);
  near_list("near bit 2880", 1, 2880, 45, 48);
  near_list("near bit 2944", 1, 2944, 46, 48);
  struct Item {
    const char *name;
    int es;
    uint32_t count;
    int body;
  };
  Item items[] = {
      {"byte", 2, 336, 42}, {"byte", 2, 344, 43}, {"byte", 2, 352, 44},
      {"bit", 1, 2688, 42}, {"bit", 1, 2752, 43}, {"bit", 1, 2816, 44},
      {"two", 3, 168, 42},  {"two", 3, 172, 43},  {"two", 3, 176, 44},
      {"four", 4, 84, 42},  {"four", 4, 86, 43},  {"four", 4, 88, 44},
      {"eight", 5, 42, 42}, {"eight", 5, 43, 43}, {"eight", 5, 44, 44},
      {"ptr", 6, 42, 42},   {"ptr", 6, 43, 43},   {"ptr", 6, 44, 44},
  };
  for (auto &it : items) {
    char buf[80];
    snprintf(buf, sizeof buf, "dfar %s %u body %d", it.name, it.count, it.body);
    dfar_body(buf, it.es, it.count, it.body, 48);
  }
  sfar_body("sfar byte 352 body 44", 2, 352, 44, 48);
  sfar_body("sfar byte 360 body 45", 2, 360, 45, 48);
  sfar_body("sfar void 8388604", 0, 8388604, 0, 8388608);
  sfar_body("sfar void 8388605", 0, 8388605, 0, 8388608);

  {
    uint8_t b[8];
    store64(b, make_list(0, 0, 8388606));
    std::vector<Seg> segs;
    segs.push_back(words_from(b, 8));
    root_list("root void 8388606", segs, 8388608);
    store64(b, make_list(0, 0, 8388607));
    segs[0] = words_from(b, 8);
    root_list("root void 8388607", segs, 8388608);
  }
  {
    uint8_t raw[16];
    memset(raw, 0, sizeof raw);
    store64(raw, make_list(0, 7, 0));
    store64(raw + 8, make_struct(8388605, 0, 0));
    std::vector<Seg> segs;
    segs.push_back(words_from(raw, 16));
    root_list("root zcomp 8388605", segs, 8388608);
    store64(raw + 8, make_struct(8388606, 0, 0));
    segs[0] = words_from(raw, 16);
    root_list("root zcomp 8388606", segs, 8388608);
  }
  return 0;
}
