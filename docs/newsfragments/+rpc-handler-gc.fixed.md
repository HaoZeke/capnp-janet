An RPC method handler can collect garbage and still allocate its results. A parameter callback on a call or a stream can do the same with the struct it fills.
