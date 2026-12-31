/* SPDX-License-Identifier: MIT */
/* Cap'n Proto canonical-form results for test/canonical_oracle.inc.
 * Each stdin line is `<traversal words> <nesting limit> <hex>`, where the
 * hex is a stream-framed message. FlatArrayMessageReader gets the bytes
 * zero-padded to whole words. Each stdout line is two tab-separated
 * columns: the bytes of getRoot<AnyStruct>().canonicalize() in hex, then
 * MessageReader::isCanonical() as 1 or 0. A column that throws holds
 * `E:` and the exception description. Each column reads a fresh message,
 * so the two share no traversal budget. */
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

int main() {
  std::string line;
  while (std::getline(std::cin, line)) {
    size_t sp1 = line.find(' '), sp2 = line.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) return 2;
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
    auto canon_ex = kj::runCatchingExceptions([&]() {
      capnp::FlatArrayMessageReader r(words, opts);
      canon = hex(r.getRoot<capnp::AnyStruct>().canonicalize().asBytes());
    });
    KJ_IF_MAYBE(e, canon_ex) { canon = described(*e); }
    auto is_ex = kj::runCatchingExceptions([&]() {
      capnp::FlatArrayMessageReader r(words, opts);
      is = r.isCanonical() ? "1" : "0";
    });
    KJ_IF_MAYBE(e, is_ex) { is = described(*e); }
    std::cout << canon << "\t" << is << "\n";
  }
  return 0;
}
