(import capnp)

(defn exchange [src dst]
  (each frame (capnp/rpc-flush src)
    (capnp/rpc-handle dst frame)))

(def client (capnp/rpc-connect))
(def server (capnp/rpc-connect))

(defn on-call [iface method params results]
  (def n (capnp/get-u64 params 0 0))
  (capnp/set-u64 (capnp/alloc-struct results 1 0) 0 n))

(capnp/rpc-serve server on-call)
(def boot (capnp/rpc-bootstrap client))
(exchange client server)
(exchange server client)
(def cap-id (capnp/rpc-answer-cap client boot))

(def call
  (capnp/rpc-call client cap-id (int/u64 "1") 0 1 0
                  (fn [params] (capnp/set-u64 params 0 42))))
(exchange client server)
(exchange server client)
(def echoed (capnp/get-u64 (capnp/rpc-answer client call) 0))
(assert (= echoed 42) "echo")
(print echoed)
