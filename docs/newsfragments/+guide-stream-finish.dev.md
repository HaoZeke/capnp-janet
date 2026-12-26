The usage guide says a Return with noFinishNeeded sends no Finish frame.
An unanswered call and a failed call each send 1 Finish frame, and the Janet call panics.
capnp/rpc-failed? returns whether the question failed.
The Return frame holds the exception text before that call.
