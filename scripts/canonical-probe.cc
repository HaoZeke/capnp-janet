/* SPDX-License-Identifier: MIT */
/* Cap'n Proto canonical-form results for test/canonical_oracle.inc.
 * Each stdin line is `<traversal words> <nesting limit> <hex> [path]`,
 * where the hex is a stream-framed message. FlatArrayMessageReader gets
 * the bytes zero-padded to whole words. Each stdout line is two
 * tab-separated columns: the bytes of getRoot<AnyStruct>().canonicalize()
 * in hex, then MessageReader::isCanonical() as 1 or 0. A column that
 * throws holds `E:` and the exception description. Each column reads a
 * fresh message, so the two share no traversal budget.
 *
 * A third column holds `<words>:<0|1>`: the smallest traversal limit at
 * which isCanonical() does not throw, which is the number of words it
 * reads, and its result, both at the case's nesting limit. It is `-`
 * when isCanonical() throws at a limit of 8 Mi words.
 *
 * A path picks the struct the first column canonicalizes. It is a list
 * of steps joined by `/`: `pK` reads pointer K of the current struct as
 * an AnyStruct, and `lK.I` reads pointer K as a List(AnyStruct) and
 * takes element I. A step that throws prints `N:` and the description
 * in the first column. */
#include <capnp/any.h>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <kj/exception.h>

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

static std::string described(const kj::Exception& e) {
  std::string d = e.getDescription().cStr();
  for (auto& c : d)
    if (c == '\t' || c == '\n') c = ' ';
  return "E:" + d;
}

static std::string hex(kj::ArrayPtr<const kj::byte> b) {
  static const char* digits = "0123456789abcdef";
  std::string s;
  for (auto c : b) {
    s += digits[c >> 4];
    s += digits[c & 15];
  }
  return s;
}

static int is_canonical(kj::ArrayPtr<const capnp::word> words, uint64_t trav,
                        int nest) {
  int is = -1;
  auto ex = kj::runCatchingExceptions([&]() {
    capnp::ReaderOptions opts;
    opts.traversalLimitInWords = trav;
    opts.nestingLimit = nest;
    capnp::FlatArrayMessageReader r(words, opts);
    is = r.isCanonical() ? 1 : 0;
  });
  (void)ex;
  return is;
}

int main() {
  std::string line;
  while (std::getline(std::cin, line)) {
    size_t sp1 = line.find(' '), sp2 = line.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) return 2;
    size_t sp3 = line.find(' ', sp2 + 1);
    std::string path = sp3 == std::string::npos ? "" : line.substr(sp3 + 1);
    if (sp3 != std::string::npos) line.resize(sp3);
    capnp::ReaderOptions opts;
    opts.traversalLimitInWords = std::stoull(line.substr(0, sp1));
    opts.nestingLimit = std::stoi(line.substr(sp1 + 1, sp2 - sp1 - 1));
    std::string h = line.substr(sp2 + 1);
    std::vector<unsigned char> bytes;
    for (size_t i = 0; i + 1 < h.size(); i += 2)
      bytes.push_back((unsigned char)std::stoi(h.substr(i, 2), nullptr, 16));
    auto words = kj::heapArray<capnp::word>((bytes.size() + 7) / 8);
    memset(words.begin(), 0, words.size() * sizeof(capnp::word));
    if (!bytes.empty()) memcpy(words.begin(), bytes.data(), bytes.size());
    std::string canon, is;
    bool walked = false;
    auto canon_ex = kj::runCatchingExceptions([&]() {
      capnp::FlatArrayMessageReader r(words, opts);
      capnp::AnyStruct::Reader s = r.getRoot<capnp::AnyStruct>();
      size_t at = 0;
      while (at < path.size()) {
        size_t end = path.find('/', at);
        if (end == std::string::npos) end = path.size();
        std::string step = path.substr(at, end - at);
        unsigned k = (unsigned)std::stoul(step.substr(1));
        auto ptr = s.getPointerSection()[k];
        if (step[0] == 'l') {
          unsigned i = (unsigned)std::stoul(step.substr(step.find('.') + 1));
          s = ptr.getAs<capnp::AnyList>().as<capnp::List<capnp::AnyStruct>>()[i];
        } else {
          s = ptr.getAs<capnp::AnyStruct>();
        }
        at = end + 1;
      }
      walked = true;
      canon = hex(s.canonicalize().asBytes());
    });
    KJ_IF_MAYBE(e, canon_ex) {
      canon = described(*e);
      if (!walked && !path.empty()) canon[0] = 'N';
    }
    auto is_ex = kj::runCatchingExceptions([&]() {
      capnp::FlatArrayMessageReader r(words, opts);
      is = r.isCanonical() ? "1" : "0";
    });
    KJ_IF_MAYBE(e, is_ex) { is = described(*e); }
    std::string spent = "-";
    int big = is_canonical(words, 8388608, opts.nestingLimit);
    if (big >= 0) {
      uint64_t lo = 0, hi = 8388608;
      while (lo < hi) {
        uint64_t mid = lo + (hi - lo) / 2;
        if (is_canonical(words, mid, opts.nestingLimit) < 0)
          lo = mid + 1;
        else
          hi = mid;
      }
      spent = std::to_string(lo) + ":" + std::to_string(big);
    }
    std::cout << canon << "\t" << is << "\t" << spent << "\n";
  }
  return 0;
}
