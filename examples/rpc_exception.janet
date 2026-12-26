# The handler chooses the exception. capnp/rpc-fail records it, and a
# Janet number other than 0 sends it. This prints the reason from the Return.

(import capnp)

(def client (capnp/rpc-connect))
(def server (capnp/rpc-connect))

(defn on-call [iface method params results]
  (capnp/rpc-fail 3 "Method not implemented.")
  1)

(capnp/rpc-serve server on-call)
(def boot (capnp/rpc-bootstrap client))
(each frame (capnp/rpc-flush client)
  (capnp/rpc-handle server frame))
(each frame (capnp/rpc-flush server)
  (capnp/rpc-handle client frame))

(def cap-id (capnp/rpc-answer-cap client boot))
(def call (capnp/rpc-call client cap-id (int/u64 "1") 0 0 0 (fn [params] nil)))
(each frame (capnp/rpc-flush client)
  (capnp/rpc-handle server frame))
(def frames (capnp/rpc-flush server))
(def root (capnp/root (capnp/message-from-buffer (frames 0))))
(def ret (capnp/getp root 0))
(def exc (capnp/getp ret 0))
(each frame frames
  (capnp/rpc-handle client frame))
(when (not (capnp/rpc-failed? client call))
  (error "call did not fail"))
(print (capnp/get-text exc 0))
