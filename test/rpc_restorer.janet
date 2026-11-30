# A Bootstrap carrying deprecatedObjectId restores through capnp/rpc-restore.
# The capability's call yields 7. With no restorer, or when the callback
# declines, the reply is the same bytes a vat without a restorer returns.
# A throw or a non-capability return is a failed Return. The object id
# stays readable across a collection, including a closure that captured
# a string made from it.
(import capnp)

(def boot (slurp "test/fixtures/rpc-bootstrap-named.bin"))
(def refused (slurp "test/fixtures/rpc-named-export-refused.bin"))
(def only (get (dyn :args) 1))

(defn selected [name]
  (or (nil? only) (= only name)))

(defn id-text [p]
  (def n (length p))
  (def buf (buffer/new n))
  (for i 0 n
    (def b (capnp/list-get-u8 p i 0))
    (when (not= b 0)
      (buffer/push-byte buf b)))
  (string buf))

(defn call-frame [qid import-id]
  (def b (capnp/new-builder))
  (def msg (capnp/init-root b 1 1))
  (capnp/set-u16 msg 0 2)
  (def call (capnp/init-struct msg 0 3 3))
  (capnp/set-u32 call 0 qid)
  (capnp/set-u16 call 4 0)
  (capnp/set-u64 call 8 0)
  (def target (capnp/init-struct call 0 1 1))
  (capnp/set-u16 target 4 0)
  (capnp/set-u32 target 0 import-id)
  (def payload (capnp/init-struct call 1 0 2))
  (capnp/init-struct payload 0 0 0)
  (capnp/finish-builder b))

(defn one-reply [conn]
  (def frames (capnp/rpc-flush conn))
  (assert (= 1 (length frames)) "one reply")
  (frames 0))

(defn return-of [frame]
  (def root (capnp/root (capnp/message-from-buffer frame)))
  (assert (= 3 (capnp/get-u16 root 0 0)) "Return")
  (capnp/getp root 0))

(defn expect-refused [label install]
  (def conn (capnp/rpc-connect))
  (install conn)
  (capnp/rpc-handle conn boot)
  (assert (= (string (one-reply conn)) (string refused)) label))

(defn handler-returning [n]
  (fn [iface method params results]
    (capnp/set-u32 (capnp/alloc-struct results 1 0) 0 n)))

(defn restored-call [restorer]
  (def conn (capnp/rpc-connect))
  (capnp/rpc-restore conn restorer)
  (capnp/rpc-handle conn boot)
  (def ret (return-of (one-reply conn)))
  (assert (= 0 (capnp/get-u16 ret 6 0)) "results")
  (def payload (capnp/getp ret 0))
  (def table (capnp/getp payload 1))
  (def desc (table 0))
  (def import-id (capnp/get-u32 desc 4 0))
  (capnp/rpc-handle conn (call-frame 1 import-id))
  (def got (return-of (one-reply conn)))
  (assert (= 0 (capnp/get-u16 got 6 0)) "call results")
  (def content (capnp/getp (capnp/getp got 0) 0))
  (capnp/get-u32 content 0 0))

(defn expect-failed [label install reason]
  (def conn (capnp/rpc-connect))
  (install conn)
  (def [ok err] (protect (capnp/rpc-handle conn boot)))
  (assert ok (string "handle " label " " err))
  (def ret (return-of (one-reply conn)))
  (assert (= 1 (capnp/get-u16 ret 6 0)) label)
  (def exc (capnp/getp ret 0))
  (assert (= 0 (capnp/get-u16 exc 4 0)) "failed")
  (assert (= reason (capnp/get-text exc 0))
          (string label " reason " (capnp/get-text exc 0))))


(defn expect-typed [label type reason file]
  (def conn (capnp/rpc-connect))
  (capnp/rpc-restore conn (fn [object-id]
    (capnp/rpc-fail type reason)
    nil))
  (capnp/rpc-handle conn boot)
  (def reply (one-reply conn))
  (assert (= (string reply) (string (slurp file))) label)
  (def exc (capnp/getp (return-of reply) 0))
  (assert (= type (capnp/get-u16 exc 4 0)) label)
  (assert (= reason (capnp/get-text exc 0)) label))

(when (nil? only)
  (expect-refused "no restorer" (fn [conn] nil))
  (expect-refused "declines" (fn [conn]
    (capnp/rpc-restore conn (fn [object-id] nil))))

  (def conn (capnp/rpc-connect))
  (var saw "")
  (defn on-get [iface method params results]
    (capnp/set-u32 (capnp/alloc-struct results 1 0) 0 7))
  (capnp/rpc-restore conn (fn [object-id]
    (set saw (id-text object-id))
    on-get))
  (capnp/rpc-handle conn boot)
  (assert (= saw "box") "restorer saw box")
  (def ret (return-of (one-reply conn)))
  (assert (= 0 (capnp/get-u16 ret 6 0)) "results")
  (def payload (capnp/getp ret 0))
  (def table (capnp/getp payload 1))
  (assert (= 1 (length table)) "capTable")
  (def desc (table 0))
  (assert (= 1 (capnp/get-u16 desc 0 0)) "senderHosted")
  (def import-id (capnp/get-u32 desc 4 0))
  (capnp/rpc-handle conn (call-frame 1 import-id))
  (def got (return-of (one-reply conn)))
  (assert (= 0 (capnp/get-u16 got 6 0)) "call results")
  (def content (capnp/getp (capnp/getp got 0) 0))
  (assert (= 7 (capnp/get-u32 content 0 0)) "get yields 7"))

(when (selected "reject")
  (each [label bad] [["nil" nil] ["keyword" :nope] ["number" 1] ["cfunction" print]]
    (def conn (capnp/rpc-connect))
    (def [ok err] (protect (capnp/rpc-restore conn bad)))
    (assert (not ok) (string "installed " label))
    (assert (string/find "function" (string err)) (string label " " err))))

(when (selected "arity")
  (def [ok err] (protect (capnp/rpc-restore)))
  (assert (not ok) "zero arity")
  (assert (string/find "arity mismatch" (string err)) (string err)))

(when (selected "nil-return")
  (expect-refused "returns nil" (fn [conn]
    (capnp/rpc-restore conn (fn [object-id] nil)))))

(when (selected "bad-keyword")
  (expect-failed "keyword" (fn [conn]
    (capnp/rpc-restore conn (fn [object-id] :nope)))
                  "restorer returned a keyword"))

(when (selected "bad-number")
  (expect-failed "number" (fn [conn]
    (capnp/rpc-restore conn (fn [object-id] 1)))
                  "restorer returned a number"))

(when (selected "bad-cfunction")
  (expect-failed "cfunction" (fn [conn]
    (capnp/rpc-restore conn (fn [object-id] print)))
                  "restorer returned a cfunction"))

(when (selected "throw")
  (expect-failed "throw" (fn [conn]
    (capnp/rpc-restore conn (fn [object-id] (error "restore exploded"))))
                  "restore exploded"))


(when (selected "throw-keyword")
  (expect-failed "keyword throw" (fn [conn]
    (capnp/rpc-restore conn (fn [object-id] (error :nope))))
                  ":nope"))

(when (selected "throw-number")
  (expect-failed "number throw" (fn [conn]
    (capnp/rpc-restore conn (fn [object-id] (error 7))))
                  "7"))

(when (selected "fail-type")
  (expect-typed "unimplemented" 3 "no such name"
                "test/fixtures/rpc-restore-unimplemented.bin")
  (expect-typed "disconnected" 2 "peer gone"
                "test/fixtures/rpc-restore-disconnected.bin")
  (expect-typed "overloaded" 1 "busy"
                "test/fixtures/rpc-restore-overloaded.bin"))

(defn id-len [p]
  (def [ok n] (protect (length p)))
  (if ok n -1))

# Freed blocks are filled in the child. A length read on an unrooted
# object id cannot still return 4, and the assert is in this process.
(defn gc-probe-status []
  (def n (restored-call (fn [object-id]
    (gccollect)
    (handler-returning (id-len object-id)))))
  (if (= n 4) 0 1))

(when (= only "gc-probe")
  (os/exit (gc-probe-status)))

(defn assert-gc-rooted [label]
  (def env (merge (os/environ) {"MALLOC_PERTURB_" "165"}))
  (def rc (os/execute [(dyn :executable) "test/rpc_restorer.janet" "gc-probe"]
                      :ep env))
  (assert (= 0 rc) label))

(when (selected "gc-alloc")
  (assert-gc-rooted "alloc loop"))

(when (selected "gc-closure")
  (assert (= 7 (restored-call (fn [object-id]
    (def s (string (id-text object-id)))
    (def f (fn [iface method params results]
             (capnp/set-u32 (capnp/alloc-struct results 1 0) 0
                            (+ (length s) (length object-id)))))
    (for i 0 80000 (buffer/new 64))
    f))) "closure"))

# A value %j cannot print must still become a failed Return. The
# conversion must not raise, and a later rpc-fail must not touch the
# results frame from that call.
(defn expect-unprintable [label install]
  (def conn (capnp/rpc-connect))
  (install conn)
  (def [ok err] (protect (capnp/rpc-handle conn boot)))
  (assert ok (string "handle " label " " err))
  (def ret (return-of (one-reply conn)))
  (assert (= 1 (capnp/get-u16 ret 6 0)) label)
  (def exc (capnp/getp ret 0))
  (assert (= 0 (capnp/get-u16 exc 4 0)) label)
  (assert (= "could not print error" (capnp/get-text exc 0))
          (string label " " (capnp/get-text exc 0)))
  (assert (not (capnp/rpc-fail 0 "later")) label))

(defn expect-unprintable-call []
  (def client (capnp/rpc-connect))
  (def server (capnp/rpc-connect))
  (capnp/rpc-serve server (fn [iface method params results]
    (error @{:make (fn [] 1)})))
  (def boot-id (capnp/rpc-bootstrap client))
  (each frame (capnp/rpc-flush client)
    (capnp/rpc-handle server frame))
  (each frame (capnp/rpc-flush server)
    (capnp/rpc-handle client frame))
  (def cap-id (capnp/rpc-answer-cap client boot-id))
  (def call (capnp/rpc-call client cap-id (int/u64 "1") 0 0 0 (fn [params] nil)))
  (each frame (capnp/rpc-flush client)
    (def [ok err] (protect (capnp/rpc-handle server frame)))
    (assert ok (string "handler handle " err)))
  (def frames (capnp/rpc-flush server))
  (assert (= 1 (length frames)) "handler one Return")
  (def ret (return-of (frames 0)))
  (assert (= 1 (capnp/get-u16 ret 6 0)) "handler exception")
  (def exc (capnp/getp ret 0))
  (assert (= "could not print error" (capnp/get-text exc 0))
          (string "handler " (capnp/get-text exc 0)))
  (assert (not (capnp/rpc-fail 0 "later")) "handler later")
  (assert (not (capnp/rpc-failed? client call)) "client has not seen it"))

(defn expect-printed [label value]
  (expect-failed label (fn [conn]
    (capnp/rpc-restore conn (fn [object-id] (error value))))
    (string/format "%j" value)))

(when (or (nil? only) (= only "printed"))
  (def t [1 2])
  (def s @{:n 1})
  (var deep 0)
  (for i 0 40 (set deep @{:k deep}))
  (expect-printed "shared tuple" @{:a t :b t})
  (expect-printed "shared table" @{:a s :b s})
  (expect-printed "deep table" deep))

(when (or (nil? only) (= only "unprintable"))
  (expect-unprintable "table" (fn [conn]
    (capnp/rpc-restore conn (fn [object-id]
      (error @{:name "box" :make (fn [] object-id)})))))
  (expect-unprintable "function" (fn [conn]
    (capnp/rpc-restore conn (fn [object-id] (error (fn [] 1))))))
  (expect-unprintable "nan" (fn [conn]
    (capnp/rpc-restore conn (fn [object-id] (error math/nan)))))
  (expect-unprintable "keyword" (fn [conn]
    (capnp/rpc-restore conn (fn [object-id] (error (keyword "a b"))))))
  (expect-unprintable "symbol" (fn [conn]
    (capnp/rpc-restore conn (fn [object-id] (error (symbol "a b"))))))
  (expect-unprintable-call))

(print "ok janet rpc-restore")
