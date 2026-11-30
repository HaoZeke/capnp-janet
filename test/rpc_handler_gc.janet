# A call handler, and a parameter fill, run on a fiber janet_collect
# does not mark. Collecting inside them must not free the builders they
# then write. A builder abstract is one 80-byte block. Allocating another
# after the collection reuses that block, so a missing root writes the
# new struct and the Return does not carry the value. A sanitizer is
# not required.
(import capnp)

(def client (capnp/rpc-connect))
(def server (capnp/rpc-connect))

(defn on-call [iface method params results]
  (gccollect)
  (def scratch (capnp/init-root (capnp/new-builder) 1 0))
  (def child (capnp/alloc-struct results 1 0))
  (capnp/set-u32 child 0 7)
  (assert scratch "reused builder"))

(capnp/rpc-serve server on-call)
(def boot (capnp/rpc-bootstrap client))
(each frame (capnp/rpc-flush client)
  (capnp/rpc-handle server frame))
(each frame (capnp/rpc-flush server)
  (capnp/rpc-handle client frame))
(def cap-id (capnp/rpc-answer-cap client boot))
(def call (capnp/rpc-call client cap-id (int/u64 "1") 1 0 0 (fn [params] nil)))
(each frame (capnp/rpc-flush client)
  (capnp/rpc-handle server frame))
(def frames (capnp/rpc-flush server))
(assert (= 1 (length frames)) "one Return")
(def root (capnp/root (capnp/message-from-buffer (frames 0))))
(def ret (capnp/getp root 0))
(assert (= 0 (capnp/get-u16 ret 6 0)) "results")
(def content (capnp/getp (capnp/getp ret 0) 0))
(assert (= 7 (capnp/get-u32 content 0 0)) "value 7")
(assert (not (capnp/rpc-answered? client call)) "Return not yet delivered")
(each frame frames
  (capnp/rpc-handle client frame))
(assert (capnp/rpc-answered? client call) "client took the Return")

(def fclient (capnp/rpc-connect))
(def fserver (capnp/rpc-connect))

(defn on-fill [iface method params results]
  (capnp/set-u32 (capnp/alloc-struct results 1 0) 0 (capnp/get-u32 params 0 0)))

(defn fill [params]
  (gccollect)
  (def scratch (capnp/init-root (capnp/new-builder) 1 0))
  (capnp/set-u32 params 0 9)
  (assert scratch "reused fill builder"))

(capnp/rpc-serve fserver on-fill)
(def fboot (capnp/rpc-bootstrap fclient))
(each frame (capnp/rpc-flush fclient)
  (capnp/rpc-handle fserver frame))
(each frame (capnp/rpc-flush fserver)
  (capnp/rpc-handle fclient frame))
(def fcap (capnp/rpc-answer-cap fclient fboot))
(def fcall (capnp/rpc-call fclient fcap (int/u64 "1") 1 1 0 fill))
(each frame (capnp/rpc-flush fclient)
  (capnp/rpc-handle fserver frame))
(def fframes (capnp/rpc-flush fserver))
(assert (= 1 (length fframes)) "one fill Return")
(def fret (capnp/getp (capnp/root (capnp/message-from-buffer (fframes 0))) 0))
(assert (= 0 (capnp/get-u16 fret 6 0)) "fill results")
(def fcontent (capnp/getp (capnp/getp fret 0) 0))
(assert (= 9 (capnp/get-u32 fcontent 0 0)) "fill wrote 9")
(each frame fframes
  (capnp/rpc-handle fclient frame))
(assert (capnp/rpc-answered? fclient fcall) "client took the fill Return")

# A cfunction fill shares argv. Nilling the slot must drop the builder
# root. Replacing the slot must not unroot the value stored there.
(def nclient (capnp/rpc-connect))
(gccollect)
(def before (capnp/builder-ptr-live))
(def freed-before (capnp/victim-freed))
(for i 0 40
  (assert (number? (capnp/rpc-call nclient 0 1 0 1 0 capnp/fill-nil))
          "nil fill"))
(gccollect)
(assert (= before (capnp/builder-ptr-live))
        (string "nil fill builders " before " -> " (capnp/builder-ptr-live)))
(assert (number? (capnp/rpc-call nclient 0 1 0 1 0 capnp/fill-swap))
        "swap fill")
(gccollect)
(assert (= freed-before (capnp/victim-freed))
        "swap fill unrooted its replacement")
(assert (= before (capnp/builder-ptr-live))
        (string "swap fill builders " before " -> " (capnp/builder-ptr-live)))

(print "ok rpc handler gc")
