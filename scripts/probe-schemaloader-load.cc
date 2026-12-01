/* SchemaLoader::load oracle against Cap'n Proto 1.4.0.
 *
 * The load reader reaches each node and calls SchemaLoader::load.
 * A printed name comes from a second message, or from the schema
 * object load returned, which is the copy.
 *
 * pkg-config must be 1.4.0.
 *
 *   `c++ -std=c++14 probe-schemaloader-load.cc $(pkg-config --cflags --libs capnp)`
 *   `./probe-schemaloader-load rows  test/fixtures/schema-parity`
 *   `./probe-schemaloader-load one   test/fixtures/schema-parity/super-c.bin`
 *   `./probe-schemaloader-load sweep test/fixtures/schema-parity`
 *   `./probe-schemaloader-load slack test/fixtures/schema-parity`
 *   `./probe-schemaloader-load body  test/fixtures/schema-parity`
 *   `./probe-schemaloader-load zcomp test/fixtures/schema-parity`
 */
#include <capnp/message.h>
#include <capnp/schema-loader.h>
#include <capnp/schema.capnp.h>
#include <capnp/serialize.h>
#include <kj/exception.h>

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

namespace schema = capnp::schema;

static std::vector<uint8_t> read_file(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) {
    perror(path);
    exit(2);
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    perror(path);
    exit(2);
  }
  long n = ftell(f);
  if (n < 0) {
    perror(path);
    exit(2);
  }
  rewind(f);
  std::vector<uint8_t> b((size_t)n);
  if (n && fread(b.data(), 1, b.size(), f) != b.size()) {
    fprintf(stderr, "short read %s\n", path);
    exit(2);
  }
  fclose(f);
  return b;
}

static std::vector<capnp::word> words_of(const uint8_t *b, size_t n) {
  std::vector<capnp::word> w((n + 7) / 8);
  if (n)
    memcpy(w.data(), b, n);
  return w;
}

static std::string first_line(const kj::Exception &e) {
  std::string s = e.getDescription().cStr();
  size_t nl = s.find('\n');
  if (nl != std::string::npos)
    s.resize(nl);
  if (s.size() > 220)
    s.resize(220);
  return s;
}

static std::string leaf_name(const std::string &full) {
  size_t c = full.rfind(':');
  if (c == std::string::npos)
    return full;
  return full.substr(c + 1);
}

/* Names from a second message. A failure to read one name does not
 * touch the load message. */
static kj::ArrayPtr<const capnp::word> view_of(const std::vector<capnp::word> &words) {
  return kj::ArrayPtr<const capnp::word>(words.data(), words.size());
}

static std::vector<std::string> naming(const std::vector<capnp::word> &words) {
  std::vector<std::string> names;
  capnp::ReaderOptions wide;
  wide.traversalLimitInWords = 1ull << 31;
  try {
    capnp::FlatArrayMessageReader reader(view_of(words), wide);
    auto req = reader.getRoot<schema::CodeGeneratorRequest>();
    for (auto node : req.getNodes()) {
      try {
        names.push_back(leaf_name(node.getDisplayName().cStr()));
      } catch (const kj::Exception &) {
        names.push_back("?");
      }
    }
  } catch (const kj::Exception &) {
  }
  return names;
}

struct NodeOut {
  std::string name;
  int ok;
  unsigned which;
  std::string text;
};

/* load() is the only use of each node reader. */
static std::vector<NodeOut> load_only(const std::vector<capnp::word> &words,
                                      const std::vector<std::string> &names) {
  std::vector<NodeOut> out;
  capnp::ReaderOptions opt;
  opt.traversalLimitInWords = 8ull * 1024ull * 1024ull;
  try {
    capnp::FlatArrayMessageReader reader(view_of(words), opt);
    capnp::SchemaLoader loader;
    auto req = reader.getRoot<schema::CodeGeneratorRequest>();
    unsigned i = 0;
    for (auto node : req.getNodes()) {
      NodeOut row;
      row.name = i < names.size() ? names[i] : "?";
      row.ok = 0;
      row.which = 0;
      try {
        auto schema = loader.load(node);
        auto proto = schema.getProto();
        row.ok = 1;
        row.which = (unsigned)proto.which();
        row.text = leaf_name(proto.getDisplayName().cStr());
      } catch (const kj::Exception &e) {
        row.text = first_line(e);
      }
      out.push_back(row);
      i++;
    }
  } catch (const kj::Exception &e) {
    NodeOut row;
    row.name = "ROOT";
    row.ok = 0;
    row.which = 0;
    row.text = first_line(e);
    out.push_back(row);
  }
  return out;
}

static const NodeOut *find_name(const std::vector<NodeOut> &rows, const char *name) {
  for (size_t i = 0; i < rows.size(); i++) {
    if (rows[i].name == name)
      return &rows[i];
  }
  return NULL;
}

static void print_rows(const char *path, const std::vector<NodeOut> &rows) {
  for (size_t i = 0; i < rows.size(); i++) {
    const NodeOut &r = rows[i];
    if (r.ok)
      printf("row %s %u %s OK which=%u copy=%s\n", path, (unsigned)i,
             r.name.c_str(), r.which, r.text.c_str());
    else
      printf("row %s %u %s THROW %s\n", path, (unsigned)i, r.name.c_str(),
             r.text.c_str());
  }
}

static int patch_void(std::vector<uint8_t> &b, uint32_t from, uint32_t to) {
  int hits = 0;
  for (size_t i = 0; i + 8 <= b.size(); i += 8) {
    uint64_t w, nw;
    memcpy(&w, b.data() + i, 8);
    if ((w & 7ull) != 1ull || ((w >> 32) & 7ull) != 0ull)
      continue;
    if (((w >> 35) & 0x1fffffffull) != from)
      continue;
    nw = (w & ((1ull << 35) - 1ull)) | ((uint64_t)to << 35);
    if (hits == 0)
      memcpy(b.data() + i, &nw, 8);
    hits++;
  }
  return hits;
}

static int patch_exact(std::vector<uint8_t> &b, uint64_t from, uint64_t to) {
  int hits = 0;
  for (size_t i = 0; i + 8 <= b.size(); i += 8) {
    uint64_t w;
    memcpy(&w, b.data() + i, 8);
    if (w != from)
      continue;
    if (hits == 0)
      memcpy(b.data() + i, &to, 8);
    hits++;
  }
  return hits;
}

static void status_of(const NodeOut *n, const char *label) {
  if (!n) {
    printf(" %s absent", label);
    return;
  }
  if (n->ok)
    printf(" %s OK", label);
  else if (n->text.find("Exceeded message traversal limit") != std::string::npos)
    printf(" %s TRAV", label);
  else
    printf(" %s THROW", label);
}

struct Sweep {
  const char *file;
  uint32_t base;
  int zcomp;
  uint32_t lo;
  uint32_t hi;
};

/* High counts are rejected before the list body is walked. The scan
 * starts there and stops at the first count load keeps, so a kept
 * list is loaded once. */
static void sweep_one(const char *dir, const Sweep &form) {
  std::string path = std::string(dir) + "/" + form.file;
  auto orig = read_file(path.c_str());
  int drop = -1;
  for (uint32_t c = form.hi; c >= form.lo; c--) {
    auto buf = orig;
    int hits = form.zcomp ? patch_exact(buf, (uint64_t)form.base << 2, (uint64_t)c << 2)
                          : patch_void(buf, form.base, c);
    if (hits != 1) {
      printf("sweep %s %u PATCH %d\n", form.file, c, hits);
      fflush(stdout);
      if (c == 0)
        break;
      continue;
    }
    auto words = words_of(buf.data(), buf.size());
    auto names = naming(words);
    auto rows = load_only(words, names);
    const NodeOut *bad = find_name(rows, "BadIface");
    const NodeOut *later = find_name(rows, "Later");
    int trav = bad && !bad->ok &&
               bad->text.find("Exceeded message traversal limit") != std::string::npos;
    printf("sweep %s %u", form.file, c);
    status_of(bad, "BadIface");
    status_of(later, "Later");
    printf("\n");
    fflush(stdout);
    if (trav)
      drop = (int)c;
    else {
      printf("drop %s %d\n", form.file, drop);
      fflush(stdout);
      return;
    }
    if (c == 0)
      break;
  }
  printf("drop %s %d\n", form.file, drop);
  fflush(stdout);
}

static void run_sweep(const char *dir, const char *only) {
  static const Sweep forms[] = {
      {"super-void8388597.bin", 8388597u, 0, 8388592u, 8388600u},
      {"super-farvoid8388595.bin", 8388595u, 0, 8388590u, 8388598u},
      {"super-dfarvoid8388593.bin", 8388593u, 0, 8388588u, 8388596u},
      {"scope-inh-void8388577.bin", 8388577u, 0, 8388572u, 8388580u},
      {"scope-inh-farvoid8388577.bin", 8388577u, 0, 8388570u, 8388578u},
      {"super-zcomp8388584.bin", 8388584u, 1, 8388591u, 8388599u},
      {"super-farzcomp8388584.bin", 8388584u, 1, 8388589u, 8388597u},
      {"super-dfarzcomp8388583.bin", 8388583u, 1, 8388587u, 8388595u},
      {"scope-inh-zcomp8388577.bin", 8388577u, 1, 8388571u, 8388579u},
      {"ann-void.bin", 3u, 0, 8388584u, 8388592u},
      {"ann-farvoid.bin", 3u, 0, 8388582u, 8388590u},
      {"ann-dfarvoid.bin", 3u, 0, 8388580u, 8388588u},
      {"ann-farzcomp.bin", 3u, 1, 8388581u, 8388589u},
      {"super-padvoid8388582.bin", 8388582u, 0, 8388579u, 8388586u},
  };
  for (size_t f = 0; f < sizeof(forms) / sizeof(forms[0]); f++) {
    if (only && strcmp(only, forms[f].file) != 0)
      continue;
    sweep_one(dir, forms[f]);
  }
}

static uint64_t make_list(int es, uint32_t count) {
  return 1ull | ((uint64_t)(es & 7) << 32) | ((uint64_t)(count & 0x1fffffffu) << 35);
}

static uint64_t make_struct_tag(uint32_t count, uint16_t dw, uint16_t pw) {
  uint64_t w = ((uint64_t)(count & 0x3fffffffu) << 2);
  w |= ((uint64_t)dw << 32);
  w |= ((uint64_t)pw << 48);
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

static int value_far(const std::vector<uint8_t> &buf, std::vector<uint64_t> &seg0) {
  if (buf.size() < 8)
    return -1;
  uint32_t nseg_m1;
  memcpy(&nseg_m1, buf.data(), 4);
  uint32_t nseg = nseg_m1 + 1;
  if (nseg < 1 || nseg > 8)
    return -1;
  size_t off = 4;
  uint32_t sizes[8];
  for (uint32_t i = 0; i < nseg; i++) {
    memcpy(&sizes[i], buf.data() + off, 4);
    off += 4;
  }
  if ((nseg % 2u) == 0)
    off += 4;
  size_t data = off;
  if (sizes[0] == 0 || data + (size_t)sizes[0] * 8 > buf.size())
    return -1;
  seg0.assign(sizes[0], 0);
  memcpy(seg0.data(), buf.data() + data, (size_t)sizes[0] * 8);
  for (uint32_t i = 0; i < sizes[0]; i++) {
    uint64_t w = seg0[i];
    if ((w & 3ull) != 2ull)
      continue;
    uint32_t id = (uint32_t)(w >> 32);
    uint32_t woff = (uint32_t)((w >> 3) & 0x1fffffffu);
    int two = (int)((w >> 2) & 1ull);
    if (id == 0 || id >= nseg)
      continue;
    uint32_t need = woff + (two ? 2u : 1u);
    if (need > sizes[id])
      continue;
    size_t land_off = data;
    for (uint32_t j = 0; j < id; j++)
      land_off += (size_t)sizes[j] * 8;
    land_off += (size_t)woff * 8;
    if (land_off + (two ? 16u : 8u) > buf.size())
      continue;
    uint64_t land = 0, tag = 0;
    memcpy(&land, buf.data() + land_off, 8);
    if (two)
      memcpy(&tag, buf.data() + land_off + 8, 8);
    if (!two && (land & 3ull) == 1ull)
      return (int)i;
    if (two && (land & 3ull) == 2ull && (tag & 3ull) == 1ull)
      return (int)i;
  }
  return -1;
}

static std::vector<capnp::word> pack_comp(std::vector<uint64_t> seg0, int at, int mode,
                                         uint32_t words) {
  uint64_t list = make_list(7, words);
  uint64_t tag = make_struct_tag(1, 1, 0);
  uint32_t n0 = (uint32_t)seg0.size();
  uint32_t nseg, n1 = 0, n2 = 0, seglen;
  if (mode == 0) {
    nseg = 1;
    seglen = n0 + 1 + words;
    seg0[at] = list;
  } else if (mode == 1) {
    nseg = 2;
    n1 = 2 + words;
    seglen = n0;
    seg0[at] = make_far(0, 0, 1);
  } else {
    nseg = 3;
    n1 = 2;
    n2 = 1 + words;
    seglen = n0;
    seg0[at] = make_far(1, 0, 1);
  }
  uint32_t ntable = 1 + nseg;
  if (ntable % 2)
    ntable++;
  std::vector<uint8_t> out((size_t)ntable * 4 + ((size_t)seglen + n1 + n2) * 8, 0);
  uint32_t *table = (uint32_t *)out.data();
  table[0] = nseg - 1;
  table[1] = mode == 0 ? seglen : n0;
  if (nseg > 1)
    table[2] = n1;
  if (nseg == 3)
    table[3] = n2;
  size_t off = (size_t)ntable * 4;
  memcpy(out.data() + off, seg0.data(), (size_t)n0 * 8);
  off += (size_t)n0 * 8;
  if (mode == 0)
    memcpy(out.data() + off, &tag, 8);
  else if (mode == 1) {
    uint64_t head[2] = {list, tag};
    memcpy(out.data() + off, head, 16);
  } else {
    uint64_t pad[2] = {make_far(0, 0, 2), list};
    memcpy(out.data() + off, pad, 16);
    off += 16;
    memcpy(out.data() + off, &tag, 8);
  }
  return words_of(out.data(), out.size());
}

static std::vector<capnp::word> pack_body(std::vector<uint64_t> seg0, int at, int mode, int es,
                                         uint32_t words) {
  uint32_t count = words, n1, n2 = 0, nseg;
  uint64_t slot, list;
  if (es == 2)
    count = words * 8u;
  else if (es == 1)
    count = words * 64u;
  if (mode == 1) {
    nseg = 2;
    n1 = 1u + words;
    slot = make_far(0, 0, 1);
    list = make_list(es, count);
  } else {
    nseg = 3;
    n1 = 2;
    n2 = words;
    slot = make_far(1, 0, 1);
    list = make_list(es, count);
  }
  uint32_t n0 = (uint32_t)seg0.size();
  seg0[at] = slot;
  uint32_t ntable = 1u + nseg;
  if (ntable % 2u)
    ntable++;
  std::vector<uint8_t> out((size_t)ntable * 4 + ((size_t)n0 + n1 + n2) * 8, 0);
  uint32_t *table = (uint32_t *)out.data();
  table[0] = nseg - 1u;
  table[1] = n0;
  table[2] = n1;
  if (nseg == 3)
    table[3] = n2;
  size_t off = (size_t)ntable * 4;
  memcpy(out.data() + off, seg0.data(), (size_t)n0 * 8);
  off += (size_t)n0 * 8;
  if (mode == 1)
    memcpy(out.data() + off, &list, 8);
  else {
    uint64_t pad[2] = {make_far(0, 0, 2), list};
    memcpy(out.data() + off, pad, 16);
  }
  return words_of(out.data(), out.size());
}

static void run_slack(const char *dir) {
  auto file = read_file((std::string(dir) + "/ann-farvoid.bin").c_str());
  std::vector<uint64_t> seg0;
  int at = value_far(file, seg0);
  printf("slack at %d\n", at);
  static const char *names[] = {"near", "far", "dfar"};
  for (int mode = 0; mode < 3; mode++) {
    int drop = -1;
    for (uint32_t c = 4194298u; c >= 4194288u; c--) {
      auto words = pack_comp(seg0, at, mode, c);
      auto namesv = naming(words);
      auto rows = load_only(words, namesv);
      const NodeOut *bad = find_name(rows, "BadIface");
      printf("slack %s %u", names[mode], c);
      status_of(bad, "BadIface");
      printf("\n");
      fflush(stdout);
      int trav = bad && !bad->ok &&
                 bad->text.find("Exceeded message traversal limit") != std::string::npos;
      if (trav)
        drop = (int)c;
      else {
        printf("slack-drop %s %d\n", names[mode], drop);
        fflush(stdout);
        break;
      }
    }
  }
}

/* Zero-size inline composite. W is the claimed word count. E is the
 * element count in the tag. The segment holds the tag and W words, so
 * the bounds check sees the slack. */
static std::vector<capnp::word> pack_zcomp(std::vector<uint64_t> seg0, int at, int mode,
                                          uint32_t words, uint32_t elems) {
  uint64_t list = make_list(7, words);
  uint64_t tag = make_struct_tag(elems, 0, 0);
  uint32_t n0 = (uint32_t)seg0.size();
  uint32_t nseg, n1 = 0, n2 = 0, seglen;
  if (mode == 0) {
    nseg = 1;
    seglen = n0 + 1 + words;
    seg0[at] = list;
  } else if (mode == 1) {
    nseg = 2;
    n1 = 2 + words;
    seglen = n0;
    seg0[at] = make_far(0, 0, 1);
  } else {
    nseg = 3;
    n1 = 2;
    n2 = 1 + words;
    seglen = n0;
    seg0[at] = make_far(1, 0, 1);
  }
  uint32_t ntable = 1 + nseg;
  if (ntable % 2)
    ntable++;
  std::vector<uint8_t> out((size_t)ntable * 4 + ((size_t)seglen + n1 + n2) * 8, 0);
  uint32_t *table = (uint32_t *)out.data();
  table[0] = nseg - 1;
  table[1] = mode == 0 ? seglen : n0;
  if (nseg > 1)
    table[2] = n1;
  if (nseg == 3)
    table[3] = n2;
  size_t off = (size_t)ntable * 4;
  memcpy(out.data() + off, seg0.data(), (size_t)n0 * 8);
  off += (size_t)n0 * 8;
  if (mode == 0)
    memcpy(out.data() + off, &tag, 8);
  else if (mode == 1) {
    uint64_t head[2] = {list, tag};
    memcpy(out.data() + off, head, 16);
  } else {
    uint64_t pad[2] = {make_far(0, 0, 2), list};
    memcpy(out.data() + off, pad, 16);
    off += 16;
    memcpy(out.data() + off, &tag, 8);
  }
  return words_of(out.data(), out.size());
}

static void run_zcomp(const char *dir) {
  auto file = read_file((std::string(dir) + "/ann-farvoid.bin").c_str());
  std::vector<uint64_t> seg0;
  int at = value_far(file, seg0);
  static const char *names[] = {"near", "far", "dfar"};
  printf("zcomp at %d\n", at);
  for (uint32_t w = 0; w <= 3; w++) {
    for (int mode = 0; mode < 3; mode++) {
      int drop = -1;
      uint32_t hi = 8388592u - w;
      uint32_t lo = hi - 16u;
      for (uint32_t e = hi; e >= lo; e--) {
        auto words = pack_zcomp(seg0, at, mode, w, e);
        auto namesv = naming(words);
        auto rows = load_only(words, namesv);
        const NodeOut *bad = find_name(rows, "BadIface");
        int trav = bad && !bad->ok &&
                   bad->text.find("Exceeded message traversal limit") != std::string::npos;
        printf("zcomp %s W%u E%u", names[mode], w, e);
        status_of(bad, "BadIface");
        printf("\n");
        fflush(stdout);
        if (trav)
          drop = (int)e;
        else
          break;
      }
      printf("zcomp-drop %s W%u %d\n", names[mode], w, drop);
      fflush(stdout);
    }
  }
}

static void run_body(const char *dir) {
  auto file = read_file((std::string(dir) + "/ann-farvoid.bin").c_str());
  std::vector<uint64_t> seg0;
  int at = value_far(file, seg0);
  printf("body at %d\n", at);
  static const struct {
    const char *name;
    int es;
  } kinds[] = {{"byte", 2}, {"ptr", 6}, {"u64", 5}, {"bit", 1}};
  for (int mode = 1; mode <= 2; mode++) {
    for (size_t k = 0; k < 4; k++) {
      int first = -1;
      for (uint32_t c = 8388572u; c <= 8388582u; c++) {
        auto words = pack_body(seg0, at, mode, kinds[k].es, c);
        auto namesv = naming(words);
        auto rows = load_only(words, namesv);
        const NodeOut *bad = find_name(rows, "BadIface");
        printf("body %s %s %u", mode == 1 ? "far" : "dfar", kinds[k].name, c);
        status_of(bad, "BadIface");
        printf("\n");
        fflush(stdout);
        if (first < 0 && bad && !bad->ok &&
            bad->text.find("Exceeded message traversal limit") != std::string::npos)
          first = (int)c;
      }
      printf("body-drop %s %s %d\n", mode == 1 ? "far" : "dfar", kinds[k].name, first);
    }
  }
}

static void run_rows(const char *dir) {
  DIR *d = opendir(dir);
  if (!d) {
    perror(dir);
    exit(2);
  }
  std::vector<std::string> files;
  while (dirent *ent = readdir(d)) {
    const char *n = ent->d_name;
    size_t len = strlen(n);
    if (len > 4 && strcmp(n + len - 4, ".bin") == 0)
      files.push_back(n);
  }
  closedir(d);
  std::sort(files.begin(), files.end());
  for (size_t i = 0; i < files.size(); i++) {
    std::string path = std::string(dir) + "/" + files[i];
    auto buf = read_file(path.c_str());
    auto words = words_of(buf.data(), buf.size());
    auto names = naming(words);
    auto rows = load_only(words, names);
    print_rows(files[i].c_str(), rows);
    fflush(stdout);
  }
}

static void run_one(const char *path) {
  auto buf = read_file(path);
  auto words = words_of(buf.data(), buf.size());
  auto names = naming(words);
  print_rows(path, load_only(words, names));
  fflush(stdout);
}

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: %s rows|one|sweep|slack|body|zcomp PATH [FILE]\n", argv[0]);
    return 2;
  }
  printf("capnp %d.%d.%d\n", CAPNP_VERSION_MAJOR, CAPNP_VERSION_MINOR, CAPNP_VERSION_MICRO);
  fflush(stdout);
  const char *cmd = argv[1];
  const char *dir = argv[2];
  if (strcmp(cmd, "rows") == 0)
    run_rows(dir);
  else if (strcmp(cmd, "one") == 0)
    run_one(dir);
  else if (strcmp(cmd, "sweep") == 0)
    run_sweep(dir, argc > 3 ? argv[3] : NULL);
  else if (strcmp(cmd, "slack") == 0)
    run_slack(dir);
  else if (strcmp(cmd, "body") == 0)
    run_body(dir);
  else if (strcmp(cmd, "zcomp") == 0)
    run_zcomp(dir);
  else {
    fprintf(stderr, "unknown %s\n", cmd);
    return 2;
  }
  return 0;
}
