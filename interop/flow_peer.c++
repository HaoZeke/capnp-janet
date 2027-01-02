// capnp-C++ RpcSystem serving Adder with RpcSystem::setFlowLimit, fed the
// framed messages in a file. Usage: flow_peer <limit-words|max> <frames-file>.
// Prints one line per message the vat sends back, as test_rpc_flow does.
#include "adder.capnp.h"
#include <capnp/rpc-twoparty.h>
#include <capnp/rpc.capnp.h>
#include <capnp/rpc.h>
#include <capnp/serialize-async.h>
#include <kj/async-io.h>
#include <kj/async.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

class AdderImpl final : public Adder::Server {
public:
	kj::Promise<void> add(AddContext ctx) override {
		auto p = ctx.getParams();
		ctx.getResults().setSum(p.getA() + p.getB());
		return kj::READY_NOW;
	}
};

static void print_message(capnp::MessageReader &reader) {
	auto msg = reader.getRoot<capnp::rpc::Message>();
	switch (msg.which()) {
	case capnp::rpc::Message::RETURN: {
		auto ret = msg.getReturn();
		printf("return %u %u\n", ret.getAnswerId(), (unsigned)ret.which());
		break;
	}
	case capnp::rpc::Message::ABORT:
		printf("abort\n");
		break;
	default:
		printf("message %u\n", (unsigned)msg.which());
		break;
	}
}

int main(int argc, char **argv) {
	if (argc != 3) {
		fprintf(stderr, "usage: flow_peer <limit-words|max> <frames-file>\n");
		return 2;
	}
	size_t limit = strcmp(argv[1], "max") == 0
	                   ? kj::maxValue
	                   : (size_t)strtoull(argv[1], nullptr, 10);
	FILE *f = fopen(argv[2], "rb");
	if (f == nullptr) {
		perror(argv[2]);
		return 2;
	}
	std::vector<unsigned char> frames;
	unsigned char chunk[4096];
	size_t n;
	while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
		frames.insert(frames.end(), chunk, chunk + n);
	fclose(f);

	auto io = kj::setupAsyncIo();
	auto pipe = io.provider->newTwoWayPipe();
	capnp::TwoPartyVatNetwork network(*pipe.ends[0],
	                                  capnp::rpc::twoparty::Side::SERVER);
	auto rpc = capnp::makeRpcServer(network,
	                                Adder::Client(kj::heap<AdderImpl>()));
	rpc.setFlowLimit(limit);

	// The write completes only once the vat has read every frame, which a
	// blocked vat never does.
	auto written = pipe.ends[1]
	                   ->write(frames.data(), frames.size())
	                   .eagerlyEvaluate(nullptr);
	auto &timer = io.provider->getTimer();
	for (;;) {
		auto next = timer.timeoutAfter(200 * kj::MILLISECONDS,
		                               capnp::readMessage(*pipe.ends[1]));
		kj::Own<capnp::MessageReader> reader;
		KJ_IF_MAYBE(e, kj::runCatchingExceptions(
		                   [&]() { reader = next.wait(io.waitScope); })) {
			(void)e;
			break;
		}
		print_message(*reader);
	}
	fflush(stdout);
	return 0;
}
