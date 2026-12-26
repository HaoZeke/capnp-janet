/* Byte oracle for the group builder. Rows come from Cap'n Proto 1.6.1.
 *
 * Kind 1 is MallocMessageBuilder with a first segment of `a` words, an
 * AnyPointer struct of 3 data words and 0 pointer words, and text "hi"
 * at pointer index `b`. A zero length means that slot is outside the
 * first segment, so 1.6.1 writes no message.
 * Kind 2 is JsonCodec::decode of Hold for y = `a`.
 * Kind 3 is that message copied with setRoot, which is what
 * capnp convert json:binary writes.
 * Kind 4 is JsonCodec::decode of WideParent {"g":{"x":7}}.
 * Kind 5 is that message copied with setRoot.
 * Kind 6 is Keep {"x":1}, where the codec message and the setRoot copy
 * are the same bytes.
 *
 * Kinds 2 and 3 are the 34 Hold JSON rows, y from 0 through 16.
 * Those rows follow Cap'n Proto 1.6.1. Kind 2 is 176 bytes and kind 3
 * is 80 bytes. Cap'n Proto 1.4.0 writes 112 bytes and 48 bytes.
 * On 1.4.0 the list element has 0 data words, and y is absent.
 * On 1.6.1 the element has 2 data words, and y is a UInt64 at offset 1.
 * Kinds 1, 4, 5, and 6 are the same bytes on both versions.
 *
 * The file is little endian: u32 magic, u32 count, then count records
 * of u32 kind, u32 a, u32 b, u32 n, and n bytes.
 */
#include <kj/mutex.h>
#include <kj/table.h>
#include <kj/map.h>
#define private public
#include <capnp/message.h>
#undef private
#define CAPNP_PRIVATE
#include <capnp/arena.h>
#include <capnp/any.h>
#include <capnp/serialize.h>
#include <capnp/compat/json.h>
#include <capnp/schema-loader.h>
#include <capnp/schema.capnp.h>

#include <kj/exception.h>
#include <kj/io.h>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>

namespace schema = capnp::schema;

static const uint32_t k_magic = 0x34475043u;
static std::string body;
static uint32_t count_recs;

static void die(const char *msg) {
  fprintf(stderr, "gen-group-byte-oracle: %s\n", msg);
  exit(1);
}

static void put_u32(std::string *dst, uint32_t v) {
  char b[4];
  b[0] = (char)(v & 255u);
  b[1] = (char)((v >> 8) & 255u);
  b[2] = (char)((v >> 16) & 255u);
  b[3] = (char)((v >> 24) & 255u);
  dst->append(b, 4);
}

static void rec(uint32_t kind, uint32_t a, uint32_t b, const uint8_t *p,
                uint32_t n) {
  put_u32(&body, kind);
  put_u32(&body, a);
  put_u32(&body, b);
  put_u32(&body, n);
  if (n)
    body.append(reinterpret_cast<const char *>(p), n);
  count_recs++;
}

static void sized(unsigned first, unsigned index) {
  capnp::MallocMessageBuilder mb(first);
  auto root = mb.getRoot<capnp::AnyPointer>();
  root.initAsAnyStruct(3, 0);
  auto *seg = mb.getRootSegment();
  capnp::word *start = seg->getPtrUnchecked(0 * capnp::WORDS);
  unsigned slot = 1u + 3u + index;
  if (slot >= seg->getSize()) {
    rec(1, first, index, nullptr, 0);
    return;
  }
  auto pb = capnp::_::PointerBuilder::getRoot(seg, nullptr, start + slot);
  pb.setBlob<capnp::Text>(capnp::Text::Reader("hi", 2));
  auto words = capnp::messageToFlatArray(mb);
  rec(1, first, index, reinterpret_cast<const uint8_t *>(words.begin()),
      (uint32_t)(words.size() * sizeof(capnp::word)));
}

static capnp::StructSchema find_struct(capnp::SchemaLoader &loader,
                                       schema::CodeGeneratorRequest::Reader req,
                                       const char *name) {
  for (auto node : req.getNodes()) {
    auto dn = node.getDisplayName();
    kj::StringPtr sp = dn;
    KJ_IF_MAYBE(colon, sp.findLast(':')) { sp = sp.slice(*colon + 1); }
    if (sp == name && node.isStruct())
      return loader.get(node.getId()).asStruct();
  }
  die(name);
  return loader.get(0).asStruct();
}

static capnp::StructSchema load_bin(const char *path, const char *type,
                                    capnp::SchemaLoader &loader) {
  int fd = open(path, O_RDONLY);
  if (fd < 0)
    die(path);
  capnp::StreamFdMessageReader reader(fd);
  auto req = reader.getRoot<schema::CodeGeneratorRequest>();
  for (auto node : req.getNodes()) {
    try {
      loader.load(node);
    } catch (const kj::Exception &) {
    }
  }
  return find_struct(loader, req, type);
}

static void json_one(capnp::StructSchema schema, uint32_t kind, uint32_t a,
                     uint32_t b, const char *input, int setroot) {
  capnp::MallocMessageBuilder mb;
  capnp::JsonCodec codec;
  codec.decode(kj::StringPtr(input), mb.initRoot<capnp::DynamicStruct>(schema));
  capnp::MallocMessageBuilder copy;
  capnp::MessageBuilder *use = &mb;
  if (setroot) {
    copy.setRoot(mb.getRoot<capnp::DynamicStruct>(schema).asReader());
    use = &copy;
  }
  auto words = capnp::messageToFlatArray(*use);
  rec(kind, a, b, reinterpret_cast<const uint8_t *>(words.begin()),
      (uint32_t)(words.size() * sizeof(capnp::word)));
}

static void json_same(capnp::StructSchema schema, const char *input) {
  capnp::MallocMessageBuilder mb;
  capnp::JsonCodec codec;
  codec.decode(kj::StringPtr(input), mb.initRoot<capnp::DynamicStruct>(schema));
  capnp::MallocMessageBuilder copy;
  copy.setRoot(mb.getRoot<capnp::DynamicStruct>(schema).asReader());
  auto a = capnp::messageToFlatArray(mb);
  auto c = capnp::messageToFlatArray(copy);
  if (a.size() != c.size() ||
      memcmp(a.begin(), c.begin(), a.size() * sizeof(capnp::word)) != 0)
    die("Keep codec and setRoot differ");
  rec(6, 0, 0, reinterpret_cast<const uint8_t *>(a.begin()),
      (uint32_t)(a.size() * sizeof(capnp::word)));
}

int main(int argc, char **argv) {
  unsigned sizes[] = {5, 8, 64};
  unsigned si, index;
  if (argc != 3)
    die("usage: gen-group-byte-oracle group-write-y.bin schema-loader-probe.bin");
  try {
    for (si = 0; si < 3; si++)
      for (index = 0; index <= 17; index++)
        sized(sizes[si], index);
    capnp::SchemaLoader yloader;
    capnp::SchemaLoader ploader;
    auto hold = load_bin(argv[1], "Hold", yloader);
    auto wide = load_bin(argv[2], "WideParent", ploader);
    auto keep = load_bin(argv[2], "Keep", ploader);
    for (unsigned y = 0; y <= 16; y++) {
      char js[80];
      snprintf(js, sizeof(js),
               "{\"items\":[{\"mid\":{\"inner\":{\"y\":%u}}},{}]}", y);
      json_one(hold, 2, y, 0, js, 0);
      json_one(hold, 3, y, 0, js, 1);
    }
    json_one(wide, 4, 0, 0, "{\"g\":{\"x\":7}}", 0);
    json_one(wide, 5, 0, 0, "{\"g\":{\"x\":7}}", 1);
    json_same(keep, "{\"x\":1}");
  } catch (const kj::Exception &e) {
    fprintf(stderr, "gen-group-byte-oracle: %s\n", e.getDescription().cStr());
    return 1;
  }
  std::string head;
  put_u32(&head, k_magic);
  put_u32(&head, count_recs);
  fwrite(head.data(), 1, head.size(), stdout);
  fwrite(body.data(), 1, body.size(), stdout);
  return 0;
}
