# Level 2 restore. Run from the repository root.
#
# capnp/rpc-bootstrap sends no object id. The restorer then sees empty
# text, one NUL byte. test/fixtures/rpc-bootstrap-named.bin carries the
# text "box". Either way the callback returns the handler for the call.
# The first call returns 7.

(import capnp)

(defn id-text [object-id]
  (def n (length object-id))
  (def buf @"")
  (for i 0 n
    (def b (capnp/list-get-u8 object-id i 0))
    (when (not= b 0)
      (buffer/push-byte buf b)))
  (string buf))

(defn on-call [iface method params results]
  (capnp/set-u64 (capnp/alloc-struct results 1 0) 0 7))

(defn restore [object-id]
  (prin (string/format "id=%s\n" (id-text object-id)))
  (file/flush stdout)
  on-call)

(defn exchange [client server]
  (each frame (capnp/rpc-flush client)
    (capnp/rpc-handle server frame))
  (each frame (capnp/rpc-flush server)
    (capnp/rpc-handle client frame)))

(def client (capnp/rpc-connect))
(def server (capnp/rpc-connect))
(capnp/rpc-restore server restore)
(def boot (capnp/rpc-bootstrap client))
(exchange client server)
(when (capnp/rpc-failed? client boot)
  (error "empty object id was refused"))
(def cap-id (capnp/rpc-answer-cap client boot))
(def call (capnp/rpc-call client cap-id (int/u64 "1") 0 0 0 (fn [params] nil)))
(exchange client server)
(def sum (capnp/get-u64 (capnp/rpc-answer client call) 0 0))
(when (not= sum 7)
  (error (string "restored call returned " sum)))

(def named (capnp/rpc-connect))
(capnp/rpc-restore named restore)
(capnp/rpc-handle named (slurp "test/fixtures/rpc-bootstrap-named.bin"))
(print sum)
