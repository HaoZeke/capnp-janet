/* Regenerate the named-bootstrap fixtures with Cap'n Proto's C++ builder.
 * bootstrap: questionId 0, deprecatedObjectId Text "box".
 * refused: the failed Return a vat with no restorer sends for that frame.
 * unimplemented, disconnected, overloaded: that same bootstrap answered
 * with capnp_rpc_fail's type, as fromException keeps it.
 * hosted: the results Return a restorer sends when it returns a capability.
 * The content pointer is a capability index. MessageBuilder does not write
 * that word for a hand-built cap table, so it is set to the word the RPC
 * stack writes (index 0).
 */
#include <capnp/message.h>
#include <capnp/serialize.h>

#include <cstring>
#include <unistd.h>

#include "rpc.capnp.h"

static const char kReason[] =
    "This vat only supports a bootstrap interface, not the old "
    "Cap'n-Proto-0.4-style named exports.";

static void write_exception(const char *reason, capnp::rpc::Exception::Type type) {
  capnp::MallocMessageBuilder message;
  auto ret = message.initRoot<capnp::rpc::Message>().initReturn();
  ret.setAnswerId(0);
  auto exc = ret.initException();
  exc.setReason(reason);
  exc.setType(type);
  capnp::writeMessageToFd(STDOUT_FILENO, message);
}

/* Payload pointer: struct, zero data words, two pointers, offset zero. */
static const uint8_t kPayload[] = {0, 0, 0, 0, 0, 0, 0x02, 0};
/* Capability pointer, index 0, which follows that payload pointer. */
static const uint8_t kCap[] = {0x03, 0, 0, 0, 0, 0, 0, 0};

static void write_hosted(void) {
  capnp::MallocMessageBuilder message;
  auto ret = message.initRoot<capnp::rpc::Message>().initReturn();
  ret.setAnswerId(0);
  auto table = ret.initResults().initCapTable(1);
  table[0].setSenderHosted(0);
  kj::Array<capnp::word> flat = capnp::messageToFlatArray(message);
  uint8_t *bytes = reinterpret_cast<uint8_t *>(flat.begin());
  size_t n = flat.size() * sizeof(capnp::word);
  size_t i;
  for (i = 0; i + 16 <= n; i += 8) {
    if (std::memcmp(bytes + i, kPayload, 8) == 0 &&
        std::memcmp(bytes + i + 8, "\0\0\0\0\0\0\0\0", 8) == 0) {
      std::memcpy(bytes + i + 8, kCap, 8);
      break;
    }
  }
  if (i + 16 > n)
    _exit(3);
  if (write(STDOUT_FILENO, bytes, n) != (ssize_t)n)
    _exit(4);
}

int main(int argc, char **argv) {
  if (argc == 2 && std::strcmp(argv[1], "bootstrap") == 0) {
    capnp::MallocMessageBuilder message;
    auto boot = message.initRoot<capnp::rpc::Message>().initBootstrap();
    boot.setQuestionId(0);
    boot.getDeprecatedObjectId().setAs<capnp::Text>("box");
    capnp::writeMessageToFd(STDOUT_FILENO, message);
    return 0;
  }
  if (argc == 2 && std::strcmp(argv[1], "refused") == 0) {
    write_exception(kReason, capnp::rpc::Exception::Type::FAILED);
    return 0;
  }
  if (argc == 2 && std::strcmp(argv[1], "unimplemented") == 0) {
    write_exception("no such name", capnp::rpc::Exception::Type::UNIMPLEMENTED);
    return 0;
  }
  if (argc == 2 && std::strcmp(argv[1], "disconnected") == 0) {
    write_exception("peer gone", capnp::rpc::Exception::Type::DISCONNECTED);
    return 0;
  }
  if (argc == 2 && std::strcmp(argv[1], "overloaded") == 0) {
    write_exception("busy", capnp::rpc::Exception::Type::OVERLOADED);
    return 0;
  }
  if (argc == 2 && std::strcmp(argv[1], "hosted") == 0) {
    write_hosted();
    return 0;
  }
  /* A far pointer into a zero-word segment. Cap'n Proto 1.4.0 throws
   * these two reasons. */
  if (argc == 2 && std::strcmp(argv[1], "unknown-far") == 0) {
    write_exception(
        "expected segment != nullptr [0 != nullptr]; Message contains far "
        "pointer to unknown segment.",
        capnp::rpc::Exception::Type::FAILED);
    return 0;
  }
  if (argc == 2 && std::strcmp(argv[1], "unknown-double") == 0) {
    write_exception(
        "expected newSegment != nullptr [0 != nullptr]; Message contains "
        "double-far pointer to unknown segment.",
        capnp::rpc::Exception::Type::FAILED);
    return 0;
  }
  return 2;
}
