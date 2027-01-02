# Inherited methods from test/fixtures/iface.capnp, which capnpc-c++
# exposes on `Derived::Client`, each with the id of its own interface.
(import capnp)
(import ./codegen_util :as cg)

(def generated (cg/generate-from ["test/fixtures/iface.capnp"]))
(import iface :as i)
(cg/done generated)

(defn check [what got want]
  (unless (deep= got want)
    (errorf "%s: got %q, want %q" what got want)))

(check "superclasses" i/Derived-superclasses
       [i/Mid-interface-id i/Other-interface-id])
(check "method names" (sort (keys i/Derived-methods))
       @[:mid :other :ping :pong])
(check "own ping" (get-in i/Derived-methods [:ping :interface-id])
       i/Derived-interface-id)
(check "own ping ordinal" (get-in i/Derived-methods [:ping :ordinal]) 1)
(check "mid id" (get-in i/Derived-methods [:mid :interface-id])
       i/Mid-interface-id)
(check "mid shape" (get-in i/Derived-methods [:mid :params-dwords]) 1)
(check "other id" (get-in i/Derived-methods [:other :interface-id])
       i/Other-interface-id)
(check "Mid methods" (sort (keys i/Mid-methods)) @[:mid :ping])
(check "Mid ping id" (get-in i/Mid-methods [:ping :interface-id])
       i/Base-interface-id)

# Generic parameters, as the 1.6.1 CodeGeneratorRequest names them:
# Store parameters [(name = "K")], get implicitParameters [(name = "V")].
(check "Store generic" i/Store-generic true)
(check "Store parameters" i/Store-parameters @["K"])
(check "Store.get parameters" i/Store-get-parameters @["V"])

# A Derived server that implements mid and pong only, called through the
# generated client helper and by raw ids. The expected outcomes are those
# of a capnpc-c++ 1.6.1 Derived::Server implementing the same 2 methods.
(def client (capnp/rpc-connect))
(def server (capnp/rpc-connect))
(defn pump []
  (each frame (capnp/rpc-flush client) (capnp/rpc-handle server frame))
  (each frame (capnp/rpc-flush server) (capnp/rpc-handle client frame)))
(capnp/rpc-serve server
  (i/Derived-server
    {:mid (fn [params results]
            (i/Mid-mid-Results-set-y results
                                     (+ 1 (i/Mid-mid-Params-get-x params))))
     :pong (fn [params results] nil)}))
(def boot (capnp/rpc-bootstrap client))
(pump)
(def cap (capnp/rpc-answer-cap client boot))

(defn outcome [question]
  (pump)
  (if (capnp/rpc-failed? client question)
    :failed
    (capnp/rpc-answer client question)))

(def mid (i/Derived-call client cap :mid
                         (fn [p] (i/Mid-mid-Params-set-x p 41))))
(check "Mid.mid" (i/Mid-mid-Results-get-y (outcome mid)) 42)
(def pong (i/Derived-call client cap :pong))
(check "Derived.pong" (capnp/kind (outcome pong)) :struct)
(check "unknown method name"
       (protect (i/Derived-call client cap :nope)) [false "Derived has no method :nope"])

(def server-calls
  [["Derived.ping" i/Derived-interface-id 1
    "Method not implemented.; interfaceName = iface.capnp:Derived; typeId = 13153085179857465718; methodName = ping; methodId = 1"]
   ["Base.ping" i/Base-interface-id 0
    "Method not implemented.; interfaceName = iface.capnp:Base; typeId = 17371973173137777647; methodName = ping; methodId = 0"]
   ["Other.other" i/Other-interface-id 0
    "Method not implemented.; interfaceName = iface.capnp:Other; typeId = 15357510301148304345; methodName = other; methodId = 0"]
   ["Derived.7" i/Derived-interface-id 7
    "Method not implemented.; interfaceName = iface.capnp:Derived; typeId = 13153085179857465718; methodId = 7"]
   ["iface 1" (int/u64 "1") 0
    "Requested interface not implemented.; actualInterfaceName = iface.capnp:Derived; requestedTypeId = 1"]])
(each [what iface method reason] server-calls
  (capnp/rpc-call client cap iface method 0 0)
  (each frame (capnp/rpc-flush client) (capnp/rpc-handle server frame))
  (def frames (capnp/rpc-flush server))
  (def ret (capnp/getp (capnp/root (capnp/message-from-buffer (frames 0))) 0))
  (check (string what " is an exception") (capnp/get-u16 ret 6 0) 1)
  (def exc (capnp/getp ret 0))
  (check (string what " type") (capnp/get-u16 exc 4 0) 3)
  (check (string what " reason") (capnp/get-text exc 0) reason)
  (each frame frames (capnp/rpc-handle client frame)))

# capnpc-c++ 1.6.1 gives Sink.write a StreamingRequest and Sink.total a
# Request, so Sink-call given a stream sends write through it. A failed
# streaming call fails the stream, which capnp/rpc-stream-finish reports.
(def sink-client (capnp/rpc-connect))
(def sink-server (capnp/rpc-connect))
(defn sink-pump []
  (each frame (capnp/rpc-flush sink-client)
    (capnp/rpc-handle sink-server frame))
  (each frame (capnp/rpc-flush sink-server)
    (capnp/rpc-handle sink-client frame)))
(var sum 0)
(capnp/rpc-serve sink-server
  (i/Sink-server
    {:write (fn [params results]
              (def n (i/Sink-write-Params-get-n params))
              (if (= n 13)
                (do (capnp/rpc-fail 0 "unlucky") 1)
                (do (+= sum n) nil)))
     :total (fn [params results]
              (i/Sink-total-Results-set-sum results sum))}))
(def sink-boot (capnp/rpc-bootstrap sink-client))
(sink-pump)
(def sink (capnp/rpc-answer-cap sink-client sink-boot))
(defn write [stream n]
  (i/Sink-call sink-client sink :write
               (fn [p] (i/Sink-write-Params-set-n p n)) stream))

(check "write table entry" (get-in i/Sink-methods [:write :streaming]) true)
# Without a stream, write is an ordinary call with a normal answer.
(def plain-write (write nil 4))
(sink-pump)
(check "write without a stream is answered"
       (capnp/rpc-failed? sink-client plain-write) false)
(check "write without a stream returns a struct"
       (capnp/kind (capnp/rpc-answer sink-client plain-write)) :struct)
(check "total with a stream"
       (protect (i/Sink-call sink-client sink :total nil (capnp/rpc-stream 0)))
       [false "Sink method :total does not stream"])

(def ok-stream (capnp/rpc-stream 0))
(each n [1 2 3] (write ok-stream n))
(sink-pump)
(capnp/rpc-stream-finish sink-client ok-stream)
(def total (i/Sink-call sink-client sink :total))
(sink-pump)
(check "total after 1 call and 3 streamed writes"
       (i/Sink-total-Results-get-sum (capnp/rpc-answer sink-client total)) 10)

(def bad-stream (capnp/rpc-stream 0))
(write bad-stream 13)
(sink-pump)
(check "failed write fails the stream"
       (protect (capnp/rpc-stream-finish sink-client bad-stream))
       [false "capnp/rpc-stream-finish: a call failed"])
(print "ok generated iface")
