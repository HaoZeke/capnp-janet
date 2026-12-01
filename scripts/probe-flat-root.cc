/* This probes FlatArrayMessageReader in Cap'n Proto 1.4.0.
 * It covers byte lengths 0 through 7, a zero root word, and a typed root.
 */
#include <capnp/message.h>
#include <capnp/serialize.h>
#include "probe-flat-root.capnp.h"

#include <kj/exception.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <string>

static std::string one_line(const kj::Exception& e) {
  std::string s = e.getDescription().cStr();
  size_t nl = s.find('\n');
  if (nl != std::string::npos)
    s.resize(nl);
  if (s.size() > 240)
    s.resize(240);
  return s;
}

static void dump_root(const char* label, capnp::FlatArrayMessageReader& reader) {
  printf("  segments:");
  for (uint id = 0; id < 4; id++) {
    auto seg = reader.getSegment(id);
    if (seg == nullptr)
      printf(" [%u]=null", id);
    else
      printf(" [%u]=%zu", id, seg.size());
  }
  printf(" end_off=%td\n",
         reader.getEnd() == nullptr ? (ptrdiff_t)-1
                                    : (ptrdiff_t)0);

  bool threw = false;
  std::string why;
  bool is_null = false;
  uint32_t data_bytes = 0;
  uint32_t ptrs = 0;
  uint32_t age = 0;
  bool flag = false;
  int64_t score = 0;
  std::string name;
  uint8_t inner_n = 0;
  size_t bytes_n = 0;
  KJ_IF_MAYBE(err, kj::runCatchingExceptions([&]() {
    auto any = reader.getRoot<capnp::AnyPointer>();
    is_null = any.isNull();
    auto st = reader.getRoot<capnp::AnyStruct>();
    data_bytes = (uint32_t)st.getDataSection().size();
    ptrs = (uint32_t)st.getPointerSection().size();
    auto typed = reader.getRoot<Probe>();
    age = typed.getAge();
    flag = typed.getFlag();
    score = typed.getScore();
    name = std::string(typed.getName().cStr(), typed.getName().size());
    bytes_n = typed.getBytes().size();
    inner_n = typed.getInner().getN();
  })) {
    threw = true;
    why = one_line(*err);
  }

  if (threw) {
    printf("  getRoot THREW: %s\n", why.c_str());
    return;
  }
  printf("  any.isNull=%d anystruct data_bytes=%u ptrs=%u\n",
         is_null ? 1 : 0, data_bytes, ptrs);
  printf("  typed age=%u flag=%d score=%lld name=\"%s\" bytes=%zu inner.n=%u\n",
         age, flag ? 1 : 0, (long long)score, name.c_str(), bytes_n, inner_n);

  /* A field read past the end of the AnyStruct view is zero. */
  auto st = reader.getRoot<capnp::AnyStruct>();
  auto data = st.getDataSection();
  printf("  anystruct data_section empty=%d\n", data.size() == 0 ? 1 : 0);
}

static void probe_words(const char* label, const capnp::word* w, size_t nwords) {
  printf("CASE %s words=%zu\n", label, nwords);
  bool threw = false;
  std::string why;
  kj::ArrayPtr<const capnp::word> arr(w, nwords);
  KJ_IF_MAYBE(err, kj::runCatchingExceptions([&]() {
    capnp::FlatArrayMessageReader reader(arr);
    const capnp::word* base = w ? w : reader.getEnd();
    printf("  ctor ok end_delta_words=%td\n",
           (ptrdiff_t)(reader.getEnd() - base));
    dump_root(label, reader);
  })) {
    threw = true;
    why = one_line(*err);
  }
  if (threw)
    printf("  ctor THREW: %s\n", why.c_str());
}

static void probe_bytes(size_t n) {
  alignas(8) uint8_t buf[16];
  memset(buf, 0, sizeof buf);
  printf("BYTES %zu align_mod8=%zu\n", n, n % 8);
  if (n % sizeof(capnp::word) != 0) {
    printf("  reject: byte length is not a whole word (partial first word)\n");
    return;
  }
  probe_words("bytes", reinterpret_cast<const capnp::word*>(buf), n / 8);
}

int main() {
  printf("capnp version probe\n");
  for (size_t n = 0; n <= 7; n++)
    probe_bytes(n);

  /* Dropping a partial word of 1 to 7 bytes would leave an empty array.
   * FlatArrayMessageReader would accept that empty array.
   * The byte reader rejects the partial word instead. */
  printf("TRUNCATE 1..7 to 0 words would be the empty-array ctor:\n");
  probe_words("truncated-partial", nullptr, 0);

  alignas(8) uint8_t z8[8] = {0};
  probe_words("eight-zero", reinterpret_cast<const capnp::word*>(z8), 1);

  alignas(8) uint8_t z16[16] = {0};
  probe_words("sixteen-zero", reinterpret_cast<const capnp::word*>(z16), 2);

  /* The message has one segment of one word, and that word is zero. */
  alignas(8) uint8_t nullroot[16];
  memset(nullroot, 0, sizeof nullroot);
  nullroot[4] = 1;
  probe_words("null-root-word", reinterpret_cast<const capnp::word*>(nullroot), 2);

  /* The same message has one extra word after the frame. */
  alignas(8) uint8_t nullpad[24];
  memset(nullpad, 0, sizeof nullpad);
  nullpad[4] = 1;
  nullpad[16] = 0xab;
  probe_words("null-root-padded", reinterpret_cast<const capnp::word*>(nullpad), 3);

  /* The all-zero word is a null pointer.
   * A zero-size struct at offset zero has the same bits, so it is null too.
   * This case claims a two-word segment and stops before that body. */
  alignas(8) uint8_t zstruct[24];
  memset(zstruct, 0, sizeof zstruct);
  zstruct[4] = 2;
  probe_words("seg-two-zero", reinterpret_cast<const capnp::word*>(zstruct), 2);

  /* The builder initializes a root and leaves every field at its default. */
  {
    capnp::MallocMessageBuilder b;
    b.initRoot<Probe>();
    auto words = capnp::messageToFlatArray(b);
    printf("INIT-ROOT flat words=%zu\n", words.size());
    probe_words("init-root", words.begin(), words.size());
  }

  /* A builder must initialize its root before it is serialized. */
  {
    printf("UNINIT builder serialize:\n");
    KJ_IF_MAYBE(err, kj::runCatchingExceptions([&]() {
      capnp::MallocMessageBuilder b;
      auto words = capnp::messageToFlatArray(b);
      printf("  words=%zu\n", words.size());
    })) {
      printf("  THREW: %s\n", one_line(*err).c_str());
    }
  }

  /* The null root is read at nesting limit 0 and at a small traversal limit. */
  {
    alignas(8) uint8_t nr[16];
    memset(nr, 0, sizeof nr);
    nr[4] = 1;
    kj::ArrayPtr<const capnp::word> arr(reinterpret_cast<const capnp::word*>(nr), 2);
    for (int nest : {0, 1, 64}) {
      for (uint64_t trav : {0ull, 1ull, 2ull, 3ull}) {
        capnp::ReaderOptions opt;
        opt.nestingLimit = nest;
        opt.traversalLimitInWords = trav;
        printf("LIMIT nest=%d trav=%llu\n", nest, (unsigned long long)trav);
        KJ_IF_MAYBE(err, kj::runCatchingExceptions([&]() {
          capnp::FlatArrayMessageReader reader(arr, opt);
          auto any = reader.getRoot<capnp::AnyPointer>();
          printf("  any null=%d type=%d\n", any.isNull() ? 1 : 0,
                 (int)any.getPointerType());
        })) {
          printf("  any THREW: %s\n", one_line(*err).c_str());
        }
        KJ_IF_MAYBE(err, kj::runCatchingExceptions([&]() {
          capnp::FlatArrayMessageReader reader(arr, opt);
          auto st = reader.getRoot<capnp::AnyStruct>();
          printf("  struct data=%u ptrs=%u\n",
                 (unsigned)st.getDataSection().size(),
                 (unsigned)st.getPointerSection().size());
        })) {
          printf("  struct THREW: %s\n", one_line(*err).c_str());
        }
        KJ_IF_MAYBE(err, kj::runCatchingExceptions([&]() {
          capnp::FlatArrayMessageReader reader(arr, opt);
          auto typed = reader.getRoot<Probe>();
          printf("  typed age=%u flag=%d score=%lld name=\"%s\" hasName=%d bytes=%u inner=%u hasInner=%d\n",
                 typed.getAge(), typed.getFlag() ? 1 : 0,
                 (long long)typed.getScore(), typed.getName().cStr(),
                 typed.hasName() ? 1 : 0, (unsigned)typed.getBytes().size(),
                 typed.getInner().getN(), typed.hasInner() ? 1 : 0);
        })) {
          printf("  typed THREW: %s\n", one_line(*err).c_str());
        }
      }
    }
  }

  printf("EMPTY array nullptr size 0\n");
  probe_words("empty-null", nullptr, 0);

  alignas(8) capnp::word one = {};
  printf("EMPTY array non-null pointer size 0\n");
  probe_words("empty-nonnull", &one, 0);

  return 0;
}
