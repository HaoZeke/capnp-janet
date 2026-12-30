# Two Janet vats in one process. The server is schema/adder.capnp Adder.
# capnp/rpc-connect queues frames. This script moves them. add(20, 22)
# prints 42. A stream call of the same method is checked the same way.
# Run from the repository root:
#   pixi run -e janet -- env LD_LIBRARY_PATH=build-janet JANET_PATH=build-janet janet examples/rpc_adder.janet

(import capnp)

(def adder-id (int/u64 "0xea01e10cbc414411"))

(defn exchange [client server]
  (each frame (capnp/rpc-flush client)
    (capnp/rpc-handle server frame))
  (each frame (capnp/rpc-flush server)
    (capnp/rpc-handle client frame)))

(defn on-add [iface method params results]
  (if (or (not= iface adder-id) (not= method 0))
    (do
      (capnp/rpc-fail 3 "Method not implemented.")
      1)
    (let [body (capnp/alloc-struct results 1 0)
          a (capnp/get-u64 params 0 0)
          b (capnp/get-u64 params 8 0)]
      (capnp/set-u64 body 0 (+ a b)))))

(defn fill-add [params]
  (capnp/set-u64 params 0 20)
  (capnp/set-u64 params 8 22))

(def client (capnp/rpc-connect))
(def server (capnp/rpc-connect))
(capnp/rpc-serve server on-add)

(def boot (capnp/rpc-bootstrap client))
(exchange client server)
(def cap-id (capnp/rpc-answer-cap client boot))

# add @0 (a :Int64, b :Int64): 2 data words, 0 pointer words.
(def call (capnp/rpc-call client cap-id adder-id 0 2 0 fill-add))
(exchange client server)
(def sum (capnp/get-u64 (capnp/rpc-answer client call) 0 0))
(when (not= sum 42)
  (error (string "add returned " sum)))
(capnp/rpc-finish client call)
(exchange client server)

# Handle the Return before rpc-stream-finish. Finish does not wait.
(def stream (capnp/rpc-stream 65536))
(def streamed
  (capnp/rpc-stream-send client stream cap-id adder-id 0 2 0 fill-add))
(exchange client server)
(when (not= 42 (capnp/get-u64 (capnp/rpc-answer client streamed) 0 0))
  (error "stream add"))
(capnp/rpc-stream-finish client stream)
(exchange client server)

(print sum)
